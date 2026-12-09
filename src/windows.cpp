#include "rapt/core.hpp"
#include "input_files.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <array>
#include <charconv>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string_view>
#include <thread>
#include <utility>

namespace {

constexpr int open_id = 100;
constexpr int analyze_id = 101;
constexpr int cancel_id = 102;
constexpr int save_id = 103;
constexpr int save_graph_id = 104;
constexpr int graph_text_id = 108;
constexpr int probability_table_id = 110;
constexpr int open_probabilities_id = 107;
constexpr int apply_graph_id = 111;
constexpr UINT analysis_progress = WM_APP + 1;
constexpr UINT analysis_finished = WM_APP + 2;
constexpr UINT numeric_started = WM_APP + 3;
constexpr UINT export_finished = WM_APP + 4;
constexpr std::size_t preview_terms = 250;
constexpr std::size_t large_report_terms = 1'000'000;

using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;

std::wstring as_wide(std::string_view ascii)
{
    return {ascii.begin(), ascii.end()};
}

void show_error(HWND owner, const wchar_t* message)
{
    MessageBoxW(owner, message, L"Rapt", MB_OK | MB_ICONERROR);
}

template<class Dialog>
std::optional<Path> choose_file(HWND owner, REFCLSID clsid, const COMDLG_FILTERSPEC& filter,
                                const wchar_t* extension)
{
    ComPtr<Dialog> dialog;
    HRESULT status = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(dialog.GetAddressOf()));
    if (SUCCEEDED(status)) {
        status = dialog->SetFileTypes(1, &filter);
    }
    if (SUCCEEDED(status)) {
        status = dialog->SetDefaultExtension(extension);
    }
    if (FAILED(status)) {
        show_error(owner, L"Windows could not open the file picker.");
        return std::nullopt;
    }
    status = dialog->Show(owner);
    if (status == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return std::nullopt;
    }
    ComPtr<IShellItem> item;
    if (SUCCEEDED(status)) {
        status = dialog->GetResult(item.GetAddressOf());
    }
    PWSTR path = nullptr;
    if (SUCCEEDED(status)) {
        status = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
    }
    if (FAILED(status)) {
        show_error(owner, L"The file picker could not return a local file path.");
        return std::nullopt;
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned_path(path, CoTaskMemFree);
    return Path(owned_path.get());
}

struct TemporaryFile {
    Path path;
    bool owned = false;

    explicit TemporaryFile(const Path& destination)
    {
        GUID id{};
        wchar_t name[40]{};
        if (SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, ARRAYSIZE(name))) {
            path = destination.parent_path() / (std::wstring(name) + L".tmp");
        }
    }

    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;

    ~TemporaryFile()
    {
        if (owned) {
            DeleteFileW(path.c_str());
        }
    }

    bool replace(const Path& destination)
    {
        if (!MoveFileExW(path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return false;
        }
        owned = false;
        return true;
    }
};

// Keep the system error from the write that actually failed while buffering report output.
class ReportBuffer final : public std::streambuf {
public:
    explicit ReportBuffer(HANDLE file) : file_(file)
    {
        setp(buffer_.data(), buffer_.data() + buffer_.size());
    }

    DWORD error() const { return error_; }

private:
    int sync() override
    {
        if (error_ != ERROR_SUCCESS) {
            return -1;
        }
        auto* next = pbase();
        while (next != pptr()) {
            DWORD written = 0;
            if (!WriteFile(file_, next, static_cast<DWORD>(pptr() - next), &written, nullptr)) {
                error_ = GetLastError();
                return -1;
            }
            if (written == 0) {
                error_ = ERROR_WRITE_FAULT;
                return -1;
            }
            next += written;
        }
        setp(buffer_.data(), buffer_.data() + buffer_.size());
        return 0;
    }

    int_type overflow(int_type next) override
    {
        if (sync() != 0) {
            return traits_type::eof();
        }
        if (!traits_type::eq_int_type(next, traits_type::eof())) {
            *pptr() = traits_type::to_char_type(next);
            pbump(1);
        }
        return traits_type::not_eof(next);
    }

    HANDLE file_;
    std::array<char, 64 * 1024> buffer_;
    DWORD error_ = ERROR_SUCCESS;
};

DWORD stage_report(TemporaryFile& temporary, const auto& write)
{
    if (temporary.path.empty()) {
        return ERROR_INVALID_NAME;
    }
    const auto file = CreateFileW(temporary.path.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    temporary.owned = true;
    const std::unique_ptr<void, decltype(&CloseHandle)> handle(file, CloseHandle);
    ReportBuffer buffer(file);
    std::ostream output(&buffer);
    const bool written = write(output);
    if (written) {
        output.flush();
    }
    if (buffer.error() != ERROR_SUCCESS) {
        return buffer.error();
    }
    if (!written || !output) {
        return ERROR_WRITE_FAULT;
    }
    return FlushFileBuffers(file) ? ERROR_SUCCESS : GetLastError();
}

bool is_disk_full(DWORD error)
{
    return error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL ||
           error == ERROR_DISK_QUOTA_EXCEEDED;
}

std::string editor_text(HWND editor)
{
    const auto length = GetWindowTextLengthW(editor);
    std::wstring wide(static_cast<std::size_t>(length) + 1, L'\0');
    wide.resize(GetWindowTextW(editor, wide.data(), length + 1));
    std::string text;
    text.reserve(wide.size());
    for (const auto ch : wide) {
        if (ch > 127) {
            throw std::invalid_argument("Expected plain ASCII input.");
        }
        text.push_back(static_cast<char>(ch));
    }
    return text;
}

class App {
public:
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            auto* app = static_cast<App*>(create->lpCreateParams);
            app->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (app) {
            try {
                return app->dispatch(message, wparam, lparam);
            } catch (const std::exception&) {
                show_error(window, L"Rapt could not complete the operation.");
                if (message == WM_NCCREATE) {
                    return FALSE;
                }
                if (message == WM_CREATE) {
                    return -1;
                }
                app->update_buttons();
                return 0;
            }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    ~App()
    {
        if (report_font_) {
            DeleteObject(report_font_);
        }
        if (heading_font_) {
            DeleteObject(heading_font_);
        }
    }

private:
    enum class ExportOutcome : WPARAM { saved, cancelled, disk_full, failed };

    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam)
    {
        switch (message) {
        case WM_CREATE:
            return create_controls() ? 0 : -1;
        case WM_SIZE:
            if (open_ && wparam != SIZE_MINIMIZED) {
                layout(LOWORD(lparam), HIWORD(lparam));
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(window_, &paint);
            RECT frame = results_frame_;
            for (int i = 0; i < scale(3); ++i) {
                FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                InflateRect(&frame, -1, -1);
            }
            EndPaint(window_, &paint);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* sizing = reinterpret_cast<MINMAXINFO*>(lparam);
            sizing->ptMinTrackSize = {scale(860), scale(380)};
            return 0;
        }
        case WM_DPICHANGED: {
            // Per-monitor-v2 awareness: rescale fonts, then let the MoveWindow
            // trigger WM_SIZE and lay every control out at the new DPI.
            dpi_ = HIWORD(wparam);
            recreate_fonts();
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            MoveWindow(window_, suggested->left, suggested->top,
                       suggested->right - suggested->left,
                       suggested->bottom - suggested->top, TRUE);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wparam)) {
            case open_id: open_graph(); break;
            case open_probabilities_id: open_probabilities(); break;
            case analyze_id: start_analysis(); break;
            case cancel_id: cancel_analysis(); break;
            case save_id: export_report(); break;
            case save_graph_id: save_inputs(); break;
            case apply_graph_id: apply_graph(); break;
            case graph_text_id:
                if (HIWORD(wparam) == EN_CHANGE && !loading_) {
                    graph_draft_ = true;
                    inputs_changed();
                    SetWindowTextW(status_, L"Apply graph changes to update the probability table.");
                }
                break;
            default: return DefWindowProcW(window_, message, wparam, lparam);
            }
            return 0;
        case WM_NOTIFY: {
            const auto* notice = reinterpret_cast<const NMHDR*>(lparam);
            if (notice->idFrom == probability_table_id) {
                return probability_notification(*notice);
            }
            return 0;
        }
        case analysis_progress:
            if (worker_.joinable() && !worker_.get_stop_token().stop_requested()) {
                SendMessageW(progress_, PBM_SETPOS, wparam, 0);
            }
            return 0;
        case numeric_started:
            if (worker_.joinable() && !worker_.get_stop_token().stop_requested()) {
                SetWindowTextW(status_, L"Calculating numeric reliability…");
                SetWindowLongPtrW(progress_, GWL_STYLE, GetWindowLongPtrW(progress_, GWL_STYLE) | PBS_MARQUEE);
                SendMessageW(progress_, PBM_SETMARQUEE, TRUE, 0);
            }
            return 0;
        case analysis_finished:
            finish_analysis();
            return 0;
        case export_finished:
            finish_export(static_cast<ExportOutcome>(wparam));
            return 0;
        case WM_CLOSE:
            if (!confirm_discard()) {
                return 0;
            }
            if (worker_.joinable()) {
                closing_ = true;
                cancel_analysis();
            } else {
                DestroyWindow(window_);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wparam, lparam);
        }
    }

    HWND control(DWORD ex_style, const wchar_t* type, const wchar_t* label,
                 DWORD style, int id = 0)
    {
        auto child = CreateWindowExW(ex_style, type, label, WS_CHILD | WS_VISIBLE | style,
                                     0, 0, 0, 0, window_,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     GetModuleHandleW(nullptr), nullptr);
        if (child) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), 0);
        }
        return child;
    }

    bool create_controls()
    {
        dpi_ = GetDpiForWindow(window_);
        open_ = control(0, L"BUTTON", L"&Open Graph", WS_TABSTOP, open_id);
        open_probabilities_ = control(0, L"BUTTON", L"Open &Probabilities", WS_TABSTOP, open_probabilities_id);
        analyze_ = control(0, L"BUTTON", L"&Analyze", WS_TABSTOP, analyze_id);
        cancel_ = control(0, L"BUTTON", L"&Cancel", WS_TABSTOP, cancel_id);
        save_ = control(0, L"BUTTON", L"&Save Report", WS_TABSTOP, save_id);
        save_graph_ = control(0, L"BUTTON", L"Save &Graph and Probabilities", WS_TABSTOP, save_graph_id);
        file_ = control(0, L"STATIC", L"Untitled graph", SS_PATHELLIPSIS | SS_NOPREFIX);
        graph_help_ = control(0, L"STATIC", L"Graph", SS_NOPREFIX);
        apply_graph_ = control(0, L"BUTTON", L"Apply Graph Changes", WS_TABSTOP, apply_graph_id);
        probability_help_ = control(0, L"STATIC", L"Probabilities", SS_NOPREFIX);
        results_label_ = control(0, L"STATIC", L"Results", SS_NOPREFIX);
        reliability_summary_ = control(0, L"STATIC", L"Calculated reliability: —", SS_NOPREFIX);
        constexpr DWORD editor_style = WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN |
                                      ES_AUTOHSCROLL | ES_AUTOVSCROLL | WS_HSCROLL | WS_VSCROLL;
        graph_text_ = control(WS_EX_CLIENTEDGE, L"EDIT", L"  2  1\r\n  1  1  2\r\n", editor_style, graph_text_id);
        probability_table_ = control(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
            WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | LVS_EDITLABELS,
            probability_table_id);
        report_ = control(0, L"EDIT", L"Select Analyze to calculate reliability.",
                          editor_style | ES_READONLY);
        status_ = control(0, L"STATIC", L"Ready", SS_NOPREFIX);
        progress_ = control(0, PROGRESS_CLASSW, L"", PBS_SMOOTH);
        if (!open_ || !open_probabilities_ || !analyze_ || !cancel_ || !save_ || !save_graph_ || !file_ ||
            !graph_text_ || !probability_table_ || !graph_help_ || !probability_help_ ||
            !results_label_ || !reliability_summary_ || !apply_graph_ || !report_ || !status_ || !progress_) {
            return false;
        }
        ListView_SetUnicodeFormat(probability_table_, TRUE);
        ListView_SetExtendedListViewStyle(probability_table_, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
        int column_index = 0;
        for (const auto* title : {L"Probability", L"Type", L"ID"}) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_WIDTH;
            column.pszText = const_cast<wchar_t*>(title);
            column.cx = scale(66);
            ListView_InsertColumn(probability_table_, column_index++, &column);
        }
        // Native label editing targets logical column zero, so keep Probability there.
        int display_order[] = {1, 2, 0};
        if (!ListView_SetColumnOrderArray(probability_table_, 3, display_order)) {
            return false;
        }
        node_values_.fill(1.0);
        link_values_.fill(1.0);
        graph_ = rapt::Graph{2, {{1, 1, 2}}};
        sync_probability_rows(*graph_);
        recreate_fonts();
        SendMessageW(progress_, PBM_SETRANGE32, 0, 100);
        loading_ = false;
        update_buttons();
        return true;
    }

    void recreate_fonts()
    {
        if (heading_font_) {
            DeleteObject(heading_font_);
        }
        if (report_font_) {
            DeleteObject(report_font_);
        }
        heading_font_ = CreateFontW(-scale(20), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if (heading_font_) {
            for (auto heading : {graph_help_, probability_help_, results_label_}) {
                SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(heading_font_), 0);
            }
        }
        report_font_ = CreateFontW(-scale(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        if (report_font_) {
            for (auto editor : {graph_text_, report_}) {
                SendMessageW(editor, WM_SETFONT, reinterpret_cast<WPARAM>(report_font_), 0);
            }
        }
    }

    int scale(int value) const
    {
        return MulDiv(value, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI);
    }

    void layout(int width, int height)
    {
        const auto margin = scale(16);
        const auto gap = scale(8);
        int x = margin;
        MoveWindow(analyze_, width - margin - scale(150), margin, scale(150), scale(44), TRUE);
        for (const auto& [button, button_width] :
             std::array{std::pair{open_, 104}, std::pair{open_probabilities_, 134},
                        std::pair{save_graph_, 178}, std::pair{cancel_, 78}, std::pair{save_, 104}}) {
            MoveWindow(button, x, margin, scale(button_width), scale(32), TRUE);
            x += scale(button_width) + gap;
        }
        const int content_width = width - 2 * margin;
        const int pane_gap = 2 * gap;
        const int graph_width = scale(156);
        const int probability_width = scale(184);
        const int probability_x = margin + graph_width + pane_gap;
        const int right_x = probability_x + probability_width + pane_gap;
        const int right_width = width - margin - right_x;
        MoveWindow(file_, margin, scale(60), content_width, scale(22), TRUE);
        MoveWindow(graph_help_, margin, scale(88), graph_width, scale(28), TRUE);
        MoveWindow(probability_help_, probability_x, scale(88), probability_width, scale(28), TRUE);
        MoveWindow(graph_text_, margin, scale(119), graph_width, height - scale(201), TRUE);
        MoveWindow(apply_graph_, margin, height - scale(76), graph_width, scale(30), TRUE);
        MoveWindow(probability_table_, probability_x, scale(119), probability_width, height - scale(165), TRUE);
        ListView_SetColumnWidth(probability_table_, 0, scale(78));
        ListView_SetColumnWidth(probability_table_, 1, scale(48));
        ListView_SetColumnWidth(probability_table_, 2, scale(34));
        MoveWindow(results_label_, right_x, scale(88), right_width, scale(28), TRUE);
        MoveWindow(reliability_summary_, right_x, scale(119), right_width, scale(22), TRUE);
        InvalidateRect(window_, &results_frame_, TRUE);
        results_frame_ = {right_x, scale(145), right_x + right_width, height - scale(46)};
        const int border = scale(3);
        MoveWindow(report_, right_x + border, results_frame_.top + border, right_width - 2 * border,
                   results_frame_.bottom - results_frame_.top - 2 * border, TRUE);
        InvalidateRect(window_, &results_frame_, FALSE);
        MoveWindow(status_, margin, height - scale(34), width - scale(218), scale(22), TRUE);
        MoveWindow(progress_, width - margin - scale(174), height - scale(33), scale(174), scale(17), TRUE);
    }

    void update_buttons() const
    {
        const bool busy = worker_.joinable();
        EnableWindow(open_, !busy);
        EnableWindow(apply_graph_, !busy && graph_draft_);
        EnableWindow(open_probabilities_, !busy && !graph_draft_);
        EnableWindow(analyze_, !busy && !graph_draft_);
        EnableWindow(save_graph_, !busy && !graph_draft_);
        EnableWindow(probability_table_, !graph_draft_);
        SendMessageW(graph_text_, EM_SETREADONLY, busy, 0);
        EnableWindow(cancel_, busy && !worker_.get_stop_token().stop_requested());
        EnableWindow(save_, !busy && report_current_);
    }

    void inputs_changed()
    {
        dirty_ = true;
        report_current_ = false;
        SetWindowTextW(reliability_summary_, L"Calculated reliability: —");
        SetWindowTextW(report_, graph_draft_ ? L"Apply graph changes to continue." :
                                             L"Select Analyze to update the results.");
        update_buttons();
    }

    double& probability_at(int row)
    {
        return row < visible_nodes_ ? node_values_[row] : link_values_[row - visible_nodes_];
    }

    LRESULT probability_notification(const NMHDR& notice)
    {
        switch (notice.code) {
        case LVN_BEGINLABELEDITW:
            if (loading_ || worker_.joinable()) {
                return TRUE;
            }
            SendMessageW(ListView_GetEditControl(probability_table_), EM_SETLIMITTEXT, 32, 0);
            return FALSE;
        case NM_DBLCLK: {
            const auto& clicked = reinterpret_cast<const NMITEMACTIVATE&>(notice);
            if (clicked.iItem >= 0 && !worker_.joinable()) {
                ListView_EditLabel(probability_table_, clicked.iItem);
            }
            return 0;
        }
        case LVN_KEYDOWN:
            if (reinterpret_cast<const NMLVKEYDOWN&>(notice).wVKey == VK_F2 && !worker_.joinable()) {
                const int row = ListView_GetNextItem(probability_table_, -1, LVNI_SELECTED);
                if (row >= 0) {
                    ListView_EditLabel(probability_table_, row);
                }
            }
            return 0;
        case LVN_ENDLABELEDITW: {
            const auto& edit = reinterpret_cast<const NMLVDISPINFOW&>(notice).item;
            if (!edit.pszText || edit.iItem < 0 || loading_ || worker_.joinable()) {
                return FALSE;
            }
            const std::wstring_view wide(edit.pszText);
            std::string text;
            text.reserve(wide.size());
            for (const auto ch : wide) {
                if (ch > 127) {
                    SetWindowTextW(status_, L"Use plain ASCII characters for the probability.");
                    return FALSE;
                }
                text.push_back(static_cast<char>(ch));
            }
            double value{};
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) {
                SetWindowTextW(status_,
                    L"Enter a decimal probability between 0 and 1, for example 0.5 or 1e-3.");
                return FALSE;
            }
            if (value < 0 || value > 1) {
                SetWindowTextW(status_, L"The probability must be between 0 and 1.");
                return FALSE;
            }
            // Returning FALSE keeps the control from storing the typed text; store
            // the normalized shortest form instead.
            auto normalized = as_wide(rapt::decimal_string(value));
            ListView_SetItemText(probability_table_, edit.iItem, 0, normalized.data());
            auto& current = probability_at(edit.iItem);
            if (current != value) {
                current = value;
                probabilities_dirty_ = true;
                inputs_changed();
                SetWindowTextW(status_, L"Probability updated");
            }
            return FALSE;
        }
        default:
            return 0;
        }
    }

    void sync_probability_rows(const rapt::Graph& graph, const rapt::Probabilities* values = nullptr)
    {
        const auto links = static_cast<int>(graph.links.size());
        if (!values && visible_nodes_ == graph.nodes && visible_links_ == links) {
            return;
        }
        if (values) {
            const auto load = [](auto& entries, const auto& numbers) {
                entries.fill(1.0);
                for (std::size_t index = 0; index < numbers.size(); ++index) {
                    entries[index] = numbers[index];
                }
            };
            load(node_values_, values->nodes);
            load(link_values_, values->links);
        } else {
            for (int index = graph.nodes; index < visible_nodes_; ++index) {
                node_values_[index] = 1.0;
            }
            for (int index = links; index < visible_links_; ++index) {
                link_values_[index] = 1.0;
            }
        }
        const bool was_loading = std::exchange(loading_, true);
        SendMessageW(probability_table_, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(probability_table_);
        visible_nodes_ = graph.nodes;
        visible_links_ = links;
        for (int row = 0; row < visible_nodes_ + visible_links_; ++row) {
            const bool node = row < visible_nodes_;
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = row;
            auto probability = as_wide(rapt::decimal_string(probability_at(row)));
            item.pszText = probability.data();
            ListView_InsertItem(probability_table_, &item);
            auto id = std::to_wstring(node ? row + 1 : row - visible_nodes_ + 1);
            ListView_SetItemText(probability_table_, row, 1, const_cast<wchar_t*>(node ? L"Node" : L"Link"));
            ListView_SetItemText(probability_table_, row, 2, id.data());
        }
        ListView_SetItemState(probability_table_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SendMessageW(probability_table_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(probability_table_, nullptr, TRUE);
        loading_ = was_loading;
    }

    bool confirm_discard() const
    {
        return !dirty_ || MessageBoxW(window_, L"Discard unsaved graph and probability edits?",
                                     L"Rapt", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
    }

    void open_graph()
    {
        if (worker_.joinable() || !confirm_discard()) {
            return;
        }
        const auto path = choose_file<IFileOpenDialog>(window_, CLSID_FileOpenDialog,
                                                      {L"Graph files (*.i)", L"*.i"}, L"i");
        if (!path) {
            return;
        }
        if (const auto error = rapt::recover_input_save(*path); !error.empty()) {
            show_error(window_, error.c_str());
            return;
        }
        std::ifstream input(*path, std::ios::binary);
        if (!input) {
            show_error(window_, L"The graph file could not be opened.");
            return;
        }
        // With the graph open, another save cannot start replacing the pair.
        if (const auto error = rapt::recover_input_save(*path); !error.empty()) {
            show_error(window_, error.c_str());
            return;
        }
        auto imported = rapt::read_graph(input);
        if (!imported) {
            show_error(window_, as_wide(imported.error()).c_str());
            return;
        }
        const auto sidecar = rapt::probability_path(*path);
        std::error_code error;
        const bool has_sidecar = std::filesystem::exists(sidecar, error);
        std::ifstream probabilities;
        if (has_sidecar) {
            probabilities.open(sidecar, std::ios::binary);
        }
        if (error || (has_sidecar && !probabilities)) {
            show_error(window_, L"The companion probability file could not be opened.");
            return;
        }
        auto values = rapt::default_probabilities(*imported);
        if (has_sidecar) {
            auto loaded = rapt::read_probabilities(probabilities, *imported);
            if (loaded) {
                values = std::move(*loaded);
            } else {
                const auto message = L"The companion probability file is invalid.\r\n" + as_wide(loaded.error()) +
                                     L"\r\nOpen the graph with default probabilities?";
                if (MessageBoxW(window_, message.c_str(), L"Rapt",
                               MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) {
                    return;
                }
            }
        }
        std::ostringstream graph_text;
        rapt::write_graph(graph_text, *imported);
        loading_ = true;
        SetWindowTextW(graph_text_, as_wide(graph_text.str()).c_str());
        sync_probability_rows(*imported, &values);
        loading_ = false;
        dirty_ = false;
        probabilities_dirty_ = false;
        graph_draft_ = false;
        graph_ = std::move(*imported);
        report_current_ = false;
        SetWindowTextW(reliability_summary_, L"Calculated reliability: —");
        input_path_ = *path;
        result_.reset();
        SetWindowTextW(file_, path->c_str());
        std::wostringstream summary;
        summary << graph_->nodes << L" nodes, " << graph_->links.size() << L" directed links.\r\n\r\n"
                << L"Select Analyze to calculate reliability.";
        SetWindowTextW(report_, summary.str().c_str());
        SetWindowTextW(status_, L"Graph loaded");
        SendMessageW(progress_, PBM_SETPOS, 0, 0);
        update_buttons();
        SetFocus(analyze_);
    }

    std::expected<rapt::Graph, std::string> read_graph_editor()
    {
        try {
            std::istringstream input(editor_text(graph_text_));
            return rapt::read_graph(input);
        } catch (const std::invalid_argument&) {
            return std::unexpected("Use plain text with digits in the graph editor.");
        }
    }

    void apply_graph()
    {
        if (!graph_draft_ || worker_.joinable()) {
            return;
        }
        auto edited = read_graph_editor();
        if (!edited) {
            show_error(window_, as_wide(edited.error()).c_str());
            SetFocus(graph_text_);
            return;
        }
        // Commit a valid draft before changing probability rows or the cached polynomial.
        if (*edited != *graph_) {
            sync_probability_rows(*edited);
            graph_ = std::move(*edited);
            result_.reset();
        }
        graph_draft_ = false;
        inputs_changed();
        SetWindowTextW(status_, L"Graph applied");
        SetFocus(analyze_);
    }

    void open_probabilities()
    {
        if (worker_.joinable() || graph_draft_) {
            return;
        }
        const auto path = choose_file<IFileOpenDialog>(window_, CLSID_FileOpenDialog,
                                                      {L"Probability files (*.csv)", L"*.csv"}, L"csv");
        if (!path) {
            return;
        }
        std::ifstream input(*path, std::ios::binary);
        if (!input) {
            show_error(window_, L"The probability file could not be opened.");
            return;
        }
        const auto values = rapt::read_probabilities(input, *graph_);
        if (!values) {
            const auto message = L"The probability file is invalid.\r\n" + as_wide(values.error());
            show_error(window_, message.c_str());
            return;
        }
        if (probabilities_dirty_ &&
            MessageBoxW(window_, L"Replace the unsaved probabilities with the values from this CSV?",
                        L"Rapt", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
            return;
        }
        sync_probability_rows(*graph_, &*values);
        probabilities_dirty_ = true;
        inputs_changed();
        SetWindowTextW(status_, L"Probabilities imported");
        SetFocus(probability_table_);
    }

    rapt::Probabilities current_probabilities() const
    {
        return {{node_values_.begin(), node_values_.begin() + visible_nodes_},
                {link_values_.begin(), link_values_.begin() + visible_links_}};
    }

    void save_inputs()
    {
        if (worker_.joinable() || graph_draft_) {
            return;
        }
        const auto probabilities = current_probabilities();
        const auto path = choose_file<IFileSaveDialog>(window_, CLSID_FileSaveDialog,
                                                      {L"Graph files (*.i)", L"*.i"}, L"i");
        if (!path) {
            return;
        }
        if (_wcsicmp(path->extension().c_str(), L".i") != 0) {
            show_error(window_, L"Save the graph with the .i extension.");
            return;
        }
        if (const auto error = rapt::recover_input_save(*path); !error.empty()) {
            show_error(window_, error.c_str());
            return;
        }
        const auto sidecar = rapt::probability_path(*path);
        std::error_code error;
        const bool has_sidecar = std::filesystem::exists(sidecar, error);
        if (error) {
            show_error(window_, L"The companion probability path could not be checked.");
            return;
        }
        if (has_sidecar) {
            const auto message = L"Replace the existing companion file " + sidecar.filename().wstring() + L"?";
            if (MessageBoxW(window_, message.c_str(), L"Rapt",
                           MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
                return;
            }
        }
        const auto save_error = rapt::save_input_pair(*path, *graph_, probabilities);
        if (!save_error.empty()) {
            show_error(window_, save_error.c_str());
            return;
        }
        input_path_ = *path;
        SetWindowTextW(file_, path->c_str());
        SetWindowTextW(status_, L"Graph and probabilities saved");
        dirty_ = false;
        probabilities_dirty_ = false;
    }

    void start_analysis()
    {
        if (worker_.joinable() || graph_draft_) {
            return;
        }
        report_current_ = false;
        pending_result_.reset();
        pending_preview_.clear();
        worker_ = std::jthread([this, probabilities = current_probabilities()](std::stop_token stop) {
            try {
                // The symbolic result depends on topology. Compute it only when the cache is empty.
                if (!result_) {
                    auto computed = rapt::analyze(*graph_, stop, [this](int percent) {
                        PostMessageW(window_, analysis_progress, static_cast<WPARAM>(percent), 0);
                    });
                    if (computed) {
                        pending_result_ = std::move(*computed);
                    }
                }
                const auto& result = result_ ? result_ : pending_result_;
                if (result && !stop.stop_requested()) {
                    PostMessageW(window_, numeric_started, 0, 0);
                    const auto reliability = rapt::evaluate_reliability(*graph_, probabilities, stop);
                    if (reliability && !stop.stop_requested()) {
                        std::ostringstream preview;
                        if (rapt::write_report(preview, *graph_, *result, preview_terms, stop) &&
                            rapt::write_calculated_reliability(preview, *graph_, *result, *reliability,
                                                              preview_terms, stop)) {
                            pending_preview_ = as_wide(preview.str());
                            pending_reliability_ = *reliability;
                        }
                    }
                }
            } catch (const std::exception&) {
                pending_preview_.clear();
            }
            PostMessageW(window_, analysis_finished, 0, 0);
        });
        SetWindowTextW(report_, L"Calculating reliability…");
        SetWindowTextW(reliability_summary_, L"Calculated reliability: —");
        SetWindowTextW(status_, L"Analyzing graph…");
        SendMessageW(progress_, PBM_SETPOS, 0, 0);
        update_buttons();
        SetFocus(cancel_);
    }

    void cancel_analysis()
    {
        if (worker_.request_stop()) {
            SetWindowTextW(status_, L"Cancelling…");
            update_buttons();
        }
    }

    void finish_analysis()
    {
        if (!worker_.joinable()) {
            return;
        }
        const bool cancelled = worker_.get_stop_token().stop_requested();
        worker_.join();
        SendMessageW(progress_, PBM_SETMARQUEE, FALSE, 0);
        SetWindowLongPtrW(progress_, GWL_STYLE, GetWindowLongPtrW(progress_, GWL_STYLE) & ~PBS_MARQUEE);
        if (closing_) {
            DestroyWindow(window_);
            return;
        }
        // The completed symbolic result can be reused even if numeric evaluation was cancelled.
        if (pending_result_) {
            result_ = std::move(pending_result_);
            pending_result_.reset();
        }
        if (cancelled || pending_preview_.empty()) {
            SetWindowTextW(report_, cancelled ? L"Analysis cancelled." : L"Analysis failed.");
            SetWindowTextW(status_, cancelled ? L"Analysis cancelled" : L"Analysis failed");
            SendMessageW(progress_, PBM_SETPOS, 0, 0);
        } else {
            reliability_ = pending_reliability_;
            report_current_ = true;
            const auto summary = L"Calculated reliability: R = " + as_wide(rapt::decimal_string(reliability_));
            SetWindowTextW(reliability_summary_, summary.c_str());
            SetWindowTextW(report_, pending_preview_.c_str());
            SendMessageW(report_, EM_SETSEL, 0, 0);
            SetWindowTextW(status_, L"Analysis complete");
            SendMessageW(progress_, PBM_SETPOS, 100, 0);
        }
        update_buttons();
        SetFocus(report_current_ ? save_ : analyze_);
    }

    void export_report()
    {
        if (!report_current_ || worker_.joinable()) {
            return;
        }
        const auto path = choose_file<IFileSaveDialog>(window_, CLSID_FileSaveDialog,
                                                      {L"Text reports (*.txt)", L"*.txt"}, L"txt");
        if (!path) {
            return;
        }
        if (_wcsicmp(path->extension().c_str(), L".txt") != 0) {
            show_error(window_, L"Save the report with the .txt extension.");
            return;
        }
        std::error_code error;
        if (!input_path_.empty() && (std::filesystem::equivalent(input_path_, *path, error) ||
                                    std::filesystem::equivalent(rapt::probability_path(input_path_), *path, error))) {
            show_error(window_, L"Choose a different path to keep the graph and its probabilities.");
            return;
        }
        if (result_->term_count >= large_report_terms) {
            const auto message = L"Each formula in this report contains " + std::to_wstring(result_->term_count) +
                                 L" terms. Large reports can take several minutes and use gigabytes of disk space.\r\n"
                                 L"\r\nContinue with the export?";
            if (MessageBoxW(window_, message.c_str(), L"Large report",
                           MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) {
                return;
            }
        }
        worker_ = std::jthread([this, destination = *path](std::stop_token stop) {
            auto outcome = ExportOutcome::failed;
            try {
                TemporaryFile report(destination);
                auto save_error = stage_report(report, [&](auto& output) {
                    constexpr auto all_terms = std::numeric_limits<std::size_t>::max();
                    return rapt::write_report(output, *graph_, *result_, all_terms, stop) &&
                           rapt::write_calculated_reliability(output, *graph_, *result_, reliability_, all_terms, stop);
                });
                if (stop.stop_requested()) {
                    outcome = ExportOutcome::cancelled;
                } else {
                    if (save_error == ERROR_SUCCESS && !report.replace(destination)) {
                        save_error = GetLastError();
                    }
                    if (save_error == ERROR_SUCCESS) {
                        outcome = ExportOutcome::saved;
                    } else if (is_disk_full(save_error)) {
                        outcome = ExportOutcome::disk_full;
                    }
                }
            } catch (const std::exception&) {
                // Finish on the UI thread even if creating or writing the report throws.
            }
            PostMessageW(window_, export_finished, static_cast<WPARAM>(outcome), 0);
        });
        SetWindowTextW(status_, L"Saving report...");
        SetWindowLongPtrW(progress_, GWL_STYLE, GetWindowLongPtrW(progress_, GWL_STYLE) | PBS_MARQUEE);
        SendMessageW(progress_, PBM_SETMARQUEE, TRUE, 0);
        update_buttons();
        SetFocus(cancel_);
    }

    void finish_export(ExportOutcome outcome)
    {
        worker_.join();
        SendMessageW(progress_, PBM_SETMARQUEE, FALSE, 0);
        SetWindowLongPtrW(progress_, GWL_STYLE, GetWindowLongPtrW(progress_, GWL_STYLE) & ~PBS_MARQUEE);
        if (closing_) {
            DestroyWindow(window_);
            return;
        }
        SendMessageW(progress_, PBM_SETPOS, 100, 0);
        update_buttons();
        SetFocus(save_);
        if (outcome == ExportOutcome::disk_full) {
            SetWindowTextW(status_, L"Report save failed: disk space");
            show_error(window_, L"The destination does not have enough free disk space or available disk quota. "
                                L"Free up space or choose a different location.");
        } else if (outcome == ExportOutcome::failed) {
            SetWindowTextW(status_, L"Report save failed");
            show_error(window_, L"The report could not be saved.");
        } else {
            SetWindowTextW(status_, outcome == ExportOutcome::saved ? L"Report saved" : L"Report export cancelled");
        }
    }

    HWND window_{};
    HWND open_{};
    HWND open_probabilities_{};
    HWND analyze_{};
    HWND cancel_{};
    HWND save_{};
    HWND save_graph_{};
    HWND file_{};
    HWND graph_help_{};
    HWND apply_graph_{};
    HWND probability_help_{};
    HWND graph_text_{};
    HWND probability_table_{};
    HWND results_label_{};
    HWND reliability_summary_{};
    HWND report_{};
    RECT results_frame_{};
    HWND status_{};
    HWND progress_{};
    HFONT report_font_{};
    HFONT heading_font_{};
    UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
    bool closing_{};
    bool dirty_{};
    bool graph_draft_{};
    bool report_current_{};
    bool probabilities_dirty_{};
    bool loading_{true};
    int visible_nodes_{};
    int visible_links_{};
    std::array<double, rapt::max_nodes> node_values_{};
    std::array<double, rapt::max_links> link_values_{};
    Path input_path_;
    std::optional<rapt::Graph> graph_;
    std::optional<rapt::Polynomial> result_;
    std::optional<rapt::Polynomial> pending_result_;
    std::wstring pending_preview_;
    double reliability_{};
    double pending_reliability_{};
    std::jthread worker_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        show_error(nullptr, L"Windows could not initialize the file dialogs.");
        return 1;
    }
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    App app;
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = App::window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    window_class.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    window_class.lpszClassName = L"RaptWindow";
    if (RegisterClassW(&window_class) == 0) {
        show_error(nullptr, L"Windows could not register the Rapt window.");
        CoUninitialize();
        return 1;
    }
    const auto dpi = static_cast<int>(GetDpiForSystem());
    const auto window = CreateWindowExW(WS_EX_CONTROLPARENT, window_class.lpszClassName,
                                        L"Rapt — Network Reliability", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                        CW_USEDEFAULT, CW_USEDEFAULT,
                                        MulDiv(900, dpi, USER_DEFAULT_SCREEN_DPI),
                                        MulDiv(620, dpi, USER_DEFAULT_SCREEN_DPI),
                                        nullptr, nullptr, instance, &app);
    if (!window) {
        show_error(nullptr, L"Windows could not create the Rapt window.");
        CoUninitialize();
        return 1;
    }
    ShowWindow(window, show);
    SetFocus(GetDlgItem(window, open_id));
    MSG msg{};
    BOOL status;
    while ((status = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(window, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    CoUninitialize();
    return status < 0 ? 1 : static_cast<int>(msg.wParam);
}
