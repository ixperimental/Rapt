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

    std::size_t original_mask(std::size_t compact_mask) const;
};

enum class AnalysisError { invalid_graph, cancelled, invalid_probabilities };
using Progress = std::function<void(int)>;

std::expected<Graph, std::string> read_graph(std::istream& input);
void write_graph(std::ostream& output, const Graph& graph);
std::expected<Probabilities, std::string> read_probabilities(std::istream& input, const Graph& graph);
void write_probabilities(std::ostream& output, const Probabilities& probabilities);

// Probability of a working directed path, with independent node and link states.
std::expected<double, AnalysisError> evaluate_reliability(
    const Graph& graph, const Probabilities& probabilities, std::stop_token stop = {});

std::expected<Polynomial, AnalysisError> analyze(
    const Graph& graph, std::stop_token stop = {}, const Progress& progress = {});

// Use with the graph and polynomial returned by read_graph and analyze.
// Returns false on a write failure or cancellation.
bool write_report(std::ostream& output, const Graph& graph, const Polynomial& result,
                  std::size_t term_limit = std::numeric_limits<std::size_t>::max(),
                  std::stop_token stop = {});

} // namespace rapt
