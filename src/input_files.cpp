#include "input_files.hpp"

#include <windows.h>

#include <array>
#include <fstream>
#include <optional>
#include <string_view>

namespace rapt {
namespace {

using Path = std::filesystem::path;
constexpr std::string_view journal_signature = "Rapt input save v1\n";

enum class JournalAccess { acquired, unowned, unavailable };

bool missing(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool remove_file(const Path& path)
{
    return DeleteFileW(path.c_str()) || missing(GetLastError());
}

std::optional<bool> regular_file(const Path& path)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        if (missing(GetLastError())) {
            return false;
        }
    } else if (!(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return true;
    }
    return std::nullopt;
}

bool flush_file(const Path& path)
{
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool flushed = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    return flushed;
}

bool stage(const Path& path, const auto& write)
{
    std::ofstream output(path, std::ios::binary);
    if (!output) {
        return false;
    }
    write(output);
    output.close();
    return output && flush_file(path);
}

bool replace(const Path& source, const Path& destination)
{
    return MoveFileExW(source.c_str(), destination.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

struct SaveJournal {
    const Path& graph;
    Path directory;
    Path staged_graph;
    Path staged_csv;
    Path backup;
    Path restored_graph;
    Path ready;
    HANDLE owner = INVALID_HANDLE_VALUE;
    bool remove_directory = false;

    explicit SaveJournal(const Path& graph_path)
        : graph(graph_path), directory(Path(graph).concat(L".rapt-save")),
          staged_graph(directory / L"graph.new"), staged_csv(directory / L"probabilities.new"),
          backup(directory / L"graph.backup"), restored_graph(directory / L"graph.restore"),
          ready(directory / L"ready")
    {
    }

    ~SaveJournal()
    {
        if (owner != INVALID_HANDLE_VALUE) {
            CloseHandle(owner);
        }
        if (remove_directory) {
            RemoveDirectoryW(directory.c_str());
        }
    }

    JournalAccess acquire(bool created)
    {
        const auto attributes = GetFileAttributesW(directory.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            return JournalAccess::unavailable;
        }
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return JournalAccess::unowned;
        }

        // The marker is also the exclusive lock. Open an existing marker without creating one.
        const auto marker = directory / L"owner";
        const auto access = GENERIC_READ | DELETE | (created ? GENERIC_WRITE : 0);
        owner = CreateFileW(marker.c_str(), access, 0, nullptr, created ? CREATE_NEW : OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (owner == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            remove_directory = created;
            return missing(error) ? JournalAccess::unowned : JournalAccess::unavailable;
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(owner, &info)) {
            return JournalAccess::unavailable;
        }
        if (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            return JournalAccess::unowned;
        }

        DWORD bytes = 0;
        if (created) {
            if (!WriteFile(owner, journal_signature.data(), static_cast<DWORD>(journal_signature.size()),
                           &bytes, nullptr) || bytes != journal_signature.size() || !FlushFileBuffers(owner)) {
                finish();
                return JournalAccess::unavailable;
            }
        } else {
            std::array<char, journal_signature.size() + 1> signature{};
            if (!ReadFile(owner, signature.data(), static_cast<DWORD>(signature.size()), &bytes, nullptr)) {
                return JournalAccess::unavailable;
            }
            if (std::string_view(signature.data(), bytes) != journal_signature) {
                return JournalAccess::unowned;
            }
        }
        return JournalAccess::acquired;
    }

    void finish()
    {
        FILE_DISPOSITION_INFO disposition{TRUE};
        remove_directory = SetFileInformationByHandle(owner, FileDispositionInfo, &disposition,
                                                      sizeof(disposition)) != FALSE;
    }

    bool recover() const
    {
        const auto marked = regular_file(ready);
        const auto graph_pending = regular_file(staged_graph);
        const auto csv_pending = regular_file(staged_csv);
        const auto backed_up = regular_file(backup);
        if (!marked || !graph_pending || !csv_pending || !backed_up || !regular_file(restored_graph)) {
            return false;
        }
        // Each successful rename consumes a staged file. A remaining CSV alone means
        // only the graph was replaced. Keep the backup until rollback is complete.
        if (*marked && !*graph_pending && *csv_pending) {
            std::ifstream marker(ready, std::ios::binary);
            const auto had_graph = marker.get();
            if (marker.peek() != std::char_traits<char>::eof() || marker.bad()) {
                return false;
            }
            if (had_graph == '1' && *backed_up) {
                if (!remove_file(restored_graph) ||
                    !CopyFileW(backup.c_str(), restored_graph.c_str(), TRUE) ||
                    !flush_file(restored_graph) || !replace(restored_graph, graph)) {
                    return false;
                }
            } else if (had_graph != '0' || *backed_up ||
                       (!replace(graph, staged_graph) && !missing(GetLastError()))) {
                return false;
            }
        }
        // Clear the marker first. Interrupted cleanup is safe to retry.
        return remove_file(ready) && remove_file(staged_graph) && remove_file(staged_csv) &&
               remove_file(backup) && remove_file(restored_graph);
    }

    std::wstring recovery_error(JournalAccess access) const
    {
        if (access == JournalAccess::unowned) {
            return L"Rapt could not verify ownership of this recovery folder. Check its contents and move it "
                   L"aside before retrying.\r\nRecovery folder: " + directory.wstring();
        }
        return L"Rapt could not resolve an interrupted save. Close any other app using these files and retry.\r\n"
               L"Recovery folder: " + directory.wstring();
    }
};

} // namespace

std::filesystem::path probability_path(const Path& graph)
{
    return graph.parent_path() / (graph.stem().wstring() + L"Prob.csv");
}

std::wstring recover_input_save(const Path& graph)
{
    SaveJournal journal(graph);
    if (GetFileAttributesW(journal.directory.c_str()) == INVALID_FILE_ATTRIBUTES && missing(GetLastError())) {
        return {};
    }
    const auto access = journal.acquire(false);
    if (access != JournalAccess::acquired || !journal.recover()) {
        return journal.recovery_error(access);
    }
    journal.finish();
    return {};
}

std::wstring save_input_pair(const Path& graph_path, const Graph& graph, const Probabilities& probabilities)
{
    SaveJournal journal(graph_path);
    const bool created = CreateDirectoryW(journal.directory.c_str(), nullptr) != FALSE;
    if (!created && GetLastError() != ERROR_ALREADY_EXISTS) {
        return L"The save folder could not be created.";
    }
    const auto access = journal.acquire(created);
    if (access != JournalAccess::acquired || !journal.recover()) {
        return journal.recovery_error(access);
    }

    const auto had_graph = regular_file(graph_path);
    if (!had_graph) {
        journal.finish();
        return L"The existing graph path could not be checked.";
    }
    const bool prepared =
        stage(journal.staged_graph, [&](auto& output) { write_graph(output, graph); }) &&
        stage(journal.staged_csv, [&](auto& output) { write_probabilities(output, probabilities); }) &&
        (!*had_graph || (CopyFileW(graph_path.c_str(), journal.backup.c_str(), TRUE) &&
                         flush_file(journal.backup))) &&
        stage(journal.ready, [&](auto& output) { output.put(*had_graph ? '1' : '0'); });

    std::wstring error;
    if (!prepared) {
        error = L"The graph and probabilities could not be prepared for saving.";
    } else if (!replace(journal.staged_graph, graph_path)) {
        error = L"The graph could not be saved.";
    } else if (!replace(journal.staged_csv, probability_path(graph_path))) {
        error = L"The probabilities could not be saved. Both files were restored to their previous state.";
    }
    if (!journal.recover()) {
        return journal.recovery_error(access);
    }
    journal.finish();
    return error;
}

} // namespace rapt
