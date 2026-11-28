#include "input_files.hpp"

#include <windows.h>

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using Path = std::filesystem::path;

void check(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct TestDirectory {
    Path path;

    TestDirectory()
    {
        const auto root = std::filesystem::temp_directory_path();
        wchar_t name[MAX_PATH]{};
        check(GetTempFileNameW(root.c_str(), L"rap", 0, name) != 0, "could not reserve test directory name");
        check(DeleteFileW(name) && CreateDirectoryW(name, nullptr), "could not create test directory");
        path = name;
    }

    ~TestDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void write(const Path& path, const char* content)
{
    std::ofstream file(path, std::ios::binary);
    file << content;
    file.close();
    check(static_cast<bool>(file), "could not write interrupted-save fixture");
}

void create_journal(const Path& path)
{
    std::filesystem::create_directory(path);
    write(path / L"owner", "Rapt input save v1\n");
}

void expect_pair(const Path& path, const rapt::Graph& graph, const rapt::Probabilities& values)
{
    std::ifstream graph_file(path, std::ios::binary);
    const auto read_graph = rapt::read_graph(graph_file);
    check(read_graph && *read_graph == graph, "saved graph did not match");
    std::ifstream csv(rapt::probability_path(path), std::ios::binary);
    const auto read_values = rapt::read_probabilities(csv, *read_graph);
    check(read_values && read_values->nodes == values.nodes && read_values->links == values.links,
          "saved probabilities did not match");
}

void test_input_pair(const Path& root)
{
    const auto path = root / L"example.i";
    const auto csv = rapt::probability_path(path);
    const auto journal = root / L"example.i.rapt-save";
    const rapt::Graph original{2, {{1, 1, 2}}};
    const rapt::Probabilities original_values{{0.9, 0.8}, {0.5}};
    const rapt::Graph edited{3, {{1, 1, 3}}};
    const rapt::Probabilities edited_values{{0.7, 0.6, 0.5}, {0.4}};

    check(rapt::recover_input_save(path).empty(), "a new graph unexpectedly required recovery");
    check(rapt::save_input_pair(path, original, original_values).empty(), "could not save original pair");
    expect_pair(path, original, original_values);
    check(!std::filesystem::exists(journal), "successful save left a journal");

    // A folder with a matching name belongs to its owner until a Rapt marker is verified.
    std::filesystem::create_directory(journal);
    write(journal / L"graph.backup", "unrelated content");
    check(rapt::recover_input_save(path).contains(L"ownership"), "unmarked folder accepted");
    check(rapt::save_input_pair(path, edited, edited_values).contains(L"ownership"),
          "save claimed an unrelated folder");
    write(journal / L"owner", "a different application");
    check(rapt::recover_input_save(path).contains(L"ownership"), "unknown owner marker accepted");
    std::ifstream unrelated(journal / L"graph.backup", std::ios::binary);
    std::string content;
    std::getline(unrelated, content);
    check(content == "unrelated content", "an unrelated file was changed or removed");
    unrelated.close();
    expect_pair(path, original, original_values);
    std::filesystem::remove(journal / L"owner");
    std::filesystem::remove(journal / L"graph.backup");
    std::filesystem::remove(journal);

    // Deny deletion (and thus replacement) of the old CSV during a real save.
    const auto lock = CreateFileW(csv.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(lock != INVALID_HANDLE_VALUE, "could not lock the original CSV");
    const auto save_error = rapt::save_input_pair(path, edited, edited_values);
    CloseHandle(lock);
    check(save_error.contains(L"restored"), "locked CSV did not trigger rollback");
    expect_pair(path, original, original_values);
    check(!std::filesystem::exists(journal), "rollback left a journal");

    // A crash during preparation leaves the old pair in place.
    create_journal(journal);
    write(journal / L"graph.new", "  3  1\r\n  1  1  3\r\n");
    check(rapt::recover_input_save(path).empty(), "could not clean up interrupted staging");
    expect_pair(path, original, original_values);
    check(!std::filesystem::exists(journal), "interrupted staging left a journal");

    // Model a process interrupted after replacing the graph and before replacing the CSV.
    create_journal(journal);
    std::filesystem::copy_file(path, journal / L"graph.backup");
    write(journal / L"probabilities.new", "type,id,probability\r\nnode,1,0.7\r\n");
    write(journal / L"ready", "1");
    write(path, "  3  1\r\n  1  1  3\r\n");
    check(rapt::recover_input_save(path).empty(), "could not recover an interrupted replacement");
    expect_pair(path, original, original_values);
    check(!std::filesystem::exists(journal), "recovery left a journal");

    check(rapt::save_input_pair(path, edited, edited_values).empty(), "could not replace graph pair");
    expect_pair(path, edited, edited_values);

    // If both staged files were consumed, the new pair had already committed.
    create_journal(journal);
    write(journal / L"graph.backup", "  2  1\r\n  1  1  2\r\n");
    write(journal / L"ready", "1");
    check(rapt::recover_input_save(path).empty(), "could not clean up a committed save");
    expect_pair(path, edited, edited_values);
    check(!std::filesystem::exists(journal), "committed pair left a journal");

    const auto new_path = root / L"new.i";
    const auto new_journal = root / L"new.i.rapt-save";
    create_journal(new_journal);
    write(new_journal / L"ready", "0");
    write(new_journal / L"probabilities.new", "node,1,0.7\r\n");
    write(new_path, "  3  1\r\n  1  1  3\r\n");
    check(rapt::recover_input_save(new_path).empty(), "could not recover an interrupted first save");
    check(!std::filesystem::exists(new_path) && !std::filesystem::exists(new_journal),
          "first-save recovery left a partial pair");
}

} // namespace

int main()
{
    try {
        const TestDirectory directory;
        test_input_pair(directory.path);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
