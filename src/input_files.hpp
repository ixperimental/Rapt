#pragma once

#include "rapt/core.hpp"

#include <filesystem>
#include <string>

namespace rapt {

std::filesystem::path probability_path(const std::filesystem::path& graph);

// An empty error string means the operation succeeded.
std::wstring recover_input_save(const std::filesystem::path& graph);
std::wstring save_input_pair(const std::filesystem::path& graph_path, const Graph& graph,
                             const Probabilities& probabilities);

} // namespace rapt
