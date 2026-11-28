#include "../include/rapt/core.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {

void check(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::vector<std::int32_t> original_coefficients(const rapt::Graph& graph, const rapt::Polynomial& polynomial)
{
    std::vector<std::int32_t> coefficients(std::size_t{1} << graph.links.size());
    for (std::size_t mask = 0; mask < polynomial.coefficients.size(); ++mask) {
        coefficients[polynomial.original_mask(mask)] = polynomial.coefficients[mask];
    }
    return coefficients;
}

void expect_reliability(const rapt::Graph& graph, const rapt::Polynomial& polynomial,
                        const std::vector<double>& probabilities)
{
    double expected = 0;
    double actual = 0;
    const auto coefficients = original_coefficients(graph, polynomial);
    const auto states = std::size_t{1} << graph.links.size();
    for (std::size_t state = 0; state < states; ++state) {
        // Repeated edge relaxation gives an independent reachability check.
        std::array<bool, rapt::max_nodes + 1> reached{};
        reached[1] = true;
        double mass = 1;
        double monomial = 1;
        for (std::size_t index = 0; index < graph.links.size(); ++index) {
            if (state & (std::size_t{1} << index)) {
                mass *= probabilities[index];
                monomial *= probabilities[index];
            } else {
                mass *= 1 - probabilities[index];
            }
        }
        for (int pass = 0; pass < graph.nodes - 1; ++pass) {
            for (std::size_t index = 0; index < graph.links.size(); ++index) {
                const auto& link = graph.links[index];
                if ((state & (std::size_t{1} << index)) && reached[link.from]) {
                    reached[link.to] = true;
                }
            }
        }
        if (reached[graph.nodes]) {
            expected += mass;
        }
        actual += coefficients[state] * monomial;
    }
    check(std::abs(actual - expected) < 1e-9, "polynomial differs from state probabilities");
}

void expect_coefficients(const rapt::Graph& graph, const std::vector<std::int32_t>& coefficients)
{
    const auto result = rapt::analyze(graph);
    check(result && original_coefficients(graph, *result) == coefficients, "unexpected polynomial coefficients");
}

void expect_bad_input(std::string_view input, std::string_view error)
{
    std::istringstream stream{std::string(input)};
    const auto graph = rapt::read_graph(stream);
    check(!graph && graph.error().contains(error), "invalid input did not produce the expected error");
}

void expect_numeric_state_sum(const rapt::Graph& graph, const rapt::Probabilities& probabilities)
{
    const auto node_count = static_cast<std::size_t>(graph.nodes);
    const auto component_count = node_count + graph.links.size();
    double expected = 0;
    for (std::size_t state = 0; state < (std::size_t{1} << component_count); ++state) {
        const auto working = [state](std::size_t slot) {
            return (state & (std::size_t{1} << slot)) != 0;
        };
        std::array<bool, rapt::max_nodes + 1> reached{};
        reached[1] = working(0);
        for (int pass = 1; pass < graph.nodes; ++pass) {
            for (const auto& [id, from, to] : graph.links) {
                if (reached[from] && working(to - 1) && working(node_count + id - 1)) {
                    reached[to] = true;
                }
            }
        }
        if (!reached[graph.nodes]) {
            continue;
        }
        double mass = 1;
        for (std::size_t slot = 0; slot < component_count; ++slot) {
            const double p = slot < node_count ? probabilities.nodes[slot] : probabilities.links[slot - node_count];
            mass *= working(slot) ? p : 1 - p;
        }
        expected += mass;
    }
    const auto result = rapt::evaluate_reliability(graph, probabilities);
    check(result && std::abs(*result - expected) < 1e-12, "numeric reliability differs from state enumeration");
}

void test_numeric_reliability()
{
    // Routes share an intermediate node and can also traverse a directed cycle.
    const rapt::Graph cyclic{5, {{5, 3, 2}, {1, 1, 2}, {6, 3, 4}, {3, 2, 3},
                                {7, 4, 5}, {2, 1, 3}, {4, 2, 4}}};
    expect_numeric_state_sum(cyclic, {{0.74, 0.63, 0.79, 0.67, 0.92},
                                    {0.32, 0.84, 0.48, 0.72, 0.53, 0.23, 0.89}});
    expect_numeric_state_sum(cyclic, {{1, 0.63, 1, 0.67, 0.92},
                                    {0, 0.84, 0.48, 1, 0.53, 0, 1}});
    // The two routes share node 2. Link rows and CSV rows are deliberately shuffled.
    std::istringstream input("  3  3\n  3  2  3\n  1  1  2\n  2  1  2\n");
    const auto graph = rapt::read_graph(input);
    check(graph.has_value(), "could not read the numeric fixture");
    std::istringstream csv("type,id,probability\r\nlink,3,0.9\r\nnode,3,0.8\r\n"
                           "link,2,0.8\r\nnode,1,0.7\r\nnode,2,0.6\r\nlink,1,0.2\r\n");
    const auto probabilities = rapt::read_probabilities(csv, *graph);
    check(probabilities.has_value(), "could not read shuffled probabilities");
    const auto reliability = rapt::evaluate_reliability(*graph, *probabilities);
    const auto expected = 0.7 * 0.6 * 0.8 * 0.9 * (1 - (1 - 0.2) * (1 - 0.8));
    check(reliability && std::abs(*reliability - expected) < 1e-14, "wrong reliability for shared node");

    std::stringstream graph_file, probability_file;
    rapt::write_graph(graph_file, *graph);
    const auto reloaded = rapt::read_graph(graph_file);
    check(reloaded && reloaded->links[2].from == 2, "graph did not round trip");
    rapt::write_probabilities(probability_file, *probabilities);
    const auto values = rapt::read_probabilities(probability_file, *reloaded);
    check(values && values->nodes == probabilities->nodes && values->links == probabilities->links,
          "probabilities did not round trip");
    std::istringstream sparse("link,1,0\nlink,2,0.8\n");
    const auto sparse_values = rapt::read_probabilities(sparse, *graph);
    check(sparse_values.has_value(), "could not read sparse probabilities");
    const auto sparse_result = rapt::evaluate_reliability(*graph, *sparse_values);
    check(sparse_result && *sparse_result == 0.8, "link probabilities shifted when a link was omitted");
    const auto same_endpoint = rapt::evaluate_reliability({1, {}}, {{0.4}, {}});
    check(same_endpoint && *same_endpoint == 0.4, "single node counted more than once");
    std::istringstream formatted("\xEF\xBB\xBF\r\n \t\r\n \"Type\" , ID , Probability \r\n"
                                 "  NODE , \"1\" , \"0.7\" \r\n\tLiNk , 2 , 0.8\t\r\n");
    const auto formatted_values = rapt::read_probabilities(formatted, *graph);
    check(formatted_values && formatted_values->nodes == std::vector<double>{0.7, 1, 1} &&
          formatted_values->links == std::vector<double>{1, 0.8, 1},
          "common CSV formatting was rejected or changed the probabilities");
    const auto defaults = rapt::default_probabilities(*graph);
    check(defaults.nodes == std::vector<double>{1, 1, 1} &&
          defaults.links == std::vector<double>{1, 1, 1}, "missing CSV defaults were not all 1");
    const auto default_result = rapt::evaluate_reliability(*graph, defaults);
    check(default_result && *default_result == 1, "a guaranteed path did not have reliability 1");
    for (const auto* empty : {"", " \t\r\n", "\xEF\xBB\xBFtype,id,probability\r\n"}) {
        std::istringstream csv_input(empty);
        const auto result = rapt::read_probabilities(csv_input, *graph);
        check(!result && result.error().contains("at least one"), "empty supplied CSV accepted");
    }
    std::istringstream semicolons("type;id;probability\nnode;1;0,8\n");
    const auto semicolon_result = rapt::read_probabilities(semicolons, *graph);
    check(!semicolon_result && semicolon_result.error().contains("semicolons"), "missing separator guidance");
    for (const auto* decimal_comma : {"node,1,0,8\n", "node,1,\"0,8\"\n"}) {
        std::istringstream csv_input(decimal_comma);
        const auto result = rapt::read_probabilities(csv_input, *graph);
        check(!result && result.error().contains("decimal point"), "missing decimal point guidance");
    }
    std::istringstream duplicate("link,2,0.8\n LINK , \"2\",0.9\n");
    check(!rapt::read_probabilities(duplicate, *graph), "duplicate probability accepted");
    std::istringstream invalid("node,1,nan\n");
    check(!rapt::read_probabilities(invalid, *graph), "nonfinite probability accepted");
    std::stop_source stop;
    stop.request_stop();
    const auto cancelled = rapt::evaluate_reliability(*graph, *probabilities, stop.get_token());
    check(!cancelled && cancelled.error() == rapt::AnalysisError::cancelled, "numeric cancel ignored");

    const auto polynomial = rapt::analyze(*graph);
    check(polynomial.has_value(), "could not analyze report fixture");
    std::ostringstream report;
    check(!rapt::write_report(report, *graph, *polynomial, 250, stop.get_token()) && report.str().empty(),
          "cancelled report wrote output");
    report.setstate(std::ios::badbit);
    check(!rapt::write_report(report, *graph, *polynomial), "report ignored a failed stream");
}

void test_more_numeric_graphs()
{
    std::mt19937 random(2026);
    constexpr std::array values{0.0, 0.1, 0.35, 0.8, 1.0};
    const auto probability = [&] { return values[random() % values.size()]; };
    for (int sample = 0; sample < 64; ++sample) {
        rapt::Graph graph{2 + static_cast<int>(random() % 4), {}};
        rapt::Probabilities probabilities;
        for (int node = 1; node <= graph.nodes; ++node) {
            probabilities.nodes.push_back(probability());
        }
        for (int id = 1; id <= sample % 8; ++id) {
            const auto from = 1 + static_cast<int>(random() % graph.nodes);
            const auto to = 1 + static_cast<int>(random() % graph.nodes);
            graph.links.push_back({id, from, to});
            probabilities.links.push_back(probability());
        }
        expect_numeric_state_sum(graph, probabilities);
    }

    // Exercise the input limits without performing an exponential symbolic analysis.
    rapt::Graph large{rapt::max_nodes, {}};
    for (int id = 1; id < rapt::max_links; ++id) {
        large.links.push_back({id, id + 1, id + 2});
    }
    large.links.push_back({rapt::max_links, 1, rapt::max_nodes});
    std::stringstream graph_file;
    rapt::write_graph(graph_file, large);
    const auto imported = rapt::read_graph(graph_file);
    check(imported && imported->nodes == rapt::max_nodes &&
          imported->links.size() == rapt::max_links, "maximum graph did not round trip");
    std::istringstream csv("node,1,0.8\nnode,999,0.5\nlink,25,0.25\n");
    const auto probabilities = rapt::read_probabilities(csv, *imported);
    check(probabilities.has_value(), "maximum component IDs rejected");
    const auto reliability = rapt::evaluate_reliability(*imported, *probabilities);
    check(reliability && std::abs(*reliability - 0.1) < 1e-14, "incorrect reliability at supported limits");
    const auto compact = rapt::analyze(*imported);
    check(compact && compact->coefficients == std::vector<std::int32_t>{0, 1} &&
          compact->original_mask(1) == (std::size_t{1} << (rapt::max_links - 1)),
          "pruned polynomial did not preserve the original link ID");
    std::ostringstream compact_report;
    check(rapt::write_report(compact_report, *imported, *compact) && compact_report.str().contains("R = p25"),
          "pruned report used the wrong link ID");
    for (const auto* invalid : {"node,0,1", "node,1000,1", "link,26,1", "link,25,-0.1",
                                "link,25,1.01", "link,25,0.5extra", "other,1,1"}) {
        std::istringstream input(invalid);
        check(!rapt::read_probabilities(input, *imported), "invalid probability record accepted");
    }
}

void test_pruning_and_link_order()
{
    rapt::Graph graph{999, {{1, 1, 2}, {2, 2, 999}}};
    for (int id = 3; id <= rapt::max_links; ++id) {
        switch (id % 3) {
        case 0: graph.links.push_back({id, 2, 2}); break;
        case 1: graph.links.push_back({id, 2, 1}); break;
        case 2: graph.links.push_back({id, 999, 2}); break;
        }
    }
    const auto pruned = rapt::analyze(graph);
    check(pruned && pruned->link_indices == std::vector<std::size_t>{0, 1} &&
          pruned->coefficients == std::vector<std::int32_t>{0, 0, 0, 1},
          "self-loops or links into the source or out of the terminal were retained");

    const rapt::Graph shuffled{3, {{3, 3, 1}, {1, 1, 2}, {2, 2, 3}}};
    const auto polynomial = rapt::analyze(shuffled);
    check(polynomial && polynomial->term_count == 1 && polynomial->original_mask(3) == 0b110,
          "symbolic analysis did not preserve positions of shuffled links");
    const auto reliability = rapt::evaluate_reliability(shuffled, {{1, 1, 1}, {0.2, 0.5, 0}});
    check(reliability && std::abs(*reliability - 0.1) < 1e-14, "numeric analysis did not use link IDs");
    std::ostringstream formula;
    check(rapt::write_calculated_reliability(formula, shuffled, *polynomial, *reliability) &&
          formula.str().contains("R = L1 * L2 * N1 * N2 * N3\r\n"),
          "formula used incorrect link IDs or counted a shared node twice");

    const rapt::Graph duplicate{2, {{1, 1, 2}, {1, 2, 1}}};
    const auto symbolic_error = rapt::analyze(duplicate);
    const auto numeric_error = rapt::evaluate_reliability(duplicate, rapt::default_probabilities(duplicate));
    check(!symbolic_error && symbolic_error.error() == rapt::AnalysisError::invalid_graph &&
          !numeric_error && numeric_error.error() == rapt::AnalysisError::invalid_graph,
          "a solver accepted duplicate link IDs");
}

void test_report_interruption()
{
    class InterruptingBuffer final : public std::stringbuf {
    public:
        explicit InterruptingBuffer(std::stop_source* stop, std::string_view marker = "Symbolic reliability")
            : stop_(stop), marker_(marker) {}

    private:
        std::streamsize xsputn(const char* data, std::streamsize size) override
        {
            if (std::string_view(data, static_cast<std::size_t>(size)).contains(marker_)) {
                if (!stop_) {
                    return 0;
                }
                stop_->request_stop();
            }
            return std::stringbuf::xsputn(data, size);
        }

        std::stop_source* stop_;
        std::string_view marker_;
    };
    const rapt::Graph graph{2, {{1, 1, 2}}};
    const auto polynomial = rapt::analyze(graph);
    check(polynomial.has_value(), "could not analyze report fixture");
    std::stop_source stop;
    InterruptingBuffer cancelled(&stop);
    std::ostream cancelled_output(&cancelled);
    check(!rapt::write_report(cancelled_output, graph, *polynomial, 250, stop.get_token()) &&
          stop.stop_requested() && !cancelled.str().contains(" p1"), "report ignored cancellation during writing");
    InterruptingBuffer failed(nullptr);
    std::ostream failed_output(&failed);
    check(!rapt::write_report(failed_output, graph, *polynomial) && !failed_output,
          "report ignored a write failure after starting");

    rapt::Graph parallel{2, {}};
    for (int id = 1; id <= 11; ++id) {
        parallel.links.push_back({id, 1, 2});
    }
    const auto many_terms = rapt::analyze(parallel);
    check(many_terms && many_terms->term_count == 2047, "parallel graph had the wrong term count");
    std::ostringstream preview;
    check(rapt::write_calculated_reliability(preview, parallel, *many_terms, 0.95, 250) &&
          preview.str().contains("R = 0.95") && preview.str().contains("Save Report exports the expanded formula"),
          "long calculated preview did not show the result and summary");
    std::ostringstream full;
    const auto last_term = "L1 * L2 * L3 * L4 * L5 * L6 * L7 * L8 * L9 * L10 * L11 * N1 * N2";
    check(rapt::write_calculated_reliability(full, parallel, *many_terms, 0.95) &&
          full.view().contains(last_term) && !full.view().contains("sum over all link sets") &&
          std::ranges::count(full.view(), '\n') == 2051,
          "export omitted terms from the calculated formula");

    std::stop_source numeric_stop;
    InterruptingBuffer cancelled_formula(&numeric_stop, " * ");
    std::ostream cancelled_formula_output(&cancelled_formula);
    check(!rapt::write_calculated_reliability(cancelled_formula_output, parallel, *many_terms, 0.95,
              std::numeric_limits<std::size_t>::max(), numeric_stop.get_token()) &&
          numeric_stop.stop_requested() && !cancelled_formula.str().contains(last_term),
          "calculated formula kept writing after cancellation");
}

void test(const std::filesystem::path& sample)
{
    test_numeric_reliability();
    test_more_numeric_graphs();
    test_pruning_and_link_order();
    test_report_interruption();
    expect_coefficients({1, {}}, {1});
    expect_coefficients({2, {}}, {0});
    expect_coefficients({2, {{1, 1, 2}}}, {0, 1});
    expect_coefficients({3, {{1, 1, 2}, {2, 2, 3}}}, {0, 0, 0, 1});
    expect_coefficients({2, {{1, 1, 2}, {2, 1, 2}}}, {0, 1, 1, -1});
    expect_coefficients({2, {{1, 2, 1}, {2, 1, 1}}}, {0, 0, 0, 0});
    expect_coefficients({3, {{1, 1, 2}, {2, 2, 1}, {3, 2, 3}}}, {0, 0, 0, 0, 0, 1, 0, 0});
    const auto invalid = rapt::analyze({rapt::max_nodes + 1, {}});
    check(!invalid && invalid.error() == rapt::AnalysisError::invalid_graph, "invalid graph was analyzed");

    std::istringstream shuffled("  3  2\r\n2  2  3\r\n1  1  2\x1a");
    const auto sorted = rapt::read_graph(shuffled);
    check(sorted && sorted->links.front().id == 1 && sorted->links.front().from == 1,
          "graph link IDs were not ordered correctly");
    expect_bad_input("  0 19", "Line 1");
    expect_bad_input("999 26", "0-25 links");
    expect_bad_input("  3 -1", "Line 1");
    expect_bad_input("  3  1\n", "Line 2");
    expect_bad_input("  3  2\n1  1  2\n1  2  3", "Line 3: Duplicate");
    expect_bad_input("  3  1\n1  1  4", "Line 2: Link endpoints");
    expect_bad_input("  3  0\n1  1  3", "Line 2: Unexpected");

    std::ifstream input(sample, std::ios::binary);
    const auto graph = rapt::read_graph(input);
    check(graph && graph->nodes == 9 && graph->links.size() == 15, "could not import ex.i");

    std::vector<int> progress;
    const auto polynomial = rapt::analyze(*graph, {}, [&](int value) { progress.push_back(value); });
    check(polynomial && polynomial->term_count > 0, "example produced no terms");
    check(!progress.empty() && progress.front() == 0 && progress.back() == 100 &&
          std::ranges::is_sorted(progress), "analysis reported invalid progress");
    expect_reliability(*graph, *polynomial, std::vector<double>(15, 0.5));
    expect_reliability(*graph, *polynomial, std::vector<double>(15, 1));
    expect_reliability(*graph, *polynomial,
        {0, 1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0, 1, 0.25, 0.55, 0.65});

    std::stop_source stop;
    const auto cancelled = rapt::analyze(*graph, stop.get_token(), [&](int value) {
        if (value >= 10) {
            stop.request_stop();
        }
    });
    check(!cancelled && cancelled.error() == rapt::AnalysisError::cancelled,
          "analysis did not honor cancellation");

    std::ostringstream full;
    std::ostringstream preview;
    rapt::write_report(full, *graph, *polynomial);
    rapt::write_report(preview, *graph, *polynomial, 1);
    check(full.str().contains("Incidence matrix") && full.str().contains("Symbolic reliability") &&
          full.str().contains("Nonzero terms: " + std::to_string(polynomial->term_count)) &&
          !full.str().contains("Showing") && preview.str().contains("Showing 1 of") &&
          full.str().size() > preview.str().size(), "report or preview omitted expected content");
}

void test_reference_reports(const std::filesystem::path& sample, const std::filesystem::path& fixtures)
{
    for (const std::string name : {"ex", "single", "chain", "routes", "cycle", "limit", "disconnected"}) {
        std::ifstream input(name == "ex" ? sample : fixtures / (name + ".i"), std::ios::binary);
        const auto graph = rapt::read_graph(input);
        check(graph.has_value(), "could not open a reference fixture");
        const auto result = rapt::analyze(*graph);
        check(result.has_value(), "could not analyze a reference fixture");

        std::ifstream report(fixtures / (name + ".txt"));
        check(report.is_open(), ("could not open reference report: " + name).c_str());
        std::stringstream actual_report;
        check(rapt::write_report(actual_report, *graph, *result, 0), "could not generate Rapt report");
        std::string line;
        while (std::getline(report, line) && !line.contains("THE INCIDENCE MATRIX")) {
        }
        check(report.good(), "reference incidence matrix heading missing");
        while (std::getline(actual_report, line) && !line.starts_with("Incidence matrix")) {
        }
        check(actual_report.good() && static_cast<bool>(std::getline(actual_report, line)),
              "Rapt incidence matrix heading missing");
        std::istringstream columns(line);
        for (const auto& link : graph->links) {
            int id{};
            check(static_cast<bool>(columns >> id) && id == link.id, "Rapt incidence column ID differs");
        }
        for (int node = 1; node <= graph->nodes; ++node) {
            check(static_cast<bool>(std::getline(report, line)), "reference incidence matrix missing");
            std::istringstream expected_row(line);
            check(static_cast<bool>(std::getline(actual_report, line)), "Rapt incidence matrix missing");
            std::istringstream actual_row(line);
            int id{};
            char colon{};
            check(static_cast<bool>(actual_row >> id >> colon) && id == node && colon == ':',
                  "Rapt incidence row ID differs");
            for (std::size_t column = 0; column < graph->links.size(); ++column) {
                int actual{};
                int expected{};
                check(static_cast<bool>(expected_row >> expected) &&
                      static_cast<bool>(actual_row >> actual) && actual == expected,
                      "Rapt incidence matrix differs from reference report");
            }
            check((actual_row >> std::ws).eof() && (expected_row >> std::ws).eof(),
                  "extra values in incidence matrix row");
        }
        while (std::getline(report, line) && !line.contains("TERM NO.")) {
        }

        std::vector<std::int32_t> coefficients(std::size_t{1} << graph->links.size());
        std::size_t terms = 0;
        bool reported_total = false;
        while (std::getline(report, line)) {
            if (line.contains("TOTAL NUMBER OF TERMS")) {
                std::size_t printed_terms = 0;
                std::istringstream count(line.substr(line.find('=') + 1));
                check(static_cast<bool>(count >> printed_terms) && printed_terms == terms,
                      "reference report term count differs from its term list");
                reported_total = true;
                break;
            }
            std::istringstream term(line);
            std::size_t number = 0;
            if (!(term >> number)) {
                continue;
            }
            int sign = 0;
            check(number == ++terms && static_cast<bool>(term >> sign) && (sign == 1 || sign == -1),
                  "invalid signed term in reference report");
            std::size_t mask = 0;
            int link = 0;
            while (term >> link) {
                check(link >= 1 && static_cast<std::size_t>(link) <= graph->links.size(),
                      "invalid link in reference report");
                mask |= std::size_t{1} << (link - 1);
            }
            coefficients[mask] += sign;
        }
        // The disconnected reference fixture ends before the term total.
        const bool expected_partial_report = name == "disconnected" && !reported_total && terms == 0;
        if ((!reported_total && !expected_partial_report) || coefficients != original_coefficients(*graph, *result)) {
            throw std::runtime_error("Polynomial differs from the reference term list for " + name);
        }
    }
}

void test_input_files(const std::filesystem::path& fixtures)
{
    struct ValidCase {
        const char* name;
        int nodes;
        std::size_t links;
        std::size_t mask;
        int coefficient;
        std::optional<std::size_t> terms;
    };
    constexpr ValidCase valid[] = {
        {"chain", 4, 3, 0b111, 1, 1},
        {"branching", 4, 4, 0b1111, -1, 3},
        {"cyclic", 4, 4, 0b1011, 1, 1},
        {"disconnected", 4, 2, 0, 0, 0},
        {"single-node", 1, 0, 0, 1, 1},
        {"large-39-20", 39, 20, (1u << 20) - 1, 1, 1},
        // Links 11 and 21 form a minimal path 1 -> 4 -> 10.
        {"random-10-22", 10, 22, (1u << 10) | (1u << 20), 1, std::nullopt},
    };
    for (const auto& [name, nodes, links, mask, coefficient, terms] : valid) {
        const std::string filename = std::string(name) + ".i";
        std::ifstream input(fixtures / "valid" / filename, std::ios::binary);
        check(input.is_open(), ("could not open fixture: " + filename).c_str());
        const auto graph = rapt::read_graph(input);
        check(graph && graph->nodes == nodes && graph->links.size() == links,
              ("valid graph rejected or imported incorrectly: " + filename).c_str());
        const auto result = rapt::analyze(*graph);
        check(result && original_coefficients(*graph, *result)[mask] == coefficient,
              ("unexpected polynomial coefficient: " + filename).c_str());
        if (terms) {
            check(result->term_count == *terms, ("unexpected term count: " + filename).c_str());
        }
    }
    constexpr std::pair<std::string_view, std::string_view> invalid[] = {
        {"bad-header.i", "Line 1: Expected node and link counts"},
        {"missing-link.i", "Line 3: Expected another link record"},
        {"duplicate-id.i", "Line 3: Duplicate link ID"},
        {"bad-endpoint.i", "Line 2: Link endpoints"},
        {"extra-data.i", "Line 3: Unexpected data"},
    };
    for (const auto& [filename, expected] : invalid) {
        std::ifstream input(fixtures / "invalid" / filename, std::ios::binary);
        check(input.is_open(), ("could not open fixture: " + std::string(filename)).c_str());
        const auto graph = rapt::read_graph(input);
        check(!graph && graph.error().starts_with(expected),
              ("wrong validation result: " + std::string(filename)).c_str());
    }
}

void benchmark(std::string_view kind)
{
    const bool at_limit = kind.starts_with("max-");
    rapt::Graph graph{at_limit ? rapt::max_nodes : 10, {}};
    const auto add = [&](int from, int to) {
        graph.links.push_back({static_cast<int>(graph.links.size() + 1), from, to});
    };
    if (kind == "max-chain") {
        for (int node = 1; node < rapt::max_links; ++node) {
            add(node, node + 1);
        }
        add(rapt::max_links, graph.nodes);
    } else if (kind == "max-parallel") {
        for (int id = 1; id <= rapt::max_links; ++id) {
            add(1, graph.nodes);
        }
    } else if (kind == "max-irrelevant" || kind == "max-partial") {
        const int path_links = kind == "max-irrelevant" ? 5 : 20;
        for (int index = 0; index < rapt::max_links; ++index) {
            const int path_index = index - (rapt::max_links - path_links);
            if (path_index < 0) {
                add(100 + index, 200 + index);
            } else {
                add(path_index + 1, path_index + 1 == path_links ? graph.nodes : path_index + 2);
            }
        }
    } else if (kind == "sparse") {
        for (int node = 1; node < 10; ++node) {
            add(node, node + 1);
        }
    } else if (kind == "branching" || kind == "cyclic" || kind == "max-branching") {
        const std::array<std::array<int, 2>, 15> edges{{
            {1, 2}, {1, 3}, {1, 4}, {1, 5}, {2, 6}, {2, 7}, {3, 6}, {3, 8},
            {4, 7}, {4, 9}, {5, 8}, {5, 9}, {6, 10}, {7, 10}, {8, 10}
        }};
        for (const auto& [from, to] : edges) {
            add(from, to);
        }
        add(9, 10);
        add(2, 9);
        add(3, 7);
        if (kind == "cyclic") {
            add(9, 2);
        } else {
            add(5, 6);
        }
        if (at_limit) {
            for (int node = 10; node < 15; ++node) {
                add(node, node + 1);
            }
            add(15, graph.nodes);
        }
    } else {
        throw std::runtime_error("unknown benchmark case");
    }

    if (at_limit) {
        std::stringstream input;
        input << std::setw(3) << graph.nodes << std::setw(3) << graph.links.size() << '\n';
        for (const auto& [id, from, to] : graph.links) {
            input << std::setw(3) << id << std::setw(3) << from << std::setw(3) << to << '\n';
        }
        auto imported = rapt::read_graph(input);
        check(imported && imported->nodes == 999 && imported->links.size() == 25,
              "could not import a graph at the new limit");
        graph = std::move(*imported);
    }

    const auto start = std::chrono::steady_clock::now();
    const auto result = rapt::analyze(graph);
    const auto duration = std::chrono::steady_clock::now() - start;
    check(result.has_value(), "benchmark failed");
    if (at_limit) {
        const std::size_t subsets = std::size_t{1} << graph.links.size();
        const int relevant = kind == "max-irrelevant" ? 5 : kind == "max-partial" ? 20 : rapt::max_links;
        check(result->link_indices.size() == static_cast<std::size_t>(relevant) &&
              result->coefficients.size() == (std::size_t{1} << relevant), "incorrect compact coefficient array size");
        const auto expected_terms = kind == "max-parallel" ? subsets - 1 :
                                    kind == "max-branching" ? 2047 : 1;
        check(result->term_count == expected_terms, "incorrect term count for maximum-size graph");
        if (expected_terms == 1) {
            const int path_links = kind == "max-irrelevant" ? 5 :
                                   kind == "max-partial" ? 20 : rapt::max_links;
            const auto path_mask = subsets - (std::size_t{1} << (rapt::max_links - path_links));
            check(result->coefficients.back() == 1 &&
                  result->original_mask(result->coefficients.size() - 1) == path_mask,
                  "incorrect polynomial for chain");
        }
    }
    std::ostringstream report;
    if (at_limit) {
        rapt::write_report(report, graph, *result, 250);
    } else {
        rapt::write_report(report, graph, *result);
    }
    std::cout << kind << ": " << graph.nodes << " nodes, " << graph.links.size() << " links, "
              << result->term_count << " terms, " << std::fixed << std::setprecision(3)
              << std::chrono::duration<double, std::milli>(duration).count() << " ms solver time, "
              << report.view().size() << (at_limit ? " preview bytes, " : " report bytes, ")
              << result->coefficients.size() * sizeof(std::int32_t) << " coefficient bytes";
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        std::cout << ", " << memory.PeakWorkingSetSize << " bytes peak process working set";
    }
#endif
    std::uint64_t checksum = 14695981039346656037ull;
    for (const auto coefficient : result->coefficients) {
        checksum = (checksum ^ static_cast<std::uint32_t>(coefficient)) * 1099511628211ull;
    }
    std::cout << ", checksum " << checksum;
    std::cout << '\n';
}

} // namespace

int main(int argc, char* argv[])
{
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--benchmark") {
            benchmark(argv[2]);
        } else if (argc == 3 && std::string_view(argv[1]) == "--inputs") {
            test_input_files(argv[2]);
        } else if (argc == 3) {
            test_reference_reports(argv[1], argv[2]);
        } else if (argc == 2) {
            test(argv[1]);
        } else {
            throw std::runtime_error("pass the sample path or --benchmark <case>");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
