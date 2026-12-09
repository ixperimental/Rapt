#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iosfwd>
#include <limits>
#include <stop_token>
#include <string>
#include <vector>

namespace rapt {

// The graph format stores counts and node IDs in three-column decimal fields.
inline constexpr int max_nodes = 999;
inline constexpr int max_links = 25;

struct Link {
    int id;
    int from;
    int to;
    bool operator==(const Link&) const = default;
};

struct Graph {
    int nodes;
    // Link IDs are unique and contiguous from 1. Links may be in any order.
    std::vector<Link> links;
    bool operator==(const Graph&) const = default;
};

struct Probabilities {
    // Entries are indexed by ID minus one.
    std::vector<double> nodes;
    std::vector<double> links;
};

struct Polynomial {
    // Bit i in a coefficient index denotes link_indices[i] in the graph.
    std::vector<std::int32_t> coefficients;
    std::size_t term_count{};
    std::vector<std::size_t> link_indices;

    // Expand a compact mask to positions in Graph::links.
    std::size_t original_mask(std::size_t compact_mask) const;
};

enum class AnalysisError { invalid_graph, cancelled, invalid_probabilities };
using Progress = std::function<void(int)>;

std::expected<Graph, std::string> read_graph(std::istream& input);
void write_graph(std::ostream& output, const Graph& graph);
// Shortest round-trip decimal form of a value (std::to_chars).
std::string decimal_string(double value);
// Use with a valid graph when no probability file was supplied.
Probabilities default_probabilities(const Graph& graph);
std::expected<Probabilities, std::string> read_probabilities(std::istream& input, const Graph& graph);
void write_probabilities(std::ostream& output, const Probabilities& probabilities);

// Probability of a working directed path, with independent node and link states.
std::expected<double, AnalysisError> evaluate_reliability(
    const Graph& graph, const Probabilities& probabilities, std::stop_token stop = {});

std::expected<Polynomial, AnalysisError> analyze(
    const Graph& graph, std::stop_token stop = {}, const Progress& progress = {});

// Use each report writer with the same graph passed to analyze.
// Returns false on a write failure or cancellation.
bool write_report(std::ostream& output, const Graph& graph, const Polynomial& result,
                  std::size_t term_limit = std::numeric_limits<std::size_t>::max(),
                  std::stop_token stop = {});

// A finite term limit selects the summary when the complete formula would be longer.
bool write_calculated_reliability(std::ostream& output, const Graph& graph, const Polynomial& result,
                                  double reliability,
                                  std::size_t term_limit = std::numeric_limits<std::size_t>::max(),
                                  std::stop_token stop = {});

} // namespace rapt
