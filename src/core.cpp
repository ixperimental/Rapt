#include "rapt/core.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <istream>
#include <ostream>
#include <string_view>

namespace rapt {
namespace {

constexpr std::size_t field_width = 3;
using NodeMask = std::uint64_t;
static_assert(1 + 2 * max_links <= std::numeric_limits<NodeMask>::digits);

bool blank(std::string_view text)
{
    return text.find_first_not_of(" \t\r") == std::string_view::npos;
}

// CSV fields are plain labels or numbers, optionally wrapped in double quotes.
std::string_view csv_field(std::string_view field)
{
    const auto first = field.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return field.substr(field.size());
    }
    field = field.substr(first, field.find_last_not_of(" \t\r") - first + 1);
    if (field.size() >= 2 && field.front() == '"' && field.back() == '"') {
        field.remove_prefix(1);
        field.remove_suffix(1);
    }
    return field;
}

bool csv_label(std::string_view field, std::string_view lowercase)
{
    return std::ranges::equal(field, lowercase, [](char actual, char expected) {
        if (actual >= 'A' && actual <= 'Z') {
            actual = static_cast<char>(actual - 'A' + 'a');
        }
        return actual == expected;
    });
}

template<std::size_t Count>
bool fields(std::string_view line, std::array<int, Count>& values)
{
    for (std::size_t index = 0; index < Count; ++index) {
        const auto offset = index * field_width;
        if (offset >= line.size()) {
            return false;
        }
        std::array<char, field_width> digits{};
        auto* end = digits.data();
        for (char character : line.substr(offset, field_width)) {
            if (character != ' ') {
                *end++ = character;
            }
        }
        const auto* begin = digits.data();
        if (digits.front() == '+') {
            ++begin;
            if (begin == end || *begin < '0' || *begin > '9') {
                return false;
            }
        }
        const auto [next, error] = std::from_chars(begin, end, values[index]);
        if (error != std::errc{} || next != end) {
            return false;
        }
    }
    return line.size() <= Count * field_width || blank(line.substr(Count * field_width));
}

bool valid_size(int nodes, std::size_t links)
{
    return nodes >= 1 && nodes <= max_nodes && links <= max_links;
}

bool valid_endpoints(const Link& link, int nodes)
{
    return link.from >= 1 && link.from <= nodes && link.to >= 1 && link.to <= nodes;
}

bool validate_link(const Link& link, const Graph& graph, std::array<bool, max_links + 1>& seen)
{
    if (!valid_endpoints(link, graph.nodes) || link.id < 1 ||
        static_cast<std::size_t>(link.id) > graph.links.size() || seen[link.id]) {
        return false;
    }
    seen[link.id] = true;
    return true;
}

void write_decimal(std::ostream& output, double value)
{
    const std::string text = decimal_string(value);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::unexpected<std::string> input_error(std::size_t line, std::string_view message)
{
    return std::unexpected("Line " + std::to_string(line) + ": " + std::string(message));
}

} // namespace

std::string decimal_string(double value)
{
    std::array<char, 32> buffer{};
    const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value).ptr;
    return {buffer.data(), end};
}

std::expected<Graph, std::string> read_graph(std::istream& input)
{
    std::size_t line_number = 0;
    bool dos_end = false;
    std::string line;
    const auto next_line = [&] {
        if (dos_end || !std::getline(input, line)) {
            return false;
        }
        ++line_number;
        if (const auto marker = line.find('\x1a'); marker != std::string::npos) {
            line.resize(marker);
            dos_end = true;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        return true;
    };

    std::array<int, 2> header{};
    if (!next_line() || !fields(line, header)) {
        return input_error(1, "Expected node and link counts in three-column fields.");
    }
    const auto [nodes, link_count] = header;
    if (link_count < 0 || !valid_size(nodes, static_cast<std::size_t>(link_count))) {
        return input_error(1, "Rapt supports 1-" + std::to_string(max_nodes) + " nodes and 0-" +
                              std::to_string(max_links) + " links for exact analysis.");
    }

    Graph graph{nodes, std::vector<Link>(static_cast<std::size_t>(link_count))};
    for (int index = 0; index < link_count; ++index) {
        std::array<int, 3> record{};
        if (!next_line()) {
            return input_error(line_number + 1, "Expected another link record.");
        }
        if (!fields(line, record)) {
            return input_error(line_number, "Expected link ID, origin, and destination in three-column fields.");
        }
        const auto [id, from, to] = record;
        const Link link{id, from, to};
        if (id < 1 || id > link_count) {
            return input_error(line_number, "Link ID must be between 1 and the declared link count.");
        }
        if (!valid_endpoints(link, nodes)) {
            return input_error(line_number, "Link endpoints must be between 1 and the node count.");
        }
        auto& slot = graph.links[static_cast<std::size_t>(id - 1)];
        if (slot.id != 0) {
            return input_error(line_number, "Duplicate link ID " + std::to_string(id) + ".");
        }
        slot = link;
    }

    while (next_line()) {
        if (!blank(line)) {
            return input_error(line_number, "Unexpected data after the declared link records.");
        }
    }
    if (input.bad() || (input.fail() && !input.eof())) {
        return input_error(line_number + 1, "Could not read the input file.");
    }
    return graph;
}

void write_graph(std::ostream& output, const Graph& graph)
{
    output << std::setw(3) << graph.nodes << std::setw(3) << graph.links.size() << "\r\n";
    for (const auto& [id, from, to] : graph.links) {
        output << std::setw(3) << id << std::setw(3) << from << std::setw(3) << to << "\r\n";
    }
}

Probabilities default_probabilities(const Graph& graph)
{
    return {std::vector<double>(graph.nodes, 1), std::vector<double>(graph.links.size(), 1)};
}

std::expected<Probabilities, std::string> read_probabilities(std::istream& input, const Graph& graph)
{
    if (!valid_size(graph.nodes, graph.links.size())) {
        return std::unexpected("Invalid graph for probabilities.");
    }
    auto result = default_probabilities(graph);
    std::array<bool, max_nodes> seen_nodes{};
    std::array<bool, max_links> seen_links{};
    std::size_t number = 0;
    bool first_record = true;
    bool has_values = false;
    for (std::string line; std::getline(input, line);) {
        ++number;
        std::string_view record(line);
        if (number == 1 && record.starts_with("\xEF\xBB\xBF")) {
            record.remove_prefix(3);
        }
        if (blank(record)) {
            continue;
        }
        const auto first = record.find(',');
        const auto second = first == std::string_view::npos ? first : record.find(',', first + 1);
        if (second == std::string_view::npos) {
            if (std::ranges::count(record, ';') >= 2) {
                return input_error(number, "Use commas between fields instead of semicolons, and use a decimal point (0.95).");
            }
            return input_error(number, "Expected three comma-separated fields: type, ID, probability.");
        }
        if (record.find(',', second + 1) != std::string_view::npos) {
            return input_error(number, "Expected three fields. Use a decimal point in probabilities (0.95).");
        }
        const auto type = csv_field(record.substr(0, first));
        const auto id_field = csv_field(record.substr(first + 1, second - first - 1));
        const auto probability_field = csv_field(record.substr(second + 1));
        const bool is_header = first_record && csv_label(type, "type") &&
                               csv_label(id_field, "id") && csv_label(probability_field, "probability");
        first_record = false;
        if (is_header) {
            continue;
        }
        const bool node = csv_label(type, "node");
        if (!node && !csv_label(type, "link")) {
            return input_error(number, "Expected node,ID,probability or link,ID,probability.");
        }
        auto& values = node ? result.nodes : result.links;
        auto* seen = node ? seen_nodes.data() : seen_links.data();
        int id{};
        const auto* id_limit = id_field.data() + id_field.size();
        const auto [id_end, id_error] = std::from_chars(id_field.data(), id_limit, id);
        if (id_error != std::errc{} || id_end != id_limit || id < 1 ||
            static_cast<std::size_t>(id) > values.size()) {
            return input_error(number, "ID does not match a component in the graph.");
        }
        if (seen[id - 1]) {
            return input_error(number, "Duplicate component probability.");
        }
        double value{};
        const auto* end = probability_field.data() + probability_field.size();
        const auto [value_end, value_error] = std::from_chars(probability_field.data(), end, value);
        if (value_error != std::errc{} || value_end != end || !std::isfinite(value) || value < 0 || value > 1) {
            return input_error(number, "Probability must be a decimal from 0 to 1. Use a decimal point (0.95).");
        }
        seen[id - 1] = true;
        values[id - 1] = value;
        has_values = true;
    }
    if (input.bad() || (input.fail() && !input.eof())) {
        return input_error(number + 1, "Could not read probabilities.");
    }
    if (!has_values) {
        return std::unexpected("The CSV must contain at least one node or link probability.");
    }
    return result;
}

void write_probabilities(std::ostream& output, const Probabilities& probabilities)
{
    output << "type,id,probability\r\n";
    const auto write = [&](std::string_view type, const std::vector<double>& values) {
        for (std::size_t index = 0; index < values.size(); ++index) {
            output << type << ',' << index + 1 << ',';
            write_decimal(output, values[index]);
            output << "\r\n";
        }
    };
    write("node", probabilities.nodes);
    write("link", probabilities.links);
}

std::expected<double, AnalysisError> evaluate_reliability(
    const Graph& graph, const Probabilities& probabilities, std::stop_token stop)
{
    if (!valid_size(graph.nodes, graph.links.size())) {
        return std::unexpected(AnalysisError::invalid_graph);
    }
    const auto valid = [](double p) { return std::isfinite(p) && p >= 0 && p <= 1; };
    if (probabilities.nodes.size() != static_cast<std::size_t>(graph.nodes) ||
        probabilities.links.size() != graph.links.size() ||
        !std::ranges::all_of(probabilities.nodes, valid) ||
        !std::ranges::all_of(probabilities.links, valid)) {
        return std::unexpected(AnalysisError::invalid_probabilities);
    }

    struct Arc {
        int link_slot;
        int destination;
        NodeMask destination_bit;
    };
    std::vector<std::vector<Arc>> outgoing(graph.nodes + 1);
    // Only the source and endpoints of links can be visited.
    std::array<NodeMask, max_nodes + 1> node_bits{};
    node_bits[1] = 1;
    int next_bit = 1;
    std::array<bool, max_links + 1> seen{};
    for (const auto& link : graph.links) {
        if (!validate_link(link, graph, seen)) {
            return std::unexpected(AnalysisError::invalid_graph);
        }
        auto& bit = node_bits[link.to];
        if (bit == 0) {
            bit = NodeMask{1} << next_bit++;
        }
        outgoing[link.from].push_back({graph.nodes + link.id, link.to, bit});
    }
    if (stop.stop_requested()) {
        return std::unexpected(AnalysisError::cancelled);
    }
    if (graph.nodes == 1) {
        return probabilities.nodes.front();
    }

    // Use separate slots for nodes and links, and condition each component only once.
    auto states = std::vector<double>{1};
    states.insert(states.end(), probabilities.nodes.begin(), probabilities.nodes.end());
    states.insert(states.end(), probabilities.links.begin(), probabilities.links.end());
    const double endpoints = states[1] * states[graph.nodes];
    if (endpoints == 0) {
        return 0.0;
    }
    // Both endpoints are required by every path. Factor them out before branching.
    states[1] = states[graph.nodes] = 1;

    // Return the first uncertain component on a path, zero for a guaranteed
    // path, or -1 if the terminal cannot be reached.
    struct Visit {
        int node;
        int first_uncertain;
    };
    std::array<Visit, max_links + 1> queue;
    const auto path = [&](bool certain_only) {
        NodeMask visited = node_bits[1];
        int size = 1;
        queue[0] = {1, 0};
        for (int index = 0; index < size; ++index) {
            const auto [node, first_uncertain] = queue[index];
            for (const auto& [link_slot, to, bit] : outgoing[node]) {
                if ((visited & bit) || states[to] == 0 || states[link_slot] == 0 ||
                    (certain_only && (states[to] != 1 || states[link_slot] != 1))) {
                    continue;
                }
                visited |= bit;
                int choice = first_uncertain;
                if (choice == 0) {
                    choice = states[link_slot] != 1 ? link_slot : states[to] != 1 ? to : 0;
                }
                if (to == graph.nodes) {
                    return choice;
                }
                queue[size++] = {to, choice};
            }
        }
        return -1;
    };
    const auto solve = [&](auto&& self) -> double {
        if (stop.stop_requested()) {
            return 0;
        }
        const auto component = path(false);
        if (component < 0) {
            return 0;
        }
        if (component == 0 || path(true) == 0) {
            return 1;
        }
        // Condition on the same component across all paths, then restore it for sibling branches.
        const double p = states[component];
        states[component] = 1;
        const double working = self(self);
        states[component] = 0;
        const double failed = self(self);
        states[component] = p;
        return std::lerp(failed, working, p);
    };
    const double result = endpoints * solve(solve);
    if (stop.stop_requested()) {
        return std::unexpected(AnalysisError::cancelled);
    }
    return result;
}

std::expected<Polynomial, AnalysisError> analyze(
    const Graph& graph, std::stop_token stop, const Progress& progress)
{
    if (!valid_size(graph.nodes, graph.links.size())) {
        return std::unexpected(AnalysisError::invalid_graph);
    }

    using Mask = std::uint32_t;
    static_assert(max_links <= std::numeric_limits<std::int32_t>::digits);
    struct Arc {
        Mask link;
        std::size_t destination;
    };

    std::vector<std::vector<Arc>> outgoing(static_cast<std::size_t>(graph.nodes));
    std::vector<std::vector<std::size_t>> reverse(static_cast<std::size_t>(graph.nodes));
    std::vector<std::vector<std::size_t>> forward(static_cast<std::size_t>(graph.nodes));
    std::array<bool, max_links + 1> seen{};
    std::vector<std::size_t> candidates;
    for (std::size_t index = 0; index < graph.links.size(); ++index) {
        const auto& link = graph.links[index];
        if (!validate_link(link, graph, seen)) {
            return std::unexpected(AnalysisError::invalid_graph);
        }
        // A simple source-to-terminal path never uses these arcs.
        if (link.from == link.to || link.to == 1 || link.from == graph.nodes) {
            continue;
        }
        candidates.push_back(index);
        forward[static_cast<std::size_t>(link.from - 1)].push_back(
            static_cast<std::size_t>(link.to - 1));
        reverse[static_cast<std::size_t>(link.to - 1)].push_back(
            static_cast<std::size_t>(link.from - 1));
    }
    const auto reachable = [](const std::vector<std::vector<std::size_t>>& adjacency, std::size_t start) {
        std::vector<bool> visited(adjacency.size());
        std::vector<std::size_t> pending{start};
        visited[start] = true;
        while (!pending.empty()) {
            const auto node = pending.back();
            pending.pop_back();
            for (const auto next : adjacency[node]) {
                if (!visited[next]) {
                    visited[next] = true;
                    pending.push_back(next);
                }
            }
        }
        return visited;
    };
    // An arc can affect reachability only if its tail is reachable from the source
    // and its head can reach the terminal.
    const auto from_source = reachable(forward, 0);
    const auto to_terminal = reachable(reverse, static_cast<std::size_t>(graph.nodes - 1));
    std::vector<std::size_t> relevant_links;
    for (const auto index : candidates) {
        const auto& link = graph.links[index];
        if (from_source[static_cast<std::size_t>(link.from - 1)] &&
            to_terminal[static_cast<std::size_t>(link.to - 1)]) {
            outgoing[static_cast<std::size_t>(link.from - 1)].push_back(
                {Mask{1} << relevant_links.size(), static_cast<std::size_t>(link.to - 1)});
            relevant_links.push_back(index);
        }
    }
    const auto relevant_state_count = Mask{1} << relevant_links.size();
    const auto work_total = relevant_state_count * (relevant_links.size() + 1);
    std::size_t work_done = 0;
    int last_percent = -1;
    const auto checkpoint = [&] {
        const auto percent = static_cast<int>(100 * work_done / work_total);
        if (!stop.stop_requested() && progress && percent != last_percent) {
            progress(percent);
            last_percent = percent;
        }
        return !stop.stop_requested();
    };
    if (!checkpoint()) {
        return std::unexpected(AnalysisError::cancelled);
    }

    Polynomial result{std::vector<std::int32_t>(relevant_state_count), 0, std::move(relevant_links)};
    std::vector<std::uint32_t> reached(graph.nodes);
    std::vector<std::size_t> pending;
    pending.reserve(static_cast<std::size_t>(graph.nodes));
    for (Mask state = 0; state < relevant_state_count; ++state) {
        // A new generation marks visits without clearing the array for each subset.
        const auto generation = state + 1;
        reached[0] = generation;
        pending.clear();
        pending.push_back(0);
        while (!pending.empty() && reached.back() != generation) {
            const auto node = pending.back();
            pending.pop_back();
            for (const auto& arc : outgoing[node]) {
                if ((arc.link & state) && reached[arc.destination] != generation) {
                    reached[arc.destination] = generation;
                    pending.push_back(arc.destination);
                }
            }
        }
        result.coefficients[state] = reached.back() == generation;
        if ((++work_done % 4096) == 0 && !checkpoint()) {
            return std::unexpected(AnalysisError::cancelled);
        }
    }

    // A state's reachability equals the sum of coefficients for its subsets.
    // Invert those sums in place, one link bit at a time.
    for (Mask bit = 1; bit < relevant_state_count; bit <<= 1) {
        for (Mask block = 0; block < relevant_state_count; block += 2 * bit) {
            for (Mask offset = 0; offset < bit; ++offset) {
                result.coefficients[block + bit + offset] -= result.coefficients[block + offset];
            }
            work_done += 2 * bit;
            if (work_done % 4096 == 0 && !checkpoint()) {
                return std::unexpected(AnalysisError::cancelled);
            }
        }
    }

    result.term_count = static_cast<std::size_t>(std::ranges::count_if(result.coefficients,
        [](std::int32_t value) { return value != 0; }));
    if (!checkpoint()) {
        return std::unexpected(AnalysisError::cancelled);
    }
    return result;
}

std::size_t Polynomial::original_mask(std::size_t compact_mask) const
{
    std::size_t mask = 0;
    for (auto bits = compact_mask; bits != 0; bits &= bits - 1) {
        mask |= std::size_t{1} << link_indices[std::countr_zero(bits)];
    }
    return mask;
}

bool write_report(std::ostream& output, const Graph& graph, const Polynomial& result,
                  std::size_t term_limit, std::stop_token stop)
{
    if (!output || stop.stop_requested()) {
        return false;
    }
    output << "Source: 1   Terminal: " << graph.nodes
           << "   Nodes: " << graph.nodes << "   Links: " << graph.links.size() << "\r\n\r\n"
           << "Incidence matrix (rows: nodes, columns: link IDs)\r\n    ";
    for (const auto& link : graph.links) {
        output << std::setw(4) << link.id;
    }
    output << "\r\n";
    for (int node = 1; node <= graph.nodes; ++node) {
        if (!output || stop.stop_requested()) {
            return false;
        }
        output << std::setw(3) << node << ':';
        for (const auto& link : graph.links) {
            output << std::setw(4) << (static_cast<int>(link.to == node) -
                                      static_cast<int>(link.from == node));
        }
        output << "\r\n";
    }

    output << "\r\nSymbolic reliability (pN is the probability that link N works)\r\n"
           << "Nonzero terms: " << result.term_count << "\r\n\r\nR =";
    if (result.term_count == 0) {
        output << " 0";
    }
    std::size_t shown = 0;
    for (std::size_t state = 0; state < result.coefficients.size() && shown < term_limit; ++state) {
        if (!output || ((state & 1023) == 0 && stop.stop_requested())) {
            return false;
        }
        const auto coefficient = result.coefficients[state];
        if (coefficient == 0) {
            continue;
        }
        if (shown++ == 0) {
            output << (coefficient < 0 ? " -" : " ");
        } else {
            output << (coefficient < 0 ? "\r\n    - " : "\r\n    + ");
        }
        const auto magnitude = coefficient < 0 ? -coefficient : coefficient;
        bool needs_operator = magnitude != 1 || state == 0;
        if (needs_operator) {
            output << magnitude;
        }
        for (auto links = state; links != 0; links &= links - 1) {
            if (needs_operator) {
                output << '*';
            }
            output << 'p' << graph.links[result.link_indices[std::countr_zero(links)]].id;
            needs_operator = true;
        }
    }
    if (shown < result.term_count) {
        output << "\r\n\r\nShowing " << shown << " of " << result.term_count
               << " terms. Save Report exports the complete polynomial.";
    }
    output << "\r\n";
    return output && !stop.stop_requested();
}

bool write_calculated_reliability(std::ostream& output, const Graph& graph, const Polynomial& result,
                                  double reliability, std::size_t term_limit, std::stop_token stop)
{
    if (!output || stop.stop_requested()) {
        return false;
    }
    output << "\r\nCalculated reliability\r\nR = ";
    write_decimal(output, reliability);
    output << "\r\n\r\n";
    if (graph.nodes == 1) {
        output << "R = N1\r\n";
    } else if (result.term_count == 0) {
        output << "R = 0 (no directed path)\r\n";
    } else if (result.term_count > term_limit) {
        output << "R = sum over all link sets S of\r\n"
               << "    c(S) * product of L values in S * product of N values at distinct endpoints in S.\r\n"
               << "c(S) = sum over subsets T of S of (-1)^(|S|-|T|) * connected(T).\r\n"
               << "connected(T) is 1 if links T connect source to terminal by a directed path, or 0 otherwise.\r\n"
               << "Save Report exports the expanded formula.\r\n";
    } else {
        // Each link contributes at most two distinct nodes. Pack just those nodes,
        // in ID order, so printing a term does not scan the full graph.
        std::array<bool, max_nodes + 1> used{};
        for (const auto index : result.link_indices) {
            const auto& link = graph.links[index];
            used[link.from] = used[link.to] = true;
        }
        std::array<NodeMask, max_nodes + 1> node_bits{};
        std::vector<int> node_ids;
        for (int id = 1; id <= graph.nodes; ++id) {
            if (used[id]) {
                node_bits[id] = NodeMask{1} << node_ids.size();
                node_ids.push_back(id);
            }
        }
        std::vector<NodeMask> endpoint_masks;
        for (const auto index : result.link_indices) {
            const auto& link = graph.links[index];
            endpoint_masks.push_back(node_bits[link.from] | node_bits[link.to]);
        }

        output << "R =";
        std::size_t written = 0;
        for (std::size_t mask = 1; mask < result.coefficients.size() && written < result.term_count; ++mask) {
            if (!output || ((mask & 1023) == 0 && stop.stop_requested())) {
                return false;
            }
            const auto coefficient = result.coefficients[mask];
            if (coefficient == 0) {
                continue;
            }
            output << (written == 0 ? " " : "\r\n    ");
            if (coefficient < 0) {
                output << "- ";
            } else if (written != 0) {
                output << "+ ";
            }
            ++written;
            const auto magnitude = coefficient < 0 ? -static_cast<std::int64_t>(coefficient) : coefficient;
            if (magnitude != 1) {
                output << magnitude << " * ";
            }
            NodeMask nodes = 0;
            for (auto remaining = mask; remaining != 0; remaining &= remaining - 1) {
                const auto bit = std::countr_zero(remaining);
                const auto& link = graph.links[result.link_indices[bit]];
                output << 'L' << link.id << " * ";
                nodes |= endpoint_masks[bit];
            }
            output << 'N' << node_ids[std::countr_zero(nodes)];
            for (nodes &= nodes - 1; nodes != 0; nodes &= nodes - 1) {
                output << " * N" << node_ids[std::countr_zero(nodes)];
            }
        }
        output << "\r\n";
    }
    return output && !stop.stop_requested();
}

} // namespace rapt
