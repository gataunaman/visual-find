#include "ocr.hpp"
#include "overlay.hpp"
#include "desktop.hpp"
#include "accessible.hpp"
#include "session.hpp"
#include "document.hpp"
#include "document_reader.hpp"
#include "reveal.hpp"
#include "native_reader.hpp"
#include "control_reader.hpp"
#include "progress.hpp"
#include "selection.hpp"
#include "query.hpp"
#include "fuzzy.hpp"
#include "preview.hpp"
#include "semantic_search.hpp"
#include "change_detect.hpp"
#include "markers.hpp"
#include "visual_example.hpp"
#include "merge.hpp"
#include "targeting.hpp"
#include "pane_discovery.hpp"
#include "raster.hpp"
#include "scroll_control.hpp"
#include <commctrl.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace {
constexpr UINT CapturedMessage = WM_APP + 1, FinishedMessage = WM_APP + 2;
constexpr UINT TrayMessage = WM_APP + 3, ScrollMessage = WM_APP + 4, FocusMessage = WM_APP + 5;
constexpr UINT DocumentMessage = WM_APP + 6, RevealMessage = WM_APP + 7, RasterMessage = WM_APP + 8;
constexpr UINT GeometryMessage = WM_APP + 9;
constexpr UINT_PTR ScrollDebounceTimer = 10, ScrollMaxTimer = 11, VisualSampleTimer = 12;
constexpr int SearchId = 100, PreviousId = 101, NextId = 102, RefreshId = 103, CloseId = 104,
              StopId = 105;
constexpr int TraySearchId = 201, TrayExitId = 202;
struct Options {
    UINT modifiers = MOD_CONTROL | MOD_SHIFT, key = 'F';
    std::wstring hotkey = L"Ctrl+Shift+F", language, smokeOutput;
    bool quiet{}, pageText = true, semantic{}, liveChanges = true;
    int visualX = -1, visualY{}, visualW{}, visualH{};
    bool hasVisualExample() const { return visualX >= 0 && visualW >= 3 && visualH >= 3; }
    vf::QueryOptions query;
};
Options parseOptions() {
    Options result;
    int count{};
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) throw vf::winError("Cannot read arguments");
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> holder(args, LocalFree);
    for (int i = 1; i < count; ++i) {
        std::wstring argument(args[i]);
        if (argument == L"--quiet") result.quiet = true;
        else if (argument == L"--no-page-text") result.pageText = false;
        else if (argument == L"--advanced") result.query.advanced = true;
        else if (argument == L"--regex") { result.query.mode = vf::QueryMode::Regex; result.query.advanced = true; }
        else if (argument == L"--case-sensitive") result.query.caseSensitive = true;
        else if (argument == L"--whole-words") result.query.wholeWords = true;
        else if (argument == L"--ocr-variants") result.query.ocrVariants = true;
        else if (argument == L"--semantic") result.semantic = true;
        else if (argument == L"--no-live-changes") result.liveChanges = false;
        else if (argument == L"--visual-example" && i + 1 < count) {
            unsigned x{}, y{}, w{}, h{};
            if (swscanf_s(args[++i], L"%u,%u,%u,%u", &x, &y, &w, &h) != 4 || w < 3 || h < 3)
                throw std::runtime_error("Use --visual-example x,y,width,height (monitor-relative pixels)");
            result.visualX = int(x); result.visualY = int(y);
            result.visualW = int(w); result.visualH = int(h);
        }
        else if (argument == L"--language" && i + 1 < count) result.language = args[++i];
        else if (argument == L"--smoke-test" && i + 1 < count) result.smokeOutput = args[++i];
        else if (argument == L"--hotkey" && i + 1 < count) {
            result.hotkey = args[++i]; result.modifiers = 0; result.key = 0;
            size_t start = 0;
            while (start < result.hotkey.size()) {
                const size_t end = result.hotkey.find(L'+', start);
                auto token = vf::normalize(result.hotkey.substr(start, end - start));
                if (token == L"ctrl" || token == L"control") result.modifiers |= MOD_CONTROL;
                else if (token == L"shift") result.modifiers |= MOD_SHIFT;
                else if (token == L"alt") result.modifiers |= MOD_ALT;
                else if (token == L"win") result.modifiers |= MOD_WIN;
                else if (token.size() == 1 && ((token[0] >= L'a' && token[0] <= L'z') ||
                                              (token[0] >= L'0' && token[0] <= L'9'))) {
                    if (result.key) throw std::runtime_error("Hotkey must contain exactly one letter or digit");
                    result.key = token[0] >= L'a' ? token[0] - L'a' + 'A' : token[0];
                } else throw std::runtime_error("Use a hotkey such as Ctrl+Shift+F or Ctrl+Alt+G");
                if (end == std::wstring::npos) break;
                start = end + 1;
            }
            if (!result.key || !result.modifiers) throw std::runtime_error("Hotkey needs a modifier and a letter or digit");
        } else throw std::runtime_error("Options: --hotkey Ctrl+Alt+F, --language en-US, --quiet, --no-page-text, --advanced, --regex, --case-sensitive, --whole-words, --ocr-variants, --semantic, --no-live-changes, --visual-example x,y,w,h");
    }
    return result;
}
struct Job { vf::SessionRevision revision; HMONITOR monitor; vf::Clock::time_point started; bool desktop; HWND target; };
struct Captured { vf::SessionRevision revision; vf::Coordinates coordinates; double captureMs; };
struct DocumentReadCommand { vf::SessionRevision revision; HWND target; RECT monitor; };
struct RevealCommand { vf::SessionRevision revision; uint64_t request; vf::Hit hit; };
struct DocumentRead {
    vf::SessionRevision revision;
    bool supported{};
    bool partial{};
    std::vector<vf::Block> blocks;
    std::vector<std::vector<vf::Box>> regions;  // parallel to blocks when known
    std::vector<int> controlTypes;              // parallel to blocks for named controls; empty for text documents
};
struct RevealReply { vf::SessionRevision revision; uint64_t request{}; vf::RevealResult result; };
struct RasterCommand {
    enum class Kind { Next, Previous, FindAll, Return, Resume };
    vf::SessionRevision revision;
    uint64_t request{};
    Kind kind{Kind::Next};
    HWND target{};
    HMONITOR monitor{};
    vf::Box paneDesktop{};
    vf::Id paneId{1};
    bool parentCheck{};
    std::uint64_t epoch{};
    std::wstring query;
};
struct RasterUpdate {
    vf::SessionRevision revision;
    uint64_t request{};
    std::wstring status;
    std::vector<vf::Match> matches;
    std::size_t selected{};
    bool finished{};
    bool found{};
    bool complete{};
    bool failed{};
    std::vector<vf::OverlayMarker> markers;
};
struct PendingMove { uint64_t request{}; std::size_t index{}; bool wrapped{}; int direction{}; };
// One lane's result for a session. The OCR lane may send a partial result (`final` false) before its
// last; the text lane (accessibility and desktop labels) sends exactly one.
struct Finished {
    vf::SessionRevision revision{};
    bool text{}, final = true;
    std::vector<vf::Word> words;  // OCR lane
    vf::ExactText exact;          // text lane
    std::wstring error, language;
    double captureMs{}, ocrMs{};
};
std::wstring wide(const std::string& text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), size);
    return result;
}
std::vector<unsigned char> copyPixels(const vf::Bitmap& bitmap) {
    const std::size_t rowBytes = static_cast<std::size_t>(bitmap.width) * 4;
    std::vector<unsigned char> pixels(rowBytes * static_cast<std::size_t>(bitmap.height));
    for (int y = 0; y < bitmap.height; ++y)
        memcpy(pixels.data() + rowBytes * static_cast<std::size_t>(y),
               bitmap.pixels + static_cast<std::size_t>(y) * bitmap.width * 4, rowBytes);
    return pixels;
}
std::vector<unsigned char> cropPanePixels(const std::vector<unsigned char>& monitor, int monitorWidth,
                                          int x, int y, int width, int height) {
    std::vector<unsigned char> result(static_cast<std::size_t>(width) * height * 4);
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    for (int row = 0; row < height; ++row)
        memcpy(result.data() + rowBytes * static_cast<std::size_t>(row),
               monitor.data() + (static_cast<std::size_t>(y + row) * monitorWidth +
                                 static_cast<std::size_t>(x)) * 4, rowBytes);
    return result;
}
// Fraction of sampled pixels whose luma changed noticeably; robust to sparse text on a large
// monitor (an average over the whole screen dilutes narrow text changes).
double frameChangeFraction(const std::vector<unsigned char>& a, const std::vector<unsigned char>& b) {
    if (a.size() != b.size() || a.empty()) return 1.0;
    long long changed = 0;
    long long count = 0;
    for (std::size_t i = 0; i < a.size(); i += 16) {
        if (std::abs(int(a[i]) - int(b[i])) > 18) ++changed;
        ++count;
    }
    return count ? double(changed) / double(count) : 0.0;
}
std::vector<vf::StickyLine> groupFrameLines(const std::vector<vf::Word>& words) {
    std::vector<vf::StickyLine> lines;
    std::vector<vf::Word> sorted = words;
    std::sort(sorted.begin(), sorted.end(), [](const vf::Word& a, const vf::Word& b) {
        const double ay = a.bounds.y + a.bounds.height * 0.5;
        const double by = b.bounds.y + b.bounds.height * 0.5;
        if (std::abs(ay - by) > 1.0) return ay < by;
        return a.bounds.x < b.bounds.x;
    });
    for (const auto& word : sorted) {
        bool placed = false;
        for (auto& line : lines) {
            const double cy = line.frameBox.y + line.frameBox.height * 0.5;
            const double wy = word.bounds.y + word.bounds.height * 0.5;
            if (std::abs(cy - wy) <= std::max(2.0, word.bounds.height * 0.5)) {
                line.text += L" " + word.text;
                line.frameBox = vf::unite(line.frameBox, word.bounds);
                placed = true;
                break;
            }
        }
        if (!placed) lines.push_back(vf::StickyLine{0, word.text, word.bounds});
    }
    return lines;
}

class Application {
    HINSTANCE instance_{};
    Options options_;
    HWND window_{}, edit_{}, count_{}, status_{}, previous_{}, next_{}, refresh_{}, close_{}, stop_{};
    HWND originalWindow_{};
    HMONITOR monitor_{};
    bool scrollMaxArmed_{};
    static inline HHOOK mouseHook_{};
    static inline Application* hooked_{};
    static inline HWINEVENTHOOK focusHook_{};
    static inline Application* focusHooked_{};
    static inline HWINEVENTHOOK geometryHook_{};
    static inline Application* geometryHooked_{};
    HFONT font_{}, smallFont_{};
    HBRUSH whiteBrush_ = CreateSolidBrush(RGB(255,255,255));
    HBRUSH editBrush_ = CreateSolidBrush(RGB(245,247,250));
    std::unique_ptr<vf::Overlay> overlay_;
    std::unique_ptr<vf::SearchIndex> index_;
    std::vector<vf::Word> ocrWords_;
    vf::ExactText exact_;
    bool ocrArrived_{}, ocrFinal_{}, textFinal_{}, failed_{};
    std::vector<vf::Match> matches_;
    size_t selection_{};
    std::unique_ptr<vf::DocumentIndex> documentIndex_;
    std::vector<vf::Hit> documentHits_;
    vf::Navigator navigator_;
    vf::SelectionTracker selectionTracker_;
    vf::QueryEngine queryEngine_;
    vf::ChangeDetector changeDetector_;
    bool changeBaseline_{};
    std::wstring preview_;
    std::wstring queryError_;
    std::wstring semanticNotice_;
    std::wstring visualExampleStatus_;
    struct VisualCopy { std::wstring match, line, context; };
    std::vector<VisualCopy> visibleCopies_;
    std::vector<vf::Occurrence> mergedOccurrences_;
    std::vector<vf::Word> mergedVisualWords_;
    std::unordered_map<vf::Id, std::vector<vf::Box>> documentRegions_;
    std::unordered_map<vf::Id, std::pair<vf::ControlRole, bool>> documentRoles_;
    bool documentPartial_{};
    vf::PaneDiscoveryResult paneDiscovery_;
    std::size_t paneChoice_{};
    bool paneAvailable_{};
    vf::TargetRevisionTracker targetTracker_;
    bool targetObserved_{};
    POINT discoveryPoint_{};
    std::wstring notice_;  // failure/stop notice that background refreshes must not overwrite
    bool navigating_{};
    uint64_t navigationRequest_{};
    PendingMove pendingMove_{};
    std::optional<DocumentReadCommand> pendingDocument_;
    std::optional<RevealCommand> pendingReveal_;
    std::optional<RasterCommand> pendingRaster_;
    std::uint64_t rasterRequest_{}, nextRasterRequest_{}, rasterSessionEpoch_{};
    bool rasterActive_{};
    std::atomic<std::uint64_t> rasterGeneration_{0};
    std::thread rasterWorker_;
    std::condition_variable rasterCondition_;
    UINT dpi_ = 96;
    bool active_{}, loading_{}, capturing_{}, ready_{}, trayAdded_{}, hotkeyRegistered_{}, exiting_{};
    // Cross-thread mirror of the session counter; the UI thread owns the full session state.
    std::atomic<uint64_t> token_{0};
    vf::SessionState session_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::optional<Job> pending_, pendingText_;
    // The latest capture, shared with the text lane so it can find the lines actually drawn.
    struct Frame { vf::SessionRevision revision{}; std::shared_ptr<vf::Bitmap> bitmap; vf::Coordinates coordinates; };
    struct TextStatus { vf::SessionRevision revision{}; bool done{}; size_t words{}; };
    Frame frame_;
    vf::SessionRevision issued_{};  // latest revision handed to the workers
    TextStatus textStatus_;
    std::condition_variable textCondition_, frameCondition_, textDone_;
    bool stopping_{};
    std::thread worker_, textWorker_;
    vf::Clock::time_point launch_, sessionStart_;
    double startupMs_{}, uiMs_{}, searchMs_{}, overlayMs_{}, firstMs_{};
    double captureMs_{}, ocrMs_{}, indexMs_{}, totalMs_{};
    unsigned smokeSessions_{}, smokeSearches_{};
    bool smokePassed_ = true;
    std::vector<std::string> smokeFailures_;
    const UINT taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    const UINT activateMessage_ = RegisterWindowMessageW(L"VisualFind.Activate");

    int px(int value) const { return MulDiv(value, dpi_, 96); }
    static Application* self(HWND window) {
        return reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        Application* app = self(window);
        if (message == WM_NCCREATE) {
            app = static_cast<Application*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            app->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        if (!app) return DefWindowProcW(window, message, w, l);
        try { return app->message(message, w, l); }
        catch (const winrt::hresult_error& e) { app->showError(e.message().c_str()); }
        catch (const std::exception& e) { app->showError(wide(e.what())); }
        catch (...) { app->showError(L"Unexpected error. Press F5 to retry."); }
        return 0;
    }
    static LRESULT CALLBACK childProcedure(HWND window, UINT message, WPARAM w, LPARAM l,
                                           UINT_PTR, DWORD_PTR data) {
        auto app = reinterpret_cast<Application*>(data);
        try {
            if (message == WM_GETDLGCODE) {
                const auto value = DefSubclassProc(window, message, w, l);
                return value | DLGC_WANTALLKEYS;
            }
            if (message == WM_KEYDOWN) {
                if (w == VK_ESCAPE) { app->closeSession(); return 0; }
                if (w == VK_F5) { app->refreshPixels(); return 0; }
                if (w == VK_F6) { app->cyclePane(); return 0; }
                if (w == VK_F7) { app->startRaster(RasterCommand::Kind::FindAll); return 0; }
                if (w == VK_F8) { app->startRaster(RasterCommand::Kind::Return); return 0; }
                if (w == VK_F9) { app->startRaster(RasterCommand::Kind::Resume); return 0; }
                if (w == VK_TAB) {
                    const HWND next = GetNextDlgTabItem(app->window_, window, GetKeyState(VK_SHIFT) < 0);
                    if (next) SetFocus(next);
                    return 0;
                }
                if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) < 0) {
                    if (w == 'C') { app->copyOccurrence(0); return 0; }
                    if (w == 'L') { app->copyOccurrence(1); return 0; }
                    if (w == 'K') { app->copyOccurrence(2); return 0; }
                }
                if (w == VK_RETURN) {
                    if (window == app->edit_) {
                        if (GetKeyState(VK_CONTROL) < 0)
                            app->startRaster(GetKeyState(VK_SHIFT) < 0 ? RasterCommand::Kind::Previous
                                                                       : RasterCommand::Kind::Next);
                        else app->navigate(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
                    }
                    else SendMessageW(window, BM_CLICK, 0, 0);
                    return 0;
                }
            }
            if (message == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE || w == VK_TAB)) return 0;
            if (message == WM_NCDESTROY) RemoveWindowSubclass(window, childProcedure, 1);
            return DefSubclassProc(window, message, w, l);
        }
        catch (const winrt::hresult_error& e) { app->showError(e.message().c_str()); }
        catch (const std::exception& e) { app->showError(wide(e.what())); }
        catch (...) { app->showError(L"Unexpected error. Press F5 to retry."); }
        return 0;
    }
    HWND control(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        auto window = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                     0,0,1,1,window_, reinterpret_cast<HMENU>(INT_PTR(id)), instance_, nullptr);
        if (!window) throw vf::winError("Cannot create search control");
        if (id) SetWindowSubclass(window, childProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        return window;
    }
    void layout(UINT dpi) {
        dpi_ = dpi;
        auto oldFont = font_, oldSmall = smallFont_;
        font_ = CreateFontW(-px(17),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,
                            DEFAULT_PITCH,L"Segoe UI");
        smallFont_ = CreateFontW(-px(12),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH,L"Segoe UI");
        for (HWND child : {edit_,count_,previous_,next_,refresh_,close_,stop_})
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(smallFont_), TRUE);
        if (oldFont) DeleteObject(oldFont);
        if (oldSmall) DeleteObject(oldSmall);
        MoveWindow(edit_,px(18),px(17),px(300),px(30),TRUE);
        MoveWindow(count_,px(325),px(20),px(88),px(26),TRUE);
        MoveWindow(previous_,px(418),px(12),px(32),px(36),TRUE);
        MoveWindow(next_,px(452),px(12),px(32),px(36),TRUE);
        MoveWindow(refresh_,px(486),px(12),px(32),px(36),TRUE);
        MoveWindow(close_,px(520),px(12),px(32),px(36),TRUE);
        MoveWindow(status_,px(18),px(61),px(458),px(38),TRUE);
        MoveWindow(stop_,px(486),px(67),px(66),px(26),TRUE);
        RECT rect{}; GetClientRect(window_, &rect);
        SetWindowRgn(window_, CreateRoundRectRgn(0,0,rect.right+1,rect.bottom+1,px(14),px(14)), TRUE);
    }
    void setStatus(const std::wstring& text) { SetWindowTextW(status_, text.c_str()); }
    void showError(const std::wstring& error) {
        if (exiting_) return;
        loading_ = false; ready_ = false; failed_ = true;
        index_.reset(); matches_.clear(); visibleCopies_.clear();
        if (overlay_) overlay_->release();
        SetWindowTextW(count_, L"Error");
        setStatus(error + L"\nF5 retry   |   Esc close");
        if (active_) showSearch();
        if (!options_.smokeOutput.empty()) { smokePassed_ = false; finishSmoke(); }
    }
    void showSearch() {
        if (!active_) return;
        capturing_ = false;
        ShowWindow(window_, SW_SHOW);
        SetWindowPos(window_, HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
        SetForegroundWindow(window_);
        SetFocus(edit_);
    }
    void positionSearch(HMONITOR monitor) {
        auto info = vf::monitorInfo(monitor);
        // Obtain monitor DPI by temporarily positioning the hidden HWND there.
        if (MonitorFromWindow(window_,MONITOR_DEFAULTTONEAREST) != monitor)
            SetWindowPos(window_,nullptr,info.rcWork.left,info.rcWork.top,0,0,
                         SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        const UINT dpi = GetDpiForWindow(window_);
        dpi_ = dpi ? dpi : 96;
        const int width = px(568), height = px(110);
        const int x = std::max(info.rcWork.left, info.rcWork.right - width - px(24));
        const int y = info.rcWork.top + px(24);
        SetWindowPos(window_,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE);
        layout(dpi_);
    }
    // Wheel events only post a message; the UI thread debounces them into one rescan.
    static LRESULT CALLBACK mouseHook(int code, WPARAM w, LPARAM l) {
        if (code == HC_ACTION && (w == WM_MOUSEWHEEL || w == WM_MOUSEHWHEEL) && hooked_)
            PostMessageW(hooked_->window_, ScrollMessage, 0, 0);
        return CallNextHookEx(nullptr, code, w, l);
    }
    void startScrollWatch() {
        if (mouseHook_) return;
        hooked_ = this;
        mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, instance_, 0);
    }
    void stopScrollWatch() {
        if (mouseHook_) { UnhookWindowsHookEx(mouseHook_); mouseHook_ = nullptr; }
        hooked_ = nullptr;
        KillTimer(window_, ScrollDebounceTimer); KillTimer(window_, ScrollMaxTimer);
        scrollMaxArmed_ = false;
    }
    // Foreground changes wake the session so a click on the target keeps it alive and an unrelated
    // window pauses it. The callback only posts; the UI thread decides.
    static void CALLBACK foregroundEvent(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD) {
        if (event == EVENT_SYSTEM_FOREGROUND && focusHooked_ && !focusHooked_->exiting_)
            PostMessageW(focusHooked_->window_, FocusMessage, 0, 0);
    }
    void startFocusWatch() {
        if (focusHook_) return;
        focusHooked_ = this;
        focusHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                     foregroundEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    void stopFocusWatch() {
        if (focusHook_) { UnhookWinEvent(focusHook_); focusHook_ = nullptr; }
        focusHooked_ = nullptr;
    }
    // Geometry changes in the searched window schedule one coalesced refresh so highlights follow
    // a moved/resized/reflowed target instead of staying over the old pixels.
    static void CALLBACK geometryEvent(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG,
                                       DWORD, DWORD) {
        if (!geometryHooked_ || geometryHooked_->exiting_ || !hwnd || !geometryHooked_->originalWindow_)
            return;
        if (idObject != OBJID_WINDOW && idObject != OBJID_CLIENT) return;
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root && root == geometryHooked_->originalWindow_)
            PostMessageW(geometryHooked_->window_, GeometryMessage, 0, 0);
    }
    void startGeometryWatch() {
        if (geometryHook_) return;
        geometryHooked_ = this;
        geometryHook_ = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
            nullptr, geometryEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    void stopGeometryWatch() {
        if (geometryHook_) { UnhookWinEvent(geometryHook_); geometryHook_ = nullptr; }
        geometryHooked_ = nullptr;
    }
    void onGeometryChange() {
        if (!session_.active() || exiting_ || session_.phase() != vf::SessionPhase::Running) return;
        if (capturing_ || loading_) return;
        const HWND foreground = GetForegroundWindow();
        const HWND root = foreground ? GetAncestor(foreground, GA_ROOT) : nullptr;
        if (root != originalWindow_) return;
        cancelPendingReveal();
        overlay_->hide();
        SetTimer(window_, ScrollDebounceTimer, 160, nullptr);
        if (!scrollMaxArmed_) {
            scrollMaxArmed_ = true;
            SetTimer(window_, ScrollMaxTimer, 800, nullptr);
        }
    }
    vf::OverlayRects currentOverlayRects(const vf::Coordinates& coordinates) const {
        vf::OverlayRects overlays;
        auto addDesktop = [&](const vf::Box& desktop) {
            if (!(desktop.width > 0 && desktop.height > 0)) return;
            const auto box = vf::desktopToCapture(coordinates, desktop);
            overlays.rects.push_back(vf::PanelArea{
                int(std::floor(box.x)) - 1, int(std::floor(box.y)) - 1,
                int(std::ceil(box.width)) + 2, int(std::ceil(box.height)) + 2});
        };
        if (window_) {
            RECT rect{};
            if (GetWindowRect(window_, &rect))
                addDesktop(vf::Box{double(rect.left), double(rect.top),
                                   double(rect.right - rect.left),
                                   double(rect.bottom - rect.top)});
        }
        if (!documentHits_.empty()) {
            for (const auto& occurrence : mergedOccurrences_)
                if (!occurrence.regions.empty()) addDesktop(occurrence.bounds);
        } else {
            for (const auto& match : matches_) addDesktop(match.bounds);
        }
        return overlays;
    }
    // Establishes a clean visual baseline for the active pane after each accepted capture. The
    // search bar and current highlight boxes are masked so the app's own overlay is never treated
    // as document change (PLANS.md feature 21).
    void armChangeBaseline(const vf::SessionRevision& revision, const vf::Coordinates& coordinates) {
        changeBaseline_ = false;
        if (!options_.liveChanges) return;
        std::shared_ptr<vf::Bitmap> bitmap;
        {
            std::lock_guard lock(mutex_);
            if (frame_.revision == revision) bitmap = frame_.bitmap;
        }
        if (!bitmap || bitmap->width <= 0 || bitmap->height <= 0) return;
        vf::FrameBuffer frame{bitmap->pixels, bitmap->width, bitmap->height, bitmap->width * 4};
        vf::PanelArea pane{0, 0, bitmap->width, bitmap->height};
        if (const auto outline = currentPaneOutline()) {
            const auto box = vf::desktopToCapture(coordinates, *outline);
            const int x0 = std::clamp(int(std::floor(box.x)), 0, bitmap->width - 1);
            const int y0 = std::clamp(int(std::floor(box.y)), 0, bitmap->height - 1);
            const int x1 = std::clamp(int(std::ceil(box.x + box.width)), x0 + 1, bitmap->width);
            const int y1 = std::clamp(int(std::ceil(box.y + box.height)), y0 + 1, bitmap->height);
            pane = vf::PanelArea{x0, y0, x1 - x0, y1 - y0};
        }
        changeDetector_.setSearchActive(true);
        changeDetector_.setPane(1, pane);
        changeDetector_.setBaseline(frame, currentOverlayRects(coordinates));
        changeBaseline_ = true;
    }
    // Runs the optional visual-example template search from a monitor-relative crop on every
    // accepted capture, reusing the visual locator boxes as normal overlay matches.
    void runVisualExample(const vf::SessionRevision& revision, const vf::Coordinates& coordinates) {
        if (!options_.hasVisualExample()) return;
        std::shared_ptr<vf::Bitmap> bitmap;
        {
            std::lock_guard lock(mutex_);
            if (frame_.revision == revision) bitmap = frame_.bitmap;
        }
        if (!bitmap || bitmap->width <= 0 || bitmap->height <= 0) return;
        const vf::FrameBuffer frame{bitmap->pixels, bitmap->width, bitmap->height, bitmap->width * 4};
        const vf::Box desktopCrop{
            double(coordinates.left + options_.visualX), double(coordinates.top + options_.visualY),
            double(options_.visualW), double(options_.visualH)};
        const vf::Box captureCrop = vf::desktopToCapture(coordinates, desktopCrop);
        vf::CropRect crop{int(std::lround(captureCrop.x)), int(std::lround(captureCrop.y)),
                          std::max(3, int(std::lround(captureCrop.width))),
                          std::max(3, int(std::lround(captureCrop.height)))};
        crop.x = std::clamp(crop.x, 0, std::max(0, bitmap->width - 1));
        crop.y = std::clamp(crop.y, 0, std::max(0, bitmap->height - 1));
        crop.width = std::min(crop.width, bitmap->width - crop.x);
        crop.height = std::min(crop.height, bitmap->height - crop.y);
        if (crop.width < 3 || crop.height < 3) {
            visualExampleStatus_ = L"Visual example crop is outside the monitor.";
            matches_.clear(); visibleCopies_.clear(); render();
            return;
        }
        const std::vector<vf::VisualFrame> frames{
            vf::VisualFrame{1, frame, true, 100}};
        const auto result = vf::searchVisualExample(frame, crop, frames);
        if (!result.templateAccepted) {
            visualExampleStatus_ = L"Visual example crop rejected (too uniform or too small).";
            matches_.clear(); visibleCopies_.clear(); render();
            return;
        }
        matches_.clear();
        visibleCopies_.clear();
        matches_.clear();
        std::size_t candidates = 0;
        for (const auto& found : result.matches) {
            if (found.kind == vf::VisualMatchKind::Candidate) ++candidates;
            const vf::Box desktop = vf::captureToDesktop(coordinates, found.box);
            vf::Match match;
            match.bounds = desktop;
            match.regions.push_back(desktop);
            matches_.push_back(std::move(match));
            visibleCopies_.push_back({});
        }
        selection_ = 0;
        visualExampleStatus_ = L"Visual example: " + std::to_wstring(matches_.size()) +
                               L" match" + (matches_.size() == 1 ? L"" : L"es") +
                               (candidates ? L" (" + std::to_wstring(candidates) + L" candidates)" : L"") +
                               (result.archivedSkipped ? L" · archived frames skipped" : L"");
        render();
    }
    void onVisualSample() {
        if (!options_.liveChanges || !changeBaseline_ || !session_.active() || exiting_) return;
        if (session_.phase() != vf::SessionPhase::Running || capturing_ || loading_ || !ready_) return;
        try {
            const HMONITOR monitor = monitor_ ? monitor_ : vf::cursorMonitor();
            vf::Capture capture = vf::captureScreen(monitor, vf::Ocr::maxDimension());
            if (!capture.bitmap || capture.bitmap->width <= 0) return;
            vf::FrameBuffer frame{capture.bitmap->pixels, capture.bitmap->width,
                                  capture.bitmap->height, capture.bitmap->width * 4};
            const auto result = changeDetector_.checkNow(frame, currentOverlayRects(capture.coordinates),
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    vf::Clock::now().time_since_epoch()).count());
            if (result.refresh) {
                cancelPendingReveal();
                overlay_->hide();
                SetTimer(window_, ScrollDebounceTimer, 180, nullptr);
                if (!scrollMaxArmed_) {
                    scrollMaxArmed_ = true;
                    SetTimer(window_, ScrollMaxTimer, 800, nullptr);
                }
            }
        } catch (...) { /* a transient capture failure never breaks the search */ }
    }
    static vf::TargetId targetIdentity(HWND window) {
        DWORD process{};
        if (window) GetWindowThreadProcessId(window, &process);
        return {process, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(window))};
    }
    bool isTargetWindow(HWND window) const {
        const HWND root = window ? GetAncestor(window, GA_ROOT) : nullptr;
        if (!root || !originalWindow_) return false;
        if (root == originalWindow_) return true;
        return vf::isDesktopWindow(originalWindow_) && vf::isDesktopWindow(root);
    }
    void onScroll() {
        if (!session_.active() || exiting_ || session_.phase() != vf::SessionPhase::Running) return;
        POINT point{}; GetCursorPos(&point);
        const HWND at = WindowFromPoint(point);
        if ((at && GetAncestor(at, GA_ROOT) == window_) ||
            MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST) != monitor_) return;
        cancelPendingReveal();  // manual interference stops pending movement
        ++rasterSessionEpoch_;  // manual scroll invalidates the saved visual offset
        overlay_->hide();  // highlights are stale as soon as content moves
        SetTimer(window_, ScrollDebounceTimer, 200, nullptr);
        if (!scrollMaxArmed_) { scrollMaxArmed_ = true; SetTimer(window_, ScrollMaxTimer, 1000, nullptr); }
    }
    // One capture for the current session revision. Opening resets the query; refreshing keeps it
    // and the target.
    void clearDocument() {
        cancelRaster();
        documentIndex_.reset();
        documentHits_.clear();
        navigator_.clear();
        selectionTracker_.clear();
        navigating_ = false;
        pendingMove_ = {};
        documentRegions_.clear();
        documentRoles_.clear();
        documentPartial_ = false;
        mergedOccurrences_.clear();
        mergedVisualWords_.clear();
        notice_.clear();
        preview_.clear();
        ShowWindow(stop_, SW_HIDE);
        std::lock_guard lock(mutex_);
        pendingDocument_.reset();
        pendingReveal_.reset();
    }
    void cancelPendingReveal() {
        navigating_ = false;
        pendingMove_ = {};
        session_.cancelNavigation();
        cancelRaster();
        ShowWindow(stop_, SW_HIDE);
        std::lock_guard lock(mutex_);
        pendingReveal_.reset();
    }
    void cancelRaster() {
        rasterGeneration_.fetch_add(1);
        if (!rasterActive_ && rasterRequest_ == 0) {
            return;
        }
        rasterRequest_ = 0;
        rasterActive_ = false;
        { std::lock_guard lock(mutex_); pendingRaster_.reset(); }
        ShowWindow(stop_, SW_HIDE);
        SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
    }
    // Starts one live visual scan command on the raster worker. The pane is the F6-selected pane
    // or the target window rectangle when no accessible pane chain is available.
    void startRaster(RasterCommand::Kind kind) {
        if (!session_.active() || exiting_ || session_.phase() != vf::SessionPhase::Running) return;
        if (!originalWindow_ || !IsWindow(originalWindow_)) return;
        const auto text = query();
        if (text.empty()) return;
        cancelRaster();
        const HMONITOR monitor = monitor_ ? monitor_ : vf::cursorMonitor();
        vf::Box pane{};
        vf::Id paneId = 1;
        bool parentCheck = false;
        if (paneAvailable_ && paneChoice_ < paneDiscovery_.chain.size()) {
            const std::size_t index = paneDiscovery_.chain[paneChoice_];
            if (index < paneDiscovery_.panes.size()) {
                pane = paneDiscovery_.panes[index].desktop;
                paneId = paneDiscovery_.panes[index].element ?
                    paneDiscovery_.panes[index].element : vf::Id(index + 1);
                parentCheck = paneDiscovery_.panes.size() > 1;
            }
        }
        if (!(pane.width > 0 && pane.height > 0)) {
            RECT client{};
            POINT origin{0, 0};
            if (!GetClientRect(originalWindow_, &client) ||
                !ClientToScreen(originalWindow_, &origin)) return;
            pane = vf::Box{double(origin.x), double(origin.y),
                           double(client.right - client.left), double(client.bottom - client.top)};
        }
        const RECT area = vf::monitorInfo(monitor).rcMonitor;
        const vf::Box visible{double(area.left), double(area.top),
                              double(area.right - area.left), double(area.bottom - area.top)};
        pane = vf::intersectBox(pane, visible);
        if (!(pane.width > 16 && pane.height > 16)) return;
        notice_.clear();
        overlay_->hide();
        const uint64_t request = ++nextRasterRequest_;
        rasterRequest_ = request;
        rasterGeneration_.store(request);
        rasterActive_ = true;
        ShowWindow(stop_, SW_SHOW);
        SetWindowDisplayAffinity(window_, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */);
        DwmFlush();
        setStatus(L"Visual scan: reading the pane and moving one bounded step...\nStop cancels movement   |   Esc close");
        {
            std::lock_guard lock(mutex_);
            pendingRaster_ = RasterCommand{session_.revision(), request, kind, originalWindow_,
                                           monitor, pane, paneId, parentCheck, rasterSessionEpoch_, text};
        }
        rasterCondition_.notify_one();
    }
    void onRasterUpdate(RasterUpdate& update) {
        if (!session_.active() || !rasterActive_ || update.request != rasterRequest_ ||
            update.revision.session != session_.revision().session ||
            update.revision.layout != session_.revision().layout) return;
        const auto outline = currentPaneOutline();
        if (!update.matches.empty() || !update.markers.empty())
            overlayMs_ = overlay_->render(update.matches, update.selected, outline,
                                          update.markers);
        if (!update.matches.empty())
            SetWindowTextW(count_, (std::to_wstring(update.selected + 1) + L" / " +
                                    std::to_wstring(update.matches.size())).c_str());
        const std::wstring keys = L"Ctrl+Enter raster next   |   Ctrl+Shift+Enter previous   |   F7 all   |   F8 return   |   F9 resume   |   Stop   |   Esc close";
        if (!update.status.empty()) setStatus(update.status + L"\n" + keys);
        if (update.finished) {
            rasterActive_ = false;
            rasterRequest_ = 0;
            ShowWindow(stop_, SW_HIDE);
            SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
            if (update.failed) notice_ = update.status;
        }
    }
    void stopMovement() {
        if (!session_.active()) return;
        session_.cancelNavigation();
        cancelPendingReveal();
        cancelRaster();
        if (session_.phase() == vf::SessionPhase::Running) {
            notice_ = L"Movement stopped; the current selection stays.";
            setStatus(notice_ + L"\nEnter next   |   Shift+Enter previous   |   Esc close");
            render();
        }
    }
    // One query over both visible pixels and structured providers. Merged occurrences keep exact
    // provider spelling/geometry and carry provider locators followed by visual locators.
    void recomputeMerged() {
        const auto text = query();
        mergedOccurrences_.clear();
        if (!session_.active() || text.empty()) return;
        std::vector<vf::VisualSource> visuals;
        if (!mergedVisualWords_.empty()) {
            vf::VisualSource source;
            source.pane = 1; source.segment = 1; source.anchor = 1;
            source.words = mergedVisualWords_;
            visuals.push_back(std::move(source));
        }
        std::vector<vf::StructuredOccurrence> structured;
        if (documentIndex_) {
            for (const auto& hit : documentHits_) {
                const auto* block = documentIndex_->block(hit.block);
                if (!block) continue;
                std::vector<vf::Box> regions;
                if (const auto found = documentRegions_.find(hit.block); found != documentRegions_.end())
                    regions = found->second;
                structured.push_back(vf::structuredOccurrence(*block, hit, std::move(regions)));
            }
        }
        mergedOccurrences_ = vf::mergeOccurrences(text, visuals, structured);
    }
    // Records the active navigator occurrence as a stable selection key (block identity, source
    // span and context) so later document re-reads and row insertions/removals reconcile it.
    bool setClipboard(const std::wstring& text) {
        if (!OpenClipboard(window_)) return false;
        EmptyClipboard();
        const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        bool ok = false;
        if (memory) {
            if (void* target = GlobalLock(memory)) {
                memcpy(target, text.c_str(), bytes);
                GlobalUnlock(memory);
                ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
            }
            if (!ok) GlobalFree(memory);
        }
        CloseClipboard();
        return ok;
    }
    // Copies the selected occurrence from original source spans: mode 0 = match, 1 = whole line,
    // 2 = surrounding context. Wrapped/multi-block hits are emitted in logical reading order.
    void copyOccurrence(int mode) {
        const auto text = query();
        std::wstring output;
        if (documentIndex_) {
            const auto hit = navigator_.selected();
            const auto* startBlock = hit ? documentIndex_->block(hit->block) : nullptr;
            if (hit && startBlock) {
                if (mode == 1) {
                    output = startBlock->original;
                } else if (mode == 0) {
                    const auto pieces = documentIndex_->pieces(*hit, text);
                    if (pieces.empty()) {
                        output = vf::sourceText(*startBlock, hit->begin,
                                                std::min<std::uint32_t>(hit->end, startBlock->normalized.size()));
                    } else {
                        for (const auto& piece : pieces) {
                            const auto* block = documentIndex_->block(piece.hit.block);
                            if (!block) continue;
                            const auto part = vf::sourceText(*block, piece.begin, piece.end);
                            if (part.empty()) continue;
                            if (!output.empty() && output.back() != L'-') output += L' ';
                            output += part;
                        }
                    }
                } else {
                    const auto span = vf::selectionSourceSpan(*startBlock, *hit);
                    const std::size_t pad = 24;
                    const std::size_t begin = span.first > pad ? span.first - pad : 0;
                    const std::size_t end = std::min(startBlock->original.size(), std::size_t(span.second) + pad);
                    output = startBlock->original.substr(begin, end - begin);
                }
            }
        } else if (index_ && !matches_.empty() && selection_ < matches_.size()) {
            if (selection_ < visibleCopies_.size()) {
                const auto& copy = visibleCopies_[selection_];
                output = mode == 0 ? copy.match : mode == 1 ? copy.line : copy.context;
            }
        }
        if (output.empty() && index_ && !matches_.empty() && selection_ < matches_.size()) {
            const auto spans = index_->findSpans(text);
            if (selection_ < spans.size()) {
                const auto& span = spans[selection_];
                const auto& normalized = index_->text();
                if (mode == 1) {
                    const std::size_t begin = normalized.rfind(L' ', span.begin);
                    const std::size_t end = normalized.find(L' ', span.end);
                    output = normalized.substr(begin == std::wstring::npos ? 0 : begin + 1,
                                               (end == std::wstring::npos ? normalized.size() : end) -
                                               (begin == std::wstring::npos ? 0 : begin + 1));
                } else if (mode == 2) {
                    const std::size_t pad = 24;
                    const std::size_t begin = span.begin > pad ? span.begin - pad : 0;
                    const std::size_t end = std::min(normalized.size(), span.end + pad);
                    output = normalized.substr(begin, end - begin);
                } else {
                    output = normalized.substr(span.begin, span.end - span.begin);
                }
            }
        }
        if (output.empty()) {
            setStatus(L"Nothing selected to copy.\nCtrl+Shift+C match | Ctrl+Shift+L line | Ctrl+Shift+K context");
            return;
        }
        const bool ok = setClipboard(output);
        preview_ = output.size() > 80 ? output.substr(0, 77) + L"..." : output;
        notice_ = ok ? (mode == 0 ? L"Copied match" : mode == 1 ? L"Copied line" : L"Copied context")
                     : L"Could not open the clipboard";
        updateSearch();
    }
    void trackNavigatorSelection() {
        if (!documentIndex_ || !navigator_.hasSelection()) { selectionTracker_.clear(); return; }
        const auto hit = navigator_.selected();
        const auto* block = hit ? documentIndex_->block(hit->block) : nullptr;
        if (hit && block && hit->end <= block->normalized.size()) {
            selectionTracker_.select(*block, *hit, navigator_.selectedIndex() + 1);
        }
    }
    static vf::ControlRole roleForControlType(int type) {
        switch (type) {
        case UIA_ButtonControlTypeId: return vf::ControlRole::Button;
        case UIA_CheckBoxControlTypeId: return vf::ControlRole::CheckBox;
        case UIA_RadioButtonControlTypeId: return vf::ControlRole::RadioButton;
        case UIA_EditControlTypeId: return vf::ControlRole::Edit;
        case UIA_HyperlinkControlTypeId: return vf::ControlRole::Link;
        case UIA_ImageControlTypeId: return vf::ControlRole::Bitmap;
        case UIA_TextControlTypeId: return vf::ControlRole::Text;
        case UIA_HeaderControlTypeId:
        case UIA_HeaderItemControlTypeId: return vf::ControlRole::Heading;
        default: return vf::ControlRole::Unknown;
        }
    }
    bool fuzzyQuery() const {
        const auto& q = options_.query;
        return q.ocrVariants && q.mode == vf::QueryMode::Literal && !q.advanced &&
               !q.caseSensitive && !q.wholeWords;
    }
    bool querySpecial() const {
        const auto& q = options_.query;
        return q.advanced || q.mode == vf::QueryMode::Regex || q.caseSensitive ||
               q.wholeWords || (q.ocrVariants && !fuzzyQuery());
    }
    // Searches the document through the typed query engine when an explicit mode is enabled
    // (advanced phrases/roles/exclusions, regex, case sensitivity, whole words, OCR variants).
    // Ordinary text keeps the existing literal reading-flow search.
    std::vector<vf::Hit> findDocumentHits(const std::wstring& text) {
        if (!documentIndex_ || text.empty()) return {};
        if (options_.semantic) {
            queryError_.clear();
            std::vector<vf::MarkedBlock> marked;
            marked.reserve(documentIndex_->blocks().size());
            for (const auto& block : documentIndex_->blocks())
                marked.push_back(vf::MarkedBlock{block, vf::BoundaryKind::Paragraph});
            const auto passages = vf::buildPassages(marked);
            const auto result = vf::semanticPassageSearch(passages, text);
            semanticNotice_ = result.notice;
            if (!result.hits.empty()) preview_ = result.hits.front().excerpt;
            std::vector<vf::Hit> hits;
            for (const auto& hit : result.hits) {
                if (hit.blockHighlights.empty()) continue;
                for (const auto& bh : hit.blockHighlights) {
                    const vf::Hit candidate{bh.block, bh.revision, bh.begin, bh.end};
                    if (std::find(hits.begin(), hits.end(), candidate) == hits.end())
                        hits.push_back(candidate);
                }
            }
            return hits;
        }
        if (!querySpecial() && !fuzzyQuery()) { queryError_.clear(); return documentIndex_->find(text); }
        if (fuzzyQuery()) {
            queryError_.clear();
            const auto matches = vf::searchFuzzy(documentIndex_->blocks(), text, vf::FuzzyOptions{});
            std::vector<vf::Hit> hits;
            hits.reserve(matches.size());
            for (const auto& match : matches)
                hits.push_back(vf::Hit{match.block, match.revision, match.begin, match.end});
            return hits;
        }
        queryEngine_.setQuery(text, options_.query);
        const auto& parsed = queryEngine_.parsed();
        if (!parsed.valid()) { queryError_ = parsed.error; return {}; }
        queryError_.clear();
        if (parsed.terms.empty() && parsed.regex.source.empty()) return {};
        std::vector<vf::QueryNode> nodes;
        std::unordered_map<vf::Id, vf::Id> revisions;
        for (const auto& block : documentIndex_->blocks()) {
            vf::QueryNode node;
            node.block = block;
            const auto known = documentRoles_.find(block.id);
            if (known != documentRoles_.end()) {
                node.role = known->second.first;
                node.roleConfirmed = known->second.second;
            } else {
                node.role = vf::ControlRole::Text;
                node.roleConfirmed = false;
            }
            node.control = block.id;
            revisions[block.id] = block.revision;
            nodes.push_back(std::move(node));
        }
        const auto result = queryEngine_.search(nodes);
        if (result.regexBudgetExceeded) queryError_ = L"regular expression budget exceeded; stopped";
        else if (!result.limitations.empty()) queryError_ = result.limitations.front();
        std::vector<vf::Hit> hits;
        for (const auto& q : result.hits) {
            const auto found = revisions.find(q.block);
            if (found == revisions.end()) continue;
            hits.push_back(vf::Hit{q.block, found->second, q.begin, q.end});
        }
        return hits;
    }
    // Applies the same typed query options to visible OCR words, grouped into lines so exclusions
    // stay local to one line and phrase/role/regex hits keep their word rectangles. Also records
    // original-spelling copy text per displayed match (used by Copy Match/Line/Context).
    std::vector<vf::Match> findVisibleMatches(const std::wstring& text) {
        visibleCopies_.clear();
        if (!index_ || text.empty()) return {};
        const bool useSemantic = options_.semantic;
        const bool useEngine = !useSemantic && querySpecial();
        const bool useFuzzy = !useSemantic && !useEngine && fuzzyQuery();
        const bool useExact = !useSemantic && !useEngine && !useFuzzy;
        if (useEngine) {
            queryEngine_.setQuery(text, options_.query);
            const auto& parsedCheck = queryEngine_.parsed();
            if (!parsedCheck.valid()) { queryError_ = parsedCheck.error; return {}; }
            queryError_.clear();
            if (parsedCheck.terms.empty() && parsedCheck.regex.source.empty()) return {};
        }
        struct WordSlot { std::size_t begin{}, end{}; vf::Box box; unsigned line{}; };
        struct Line { std::wstring text; std::size_t normalizedLength{}; unsigned id{}; std::vector<WordSlot> slots; };
        std::vector<Line> lines;
        std::unordered_map<unsigned, std::size_t> lineIndex;
        std::wstring combinedOriginal;
        std::vector<std::size_t> wordGlobalBegin, wordGlobalEnd;
        std::vector<unsigned> wordLineIds;
        std::size_t globalPos{};
        for (const auto& word : mergedVisualWords_) {
            const std::wstring normalized = vf::normalize(word.text);
            if (normalized.empty()) continue;
            auto found = lineIndex.find(word.line);
            if (found == lineIndex.end()) {
                found = lineIndex.emplace(word.line, lines.size()).first;
                lines.push_back(Line{});
                lines.back().id = word.line;
            }
            Line& line = lines[found->second];
            if (!line.text.empty()) { line.text += L' '; line.normalizedLength += 1; }
            const std::size_t begin = line.normalizedLength;
            line.text += word.text;  // keep original spelling/case
            line.normalizedLength += normalized.size();
            line.slots.push_back({begin, line.normalizedLength, word.bounds, word.line});
            if (!combinedOriginal.empty()) combinedOriginal += L' ';
            wordGlobalBegin.push_back(globalPos);
            globalPos += normalized.size();
            wordGlobalEnd.push_back(globalPos);
            wordLineIds.push_back(word.line);
            ++globalPos;  // separator between normalized words
            combinedOriginal += word.text;
        }
        std::vector<vf::Block> lineBlocks;
        lineBlocks.reserve(lines.size());
        for (std::size_t i = 0; i < lines.size(); ++i)
            lineBlocks.push_back(vf::makeBlock(i + 1, 1, 1, lines[i].text));
        auto copyForLine = [&](std::size_t idx, std::uint32_t begin, std::uint32_t end,
                               const std::wstring& fallback) {
            VisualCopy copy;
            if (idx >= lines.size()) { copy.match = copy.line = copy.context = fallback; return copy; }
            copy.line = lines[idx].text;
            const auto span = vf::sourceSpanFor(lineBlocks[idx], begin, end);
            if (span && span->end <= lines[idx].text.size()) {
                copy.match = lines[idx].text.substr(span->begin, span->end - span->begin);
                const std::size_t pad = 24;
                const std::size_t from = span->begin > pad ? span->begin - pad : 0;
                const std::size_t to = std::min(lines[idx].text.size(), std::size_t(span->end) + pad);
                copy.context = lines[idx].text.substr(from, to - from);
            } else {
                copy.match = copy.context = fallback;
            }
            if (copy.match.empty()) copy.match = fallback;
            return copy;
        };
        auto mapHit = [&](std::size_t idx, std::uint32_t begin, std::uint32_t end,
                          const std::wstring& fallback, std::vector<vf::Match>& matches) {
            if (idx >= lines.size()) return;
            const auto& line = lines[idx];
            vf::Match match;
            bool has = false;
            for (const auto& slot : line.slots) {
                if (slot.end <= begin || slot.begin >= end) continue;
                if (!has) { match.bounds = slot.box; match.regions.push_back(slot.box); has = true; }
                else {
                    match.bounds = vf::unite(match.bounds, slot.box);
                    match.regions.back() = vf::unite(match.regions.back(), slot.box);
                }
            }
            if (!has) return;
            matches.push_back(std::move(match));
            visibleCopies_.push_back(copyForLine(idx, begin, end, fallback));
        };
        std::vector<vf::Match> matches;
        if (useExact) {
            const auto spans = index_->findSpans(text);
            const vf::Block combined = vf::makeBlock(1, 1, 1, combinedOriginal);
            for (const auto& span : spans) {
                const auto geometry = index_->geometry(span);
                if (geometry.regions.empty()) continue;
                VisualCopy copy;
                const auto sourceSpan = vf::sourceSpanFor(
                    combined, static_cast<std::uint32_t>(span.begin),
                    static_cast<std::uint32_t>(span.end));
                if (sourceSpan && sourceSpan->end <= combinedOriginal.size()) {
                    copy.match = combinedOriginal.substr(sourceSpan->begin,
                                                         sourceSpan->end - sourceSpan->begin);
                    const std::size_t pad = 24;
                    const std::size_t from = sourceSpan->begin > pad ? sourceSpan->begin - pad : 0;
                    const std::size_t to = std::min(combinedOriginal.size(),
                                                    std::size_t(sourceSpan->end) + pad);
                    copy.context = combinedOriginal.substr(from, to - from);
                }
                unsigned lineId{};
                for (std::size_t w = 0; w < wordGlobalBegin.size(); ++w) {
                    if (wordGlobalEnd[w] > span.begin && wordGlobalBegin[w] < span.end) {
                        lineId = wordLineIds[w];
                        break;
                    }
                }
                auto lineFound = lineIndex.find(lineId);
                if (lineFound != lineIndex.end()) copy.line = lines[lineFound->second].text;
                if (copy.match.empty()) copy.match = text;
                if (copy.context.empty()) copy.context = copy.match;
                if (copy.line.empty()) copy.line = copy.match;
                matches.push_back(geometry);
                visibleCopies_.push_back(std::move(copy));
            }
            return matches;
        }
        if (useSemantic) {
            std::vector<vf::MarkedBlock> marked;
            marked.reserve(lines.size());
            for (std::size_t i = 0; i < lines.size(); ++i)
                marked.push_back(vf::MarkedBlock{
                    vf::makeBlock(i + 1, 1, 1, lines[i].text), vf::BoundaryKind::Paragraph});
            const auto passages = vf::buildPassages(marked);
            const auto result = vf::semanticPassageSearch(passages, text);
            semanticNotice_ = result.notice;
            if (!result.hits.empty()) preview_ = result.hits.front().excerpt;
            for (const auto& hit : result.hits) {
                for (const auto& bh : hit.blockHighlights)
                    mapHit(bh.block ? bh.block - 1 : static_cast<std::size_t>(-1),
                           bh.begin, bh.end, hit.excerpt, matches);
            }
            return matches;
        }
        if (useFuzzy) {
            std::vector<vf::Block> blocks = lineBlocks;
            for (auto& block : blocks)
                block.locations.push_back(vf::VisualRef{1, 1, 0, 0, 1, 1});
            const auto fuzzy = vf::searchFuzzy(blocks, text, vf::FuzzyOptions{});
            for (const auto& match : fuzzy)
                mapHit(match.block ? match.block - 1 : static_cast<std::size_t>(-1),
                       match.begin, match.end, match.sourceText, matches);
            return matches;
        }
        std::vector<vf::QueryNode> nodes;
        nodes.reserve(lines.size());
        for (std::size_t i = 0; i < lines.size(); ++i) {
            vf::QueryNode node;
            node.block = lineBlocks[i];
            node.role = vf::ControlRole::Text;
            node.roleConfirmed = false;
            node.control = i + 1;
            nodes.push_back(std::move(node));
        }
        const auto result = queryEngine_.search(nodes);
        if (result.regexBudgetExceeded) queryError_ = L"regular expression budget exceeded; stopped";
        for (const auto& q : result.hits)
            mapHit(q.node ? q.node - 1 : static_cast<std::size_t>(-1), q.begin, q.end,
                   q.matched, matches);
        return matches;
    }
    void recomputeDocumentHits(std::optional<vf::Hit> preserve) {
        const auto text = query();
        documentHits_ = findDocumentHits(text);
        if (documentHits_.empty()) {
            navigator_.setHits({});
            if (!selectionTracker_.hasSelection()) selectionTracker_.clear();
            recomputeMerged();
            return;
        }
        std::optional<std::size_t> initial;
        if (preserve) {
            for (std::size_t i = 0; i < documentHits_.size(); ++i)
                if (documentHits_[i] == *preserve) { initial = i; break; }
        }
        navigator_.setHits(documentHits_, initial, !documentPartial_);
        if (documentPartial_) {
            for (std::size_t boundary = 0; boundary + 1 < documentHits_.size(); ++boundary)
                navigator_.markGap(boundary);
        }
        trackNavigatorSelection();
        recomputeMerged();
    }
    void applyDocumentResult(DocumentRead& message) {
        if (!message.supported) {
            documentIndex_.reset();
            documentHits_.clear();
            navigator_.clear();
            selectionTracker_.clear();
            documentRegions_.clear();
            documentRoles_.clear();
            documentPartial_ = false;
            mergedOccurrences_.clear();
            if (ready_) updateSearch(); else render();
            return;
        }
        const auto previous = navigator_.selected();
        documentIndex_ = std::make_unique<vf::DocumentIndex>(std::move(message.blocks));
        documentRegions_.clear();
        documentRoles_.clear();
        const auto& blocks = documentIndex_->blocks();
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            if (i < message.regions.size() && !message.regions[i].empty())
                documentRegions_[blocks[i].id] = message.regions[i];
            if (i < message.controlTypes.size()) {
                const auto role = roleForControlType(message.controlTypes[i]);
                documentRoles_[blocks[i].id] = {role, role != vf::ControlRole::Unknown};
            } else {
                documentRoles_[blocks[i].id] = {vf::ControlRole::Text, true};
            }
        }
        documentPartial_ = message.partial;
        if (selectionTracker_.hasSelection() && !query().empty()) {
            // Re-read / row insertion / removal: reconcile the selected occurrence by identity,
            // mapped source span, then unique context; never substitute identical text after
            // removal, and clear the drawn highlight while keeping the former logical position.
            auto hits = findDocumentHits(query());
            const auto reconciliation = selectionTracker_.reconcile(blocks, hits);
            documentHits_ = hits;
            if (hits.empty()) {
                navigator_.setHits({});
            } else if (reconciliation.status == vf::SelectionStatus::Preserved ||
                       reconciliation.status == vf::SelectionStatus::Remapped) {
                navigator_.setHits(hits, std::min(reconciliation.ordinal - 1, hits.size() - 1),
                                   !documentPartial_);
            } else {
                const std::size_t former = selectionTracker_.formerOrdinal();
                navigator_.setHits(hits, std::min(former ? former - 1 : 0, hits.size() - 1),
                                   !documentPartial_);
            }
            if (documentPartial_) {
                for (std::size_t boundary = 0; boundary + 1 < documentHits_.size(); ++boundary)
                    navigator_.markGap(boundary);
            }
            if (reconciliation.status == vf::SelectionStatus::Removed)
                notice_ = L"Selected occurrence was removed; highlight cleared.";
            else if (reconciliation.status == vf::SelectionStatus::Ambiguous)
                notice_ = reconciliation.message;
            recomputeMerged();
        } else {
            recomputeDocumentHits(previous);
        }
        if (ready_) updateSearch(); else { recomputeMerged(); render(); }
    }
    void navigateDocument(int direction) {
        if (!documentIndex_ || documentHits_.empty()) return;
        notice_.clear();
        if (navigating_ && session_.navigationCurrent(navigationRequest_)) {
            if (pendingMove_.direction == direction) return;  // coalesce repeated keypresses
            cancelPendingReveal();  // direction reversal cancels forward exploration immediately
        } else if (navigating_) {
            cancelPendingReveal();
        }
        const std::size_t currentIndex = navigator_.selectedIndex();
        const auto proposal = navigator_.propose(direction);
        if (proposal.boundary || !proposal.hit) {
            ShowWindow(stop_, SW_HIDE);
            notice_ = L"No further occurrence in the document index.";
            setStatus(notice_ + L"\nEnter next   |   Shift+Enter previous   |   Esc close");
            return;
        }
        const bool jumpToKnown = proposal.jumpToKnown;
        if (proposal.unexploredGap) {
            const auto gaps = navigator_.gaps();
            for (std::size_t boundary : gaps) {
                if (direction > 0 && boundary >= currentIndex && boundary < proposal.index)
                    navigator_.inspectGap(boundary);
                else if (direction < 0 && boundary >= proposal.index && boundary < currentIndex)
                    navigator_.inspectGap(boundary);
            }
        }
        const auto request = session_.requestNavigation();
        if (!request) return;
        navigationRequest_ = request;
        pendingMove_ = PendingMove{request, proposal.index, proposal.wrapped, direction};
        navigating_ = true;
        ShowWindow(stop_, SW_SHOW);
        setStatus((jumpToKnown ? std::wstring(L"Jump to known result - revealing the occurrence...")
                               : std::wstring(L"Revealing the occurrence...")) +
                  L"\nStop cancels movement   |   Esc close");
        {
            std::lock_guard lock(mutex_);
            pendingReveal_ = RevealCommand{session_.revision(), request, *proposal.hit};
        }
        textCondition_.notify_one();
    }
    vf::TargetIdentity baseTargetIdentity() const {
        vf::TargetIdentity identity;
        if (originalWindow_) {
            DWORD process{};
            GetWindowThreadProcessId(originalWindow_, &process);
            identity.process = process;
            identity.window = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(originalWindow_));
            identity.panes.levels.push_back(identity.window ? identity.window : 1);
            identity.element = identity.window;
        }
        return identity;
    }
    vf::TargetIdentity currentPaneIdentity() const {
        if (paneAvailable_ && !paneDiscovery_.panes.empty() &&
            paneChoice_ < paneDiscovery_.chain.size()) {
            vf::TargetIdentity identity = paneDiscovery_.identity;
            identity.panes = paneDiscovery_.panes[paneDiscovery_.chain[paneChoice_]].path;
            identity.element = paneDiscovery_.panes[paneDiscovery_.chain[paneChoice_]].element;
            return identity;
        }
        return baseTargetIdentity();
    }
    std::optional<vf::Box> currentPaneOutline() const {
        if (!paneAvailable_ || paneChoice_ >= paneDiscovery_.chain.size()) return std::nullopt;
        const auto index = paneDiscovery_.chain[paneChoice_];
        if (index >= paneDiscovery_.panes.size()) return std::nullopt;
        return paneDiscovery_.panes[index].desktop;
    }
    // Resolves the element beneath the pointer before the search bar takes focus, recording pane
    // bounds, roles, text and scroll support. The target identity includes the pane path so a
    // tab/pane replacement opens a fresh target revision.
    void openPaneDiscovery() {
        paneAvailable_ = false;
        paneDiscovery_ = {};
        paneChoice_ = 0;
        targetTracker_ = {};
        targetObserved_ = false;
        if (!originalWindow_ || !IsWindow(originalWindow_)) return;
        POINT cursor{};
        if (!GetCursorPos(&cursor)) return;
        discoveryPoint_ = cursor;
        const HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        const RECT area = vf::monitorInfo(monitor).rcMonitor;
        const vf::Box visible{double(area.left), double(area.top),
                              double(area.right - area.left), double(area.bottom - area.top)};
        const auto target = targetIdentity(originalWindow_);
        paneDiscovery_ = vf::discoverPanesAt(originalWindow_, cursor, visible, target);
        if (paneDiscovery_.supported && !paneDiscovery_.chain.empty()) {
            paneAvailable_ = true;
            paneChoice_ = 0;
            targetTracker_.observe(paneDiscovery_.identity);
        } else {
            targetTracker_.observe(baseTargetIdentity());
        }
        targetObserved_ = true;
    }
    void recheckTargetPanes() {
        if (!session_.active() || exiting_ || !originalWindow_) return;
        if (discoveryPoint_.x == 0 && discoveryPoint_.y == 0) {
            if (!GetCursorPos(&discoveryPoint_)) return;
        }
        const POINT cursor = discoveryPoint_;
        const HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        const RECT area = vf::monitorInfo(monitor).rcMonitor;
        const vf::Box visible{double(area.left), double(area.top),
                              double(area.right - area.left), double(area.bottom - area.top)};
        auto observed = vf::discoverPanesAt(originalWindow_, cursor, visible,
                                            targetIdentity(originalWindow_));
        if (!observed.supported || observed.chain.empty()) return;  // pointer left target; keep state
        const vf::TargetIdentity previous = paneAvailable_ ? paneDiscovery_.identity
                                                           : baseTargetIdentity();
        const vf::TargetIdentity observedIdentity = observed.identity;
        if (targetObserved_ && observedIdentity == previous) {
            // Same identity: keep the current selected ancestor choice if any.
            return;
        }
        paneDiscovery_ = std::move(observed);
        paneAvailable_ = true;
        paneChoice_ = 0;
        const auto check = targetTracker_.observe(observedIdentity);
        if (targetObserved_ && check.freshRevision) {
            if (check.change == vf::TargetChange::ProcessChanged ||
                check.change == vf::TargetChange::WindowChanged) { closeSession(); return; }
            // Same top-level window but tab/pane/child replacement: discard all old target work.
            cancelPendingReveal();
            clearDocument();
            session_.relayout();
            overlay_->hide();
            refreshPixels(true);
        }
        targetObserved_ = true;
    }
    void cyclePane() {
        if (!session_.active() || !paneAvailable_ || paneDiscovery_.chain.size() <= 1) {
            if (session_.active())
                setStatus(L"No additional containing pane to select.\nEnter next   |   Shift+Enter previous   |   Esc close");
            return;
        }
        if (navigating_ && session_.navigationCurrent(navigationRequest_)) return;
        paneChoice_ = (paneChoice_ + 1) % paneDiscovery_.chain.size();
        notice_.clear();
        const auto check = targetTracker_.observe(currentPaneIdentity());
        (void)check;
        cancelPendingReveal();
        session_.relayout();
        const auto role = paneChoice_ < paneDiscovery_.roles.size()
            ? paneDiscovery_.roles[paneChoice_] : std::wstring(L"pane");
        setStatus(L"Target pane: " + role + L" (F6 cycles outward).\nF5 refresh   |   Esc close");
        refreshPixels(true);
        render();
    }
    void startCapture(HMONITOR monitor, bool automatic, bool reposition) {
        const auto revision = session_.refresh();
        navigating_ = false;
        scrollMaxArmed_ = false;
        KillTimer(window_, ScrollDebounceTimer); KillTimer(window_, ScrollMaxTimer);
        KillTimer(window_, VisualSampleTimer);
        changeBaseline_ = false;
        loading_ = true; capturing_ = true; ready_ = false;
        notice_.clear();
        sessionStart_ = vf::Clock::now();
        ++rasterSessionEpoch_;
        overlay_->release(); index_.reset(); matches_.clear(); visibleCopies_.clear(); selection_ = 0;
        mergedOccurrences_.clear(); mergedVisualWords_.clear();
        ShowWindow(stop_, SW_HIDE);
        ocrWords_.clear(); exact_ = {}; ocrArrived_ = ocrFinal_ = textFinal_ = failed_ = false; firstMs_ = 0;
        SetWindowTextW(count_, automatic ? L"Updating" : L"Scanning");
        if (!automatic) setStatus(L"Reading this monitor locally...\nEnter next   |   Shift+Enter previous   |   F5 refresh   |   F6 pane   |   Esc close");
        if (reposition || monitor != monitor_) positionSearch(monitor);  // keep a dragged bar in place
        monitor_ = monitor;
        startScrollWatch();
        if (!SetWindowDisplayAffinity(window_, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */))
            throw vf::winError("Cannot exclude search bar from OCR capture");
        // Use WM_HOTKEY's foreground permission before asynchronous capture.
        // Exclude only until the worker has copied the pixels, then allow screenshots.
        if (!automatic) { showSearch(); uiMs_ = vf::milliseconds(sessionStart_); }
        {
            const RECT area = vf::monitorInfo(monitor).rcMonitor;
            std::lock_guard lock(mutex_);
            const Job job{revision, monitor, sessionStart_, vf::isDesktopWindow(originalWindow_), originalWindow_};
            issued_ = revision;
            pending_ = job; pendingText_ = job;
            pendingReveal_.reset();
            if (options_.pageText && originalWindow_ && IsWindow(originalWindow_))
                pendingDocument_ = DocumentReadCommand{revision, originalWindow_, area};
            else
                pendingDocument_.reset();
            frame_ = {}; textStatus_ = {};
        }
        condition_.notify_one(); textCondition_.notify_one();
    }
    void openSession(HWND foreground = nullptr) {
        if (exiting_ || session_.active()) return;
        originalWindow_ = foreground ? foreground : GetForegroundWindow();
        session_.open(targetIdentity(originalWindow_));
        token_ = session_.revision().session;
        active_ = true;
        monitor_ = nullptr;
        clearDocument();
        startFocusWatch();
        startGeometryWatch();
        openPaneDiscovery();
        startCapture(vf::cursorMonitor(), false, true);
    }
    void refreshPixels(bool automatic = false) {
        if (exiting_ || session_.phase() != vf::SessionPhase::Running) return;
        startCapture(vf::cursorMonitor(), automatic, false);
    }
    // Hotkey/tray activation: open a fresh session, or bring the existing bar back with its query.
    void activateSearch(HWND foreground = nullptr) {
        if (exiting_) return;
        if (!session_.active()) { openSession(foreground); return; }
        const auto change = session_.focus(vf::FocusOwner::SearchBar);
        showSearch();
        if (change.resumed) refreshPixels(true);
        else if (ready_) render();
    }
    void onForegroundChange() {
        if (!session_.active() || exiting_) return;
        const HWND foreground = GetForegroundWindow();
        if (!foreground) return;
        const HWND root = GetAncestor(foreground, GA_ROOT);
        if (root == window_) {
            const auto change = session_.focus(vf::FocusOwner::SearchBar);
            if (change.resumed) refreshPixels(true);
            return;
        }
        if (!IsWindow(originalWindow_) || targetIdentity(originalWindow_) != session_.target()) {
            closeSession(false);
            return;
        }
        if (isTargetWindow(root)) {
            recheckTargetPanes();
            if (!session_.active()) return;
            const auto change = session_.focus(vf::FocusOwner::Target);
            if (change.resumed) refreshPixels(true);
        } else {
            const auto change = session_.focus(vf::FocusOwner::Other);
            if (change.paused) {
                overlay_->hide();
                stopScrollWatch();
                cancelPendingReveal();
                SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
                setStatus(L"Paused — return to the target window or the search bar to resume.\nEsc close");
            }
        }
    }
    void closeSession(bool restore = true) {
        const bool hadFocus = GetForegroundWindow() == window_;
        stopScrollWatch();
        stopFocusWatch();
        stopGeometryWatch();
        KillTimer(window_, VisualSampleTimer);
        changeBaseline_ = false;
        changeDetector_.setSearchActive(false);
        session_.close();
        token_ = session_.revision().session;
        active_ = false; loading_ = false; capturing_ = false; ready_ = false;
        paneDiscovery_ = {};
        paneChoice_ = 0;
        paneAvailable_ = false;
        targetTracker_ = {};
        targetObserved_ = false;
        discoveryPoint_ = {};
        clearDocument();
        { std::lock_guard lock(mutex_); pending_.reset(); pendingText_.reset(); frame_ = {}; textStatus_ = {}; }
        ShowWindow(window_, SW_HIDE);
        SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
        if (overlay_) overlay_->release();
        index_.reset(); std::vector<vf::Match>().swap(matches_); visibleCopies_.clear();
        std::vector<vf::Word>().swap(ocrWords_); exact_ = {};
        SetWindowTextW(edit_, L"");
        if (restore && hadFocus && IsWindow(originalWindow_)) SetForegroundWindow(originalWindow_);
        originalWindow_ = nullptr;
    }
    std::wstring query() const {
        const int length = GetWindowTextLengthW(edit_);
        std::wstring text(size_t(length) + 1, L'\0');
        GetWindowTextW(edit_,text.data(),length+1); text.resize(length);
        return text;
    }
    void updateSearch() {
        if (!session_.active()) return;
        const auto text = query();
        const auto beforeQuery = session_.revision().query;
        session_.editQuery(text);  // even before the first result, so stale query results stay stale
        if (options_.hasVisualExample()) {
            render();
            setStatus((visualExampleStatus_.empty() ? std::wstring(L"Visual example search uses the crop from --visual-example.")
                                                    : visualExampleStatus_) +
                      L"\nEnter next occurrence   |   F5 refresh   |   Esc close");
            return;
        }
        if (querySpecial() && !options_.semantic) {
            queryEngine_.setQuery(text, options_.query);
            const auto& parsed = queryEngine_.parsed();
            queryError_ = parsed.valid() ? std::wstring() : parsed.error;
        } else {
            queryError_.clear();
        }
        if (!options_.semantic) semanticNotice_.clear();
        if (session_.revision().query != beforeQuery) {
            notice_.clear();
            preview_.clear();
            semanticNotice_.clear();
            cancelPendingReveal();
            selectionTracker_.clear();
            if (documentIndex_) recomputeDocumentHits(std::nullopt);
        }
        if (!ready_ || !index_) return;
        const auto start = vf::Clock::now();
        matches_ = findVisibleMatches(text); selection_ = 0;
        searchMs_ = vf::milliseconds(start);
        recomputeMerged();
        render();
        static const wchar_t keys[] = L"Enter next   |   Shift+Enter previous   |   F5 refresh   |   F6 pane   |   Esc close";
        std::wstring state;
        if (text.empty()) state = L"Type to find text on this monitor.";
        else if (matches_.empty()) state = L"No matches. Try a shorter phrase or refresh the screen.";
        if (!documentHits_.empty()) {
            if (!loading_) {
                vf::ProgressSnapshot snapshot;
                snapshot.confirmedHits = documentHits_.size();
                if (navigator_.hasSelection()) snapshot.selectedOrdinal = navigator_.selectedIndex() + 1;
                snapshot.direction = vf::SearchDirection::Down;
                snapshot.stop = documentPartial_ ? vf::StopReason::Searching
                                                 : vf::StopReason::Complete;
                state = vf::formatProgress(snapshot);
            } else {
                state = std::to_wstring(documentHits_.size()) +
                        (documentHits_.size() == 1 ? L" match in the document" : L" matches in the document");
            }
        }
        if (!queryError_.empty()) state = L"Query error: " + queryError_;
        else if (!semanticNotice_.empty() && !notice_.empty()) state = notice_ + L" · " + semanticNotice_;
        else if (!semanticNotice_.empty() && state.empty()) state = semanticNotice_;
        else if (!semanticNotice_.empty() && !preview_.empty()) state += L" · " + semanticNotice_;
        else if (!preview_.empty() && !notice_.empty()) state = notice_ + L" · " + preview_;
        else if (!notice_.empty()) state = notice_;
        else if (!preview_.empty()) state += (state.empty() ? L"" : L" · ") + preview_;
        else if (loading_) state = state.empty() ? L"Reading more text..." : state + L" Still reading...";
        setStatus(state.empty() ? std::wstring(keys) : state + L"\n" + keys);
    }
    // Results from the OCR and text lanes arrive separately; each arrival rebuilds the index from both.
    void rebuild() {
        // Nothing to show yet: the text lane found nothing and OCR has not reported.
        if (!ocrArrived_ && exact_.words.empty()) return;
        const auto start = vf::Clock::now();
        auto words = ocrWords_;
        vf::mergeExactText(words, exact_);
        mergedVisualWords_ = words;
        index_ = std::make_unique<vf::SearchIndex>(words);
        indexMs_ = vf::milliseconds(start);
        ready_ = true; loading_ = !(ocrFinal_ && textFinal_);
        if (!firstMs_) firstMs_ = vf::milliseconds(sessionStart_);
        updateSearch();
        if (loading_) return;
        totalMs_ = vf::milliseconds(sessionStart_);
        if (!index_->wordCount()) setStatus(L"No readable text found on this monitor.\nF5 refresh   |   F6 pane   |   Esc close");
        if (!options_.smokeOutput.empty()) SetTimer(window_,8,80,nullptr);
    }
    void render() {
        if (session_.phase() != vf::SessionPhase::Running) { overlay_->hide(); return; }
        const auto outline = currentPaneOutline();
        if (!documentHits_.empty()) {
            std::vector<vf::Match> display;
            std::optional<std::size_t> selectedDisplay;
            const bool selectionCleared = selectionTracker_.removed();
            const auto selectedHit = selectionCleared ? std::optional<vf::Hit>{}
                                                      : navigator_.selected();
            for (const auto& occurrence : mergedOccurrences_) {
                if (occurrence.regions.empty()) continue;
                if (!(occurrence.bounds.width > 0 && occurrence.bounds.height > 0)) continue;
                if (selectedHit && occurrence.hit && *occurrence.hit == *selectedHit &&
                    !selectedDisplay)
                    selectedDisplay = display.size();
                vf::Match match;
                match.bounds = occurrence.bounds;
                match.regions = occurrence.regions;
                display.push_back(std::move(match));
            }
            overlayMs_ = overlay_->render(display, selectedDisplay.value_or(display.size()), outline);
        } else {
            overlayMs_ = overlay_->render(matches_, selection_, outline);
        }
        std::wstring count;
        if (!documentHits_.empty()) {
            const auto position = navigator_.hasSelection() ? navigator_.selectedIndex() + 1 : 0;
            count = std::to_wstring(position) + L" / " + std::to_wstring(documentHits_.size());
        } else {
            count = matches_.empty() ? L"0 matches" :
                std::to_wstring(selection_+1) + L" / " + std::to_wstring(matches_.size());
        }
        SetWindowTextW(count_, count.c_str());
    }
    void navigate(int direction) {
        if (session_.phase() != vf::SessionPhase::Running) return;
        if (!documentHits_.empty()) { navigateDocument(direction); SetFocus(edit_); return; }
        if (matches_.empty()) return;
        selection_ = direction > 0 ? (selection_+1) % matches_.size() :
                     (selection_+matches_.size()-1) % matches_.size();
        render(); SetFocus(edit_);
    }
    template<class T> void post(UINT message, std::unique_ptr<T> data) {
        // Keep ownership if the UI no longer accepts messages.
        if (PostMessageW(window_,message,0,reinterpret_cast<LPARAM>(data.get()))) data.release();
    }
    static bool tooSmall(const std::vector<vf::Word>& words) {
        if (words.size() < 20) return true;
        std::vector<double> heights;
        for (const auto& word : words) heights.push_back(word.bounds.height);
        std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
        return heights[heights.size() / 2] < 11;
    }
    void publishFrame(const Job& job, const vf::Capture& capture) {
        {
            std::lock_guard lock(mutex_);
            if (job.revision.session != token_.load()) return;  // stale session: do not keep its screenshot
            frame_ = Frame{job.revision, capture.bitmap, capture.coordinates};
        }
        frameCondition_.notify_all();
    }
    // Words the text lane found for this frame, once it has finished (0 if it has not within `wait`).
    size_t exactWords(const vf::SessionRevision& revision, std::chrono::milliseconds wait) {
        std::unique_lock lock(mutex_);
        textDone_.wait_for(lock, wait, [&] {
            return stopping_ || revision.session != token_.load() ||
                   (textStatus_.revision == revision && textStatus_.done);
        });
        return textStatus_.revision == revision && textStatus_.done ? textStatus_.words : 0;
    }
    std::unique_ptr<Finished> ocrResult(const Job& job, std::vector<vf::Word> words, bool final,
                                        const std::wstring& language, double captureMs, double ocrMs) {
        auto result = std::make_unique<Finished>();
        result->revision = job.revision; result->final = final; result->words = std::move(words);
        result->language = language; result->captureMs = captureMs; result->ocrMs = ocrMs;
        return result;
    }
    void work() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            {
            vf::Ocr ocr(options_.language);
            for (;;) {
                Job job{};
                {
                    std::unique_lock lock(mutex_);
                    condition_.wait(lock, [&] { return stopping_ || pending_.has_value(); });
                    if (stopping_) break;
                    job = *pending_; pending_.reset();
                }
                try {
                    // Let the compositor apply capture exclusion before taking the screenshot.
                    DwmFlush();
                    auto capture = vf::captureScreen(job.monitor, vf::Ocr::maxDimension());
                    if (job.revision.session != token_.load()) continue;
                    post(CapturedMessage, std::make_unique<Captured>(Captured{
                        job.revision, capture.coordinates, capture.captureMs}));
                    publishFrame(job, capture);  // after the post: text results never overtake it
                    const auto coordinates = capture.coordinates;
                    const auto pixels = capture.bitmap;  // kept for a possible enlarged second pass
                    const double captureMs = capture.captureMs;
                    auto output = ocr.recognize(capture);
                    if (job.revision.session != token_.load()) continue;
                    const bool retry = tooSmall(output.words);
                    // Show what the first pass found right away; the second pass only refines it.
                    post(FinishedMessage, ocrResult(job, retry ? output.words : std::move(output.words), !retry,
                                                    output.language, captureMs, output.ocrMs));
                    if (!retry) continue;
                    // Tiny text (zoomed-out pages) is often unreadable at native size. When the
                    // application reported its text exactly, enlarging adds nothing: skip it.
                    if (exactWords(job.revision, std::chrono::milliseconds(300)) < 20 &&
                        job.revision.session == token_.load()) {
                        auto big = vf::upscale(*pixels, coordinates, 2.0, vf::Ocr::maxDimension());
                        auto second = ocr.recognize(big);
                        if (job.revision.session != token_.load()) continue;
                        if (second.words.size() > output.words.size()) {
                            second.ocrMs += output.ocrMs; output = std::move(second);
                        }
                    }
                    if (job.revision.session == token_.load())
                        post(FinishedMessage, ocrResult(job, std::move(output.words), true,
                                                        output.language, captureMs, output.ocrMs));
                } catch (const winrt::hresult_error& e) {
                    auto failed = std::make_unique<Finished>(); failed->revision = job.revision;
                    failed->error = L"Windows OCR: " + std::wstring(e.message());
                    if (job.revision.session == token_.load()) post(FinishedMessage, std::move(failed));
                } catch (const std::exception& e) {
                    auto failed = std::make_unique<Finished>(); failed->revision = job.revision;
                    failed->error = wide(e.what());
                    if (job.revision.session == token_.load()) post(FinishedMessage, std::move(failed));
                }
            }
            }
            winrt::uninit_apartment();
        } catch (const winrt::hresult_error& e) {
            vf::SessionRevision revision{};
            { std::lock_guard lock(mutex_); revision = issued_; }
            auto finished = std::make_unique<Finished>(); finished->revision = revision;
            finished->error = e.message().c_str(); post(FinishedMessage, std::move(finished));
        } catch (const std::exception& e) {
            vf::SessionRevision revision{};
            { std::lock_guard lock(mutex_); revision = issued_; }
            auto finished = std::make_unique<Finished>(); finished->revision = revision;
            finished->error = wide(e.what()); post(FinishedMessage, std::move(finished));
        }
    }
    // Exact text for one session: what the application in front (and the one under the cursor) says it
    // shows, or Explorer's desktop icon names. Runs beside OCR, so a slow application never delays it.
    vf::ExactText collectText(const Job& job, const vf::AccessibleText* reader) {
        std::vector<vf::TextNode> nodes;
        const HWND overlayWindow = overlay_->window();
        if (!job.desktop && reader && job.target && IsWindow(job.target)) {
            const RECT area = vf::monitorInfo(job.monitor).rcMonitor;
            std::vector<HWND> roots;
            const auto add = [&](HWND window) {
                const HWND root = window ? GetAncestor(window, GA_ROOT) : nullptr;
                if (!root || root == window_ || root == overlayWindow || vf::isDesktopWindow(root) ||
                    std::find(roots.begin(), roots.end(), root) != roots.end() || vf::avoidsAccessibility(root)) return;
                roots.push_back(root);
            };
            add(job.target);
            POINT cursor{};
            if (GetCursorPos(&cursor)) add(WindowFromPoint(cursor));
            for (const HWND root : roots) {
                vf::PageRead page;
                for (int attempt = 0; attempt < 8; ++attempt) {
                    page = reader->read(root, area, {root, window_, overlayWindow});
                    if (page.ready || job.revision.session != token_.load()) break;
                    // Browsers build their accessibility tree when first asked, then keep it.
                    std::this_thread::sleep_for(std::chrono::milliseconds(150));
                }
                nodes.insert(nodes.end(), std::make_move_iterator(page.nodes.begin()),
                             std::make_move_iterator(page.nodes.end()));
            }
        }
        if (nodes.empty() && !job.desktop) return {};
        // Line positions come from this session's own pixels; wait briefly for them.
        std::shared_ptr<vf::Bitmap> pixels;
        vf::Coordinates coordinates{};
        {
            std::unique_lock lock(mutex_);
            frameCondition_.wait_for(lock, std::chrono::milliseconds(300), [&] {
                return stopping_ || job.revision.session != token_.load() || frame_.revision == job.revision;
            });
            if (frame_.revision == job.revision) { pixels = frame_.bitmap; coordinates = frame_.coordinates; }
        }
        if (job.desktop) return pixels ? vf::exactLabels(vf::desktopLabels(coordinates, window_)) : vf::ExactText{};
        return vf::layoutText(nodes, pixels ? &coordinates : nullptr, pixels.get());
    }
    void textWork() {
        const HRESULT initialised = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            std::unique_ptr<vf::AccessibleText> reader;
            std::unique_ptr<vf::NativeTextReader> native;
            std::unique_ptr<vf::NativeControlReader> controls;
            int provider = 0;  // 0 = none, 1 = TextPattern document, 2 = named controls
            try {
                if (options_.pageText) {
                    reader = std::make_unique<vf::AccessibleText>();
                    native = std::make_unique<vf::NativeTextReader>();
                    controls = std::make_unique<vf::NativeControlReader>();
                }
            } catch (...) {}
            for (;;) {
                Job job{};
                DocumentReadCommand documentJob{};
                RevealCommand revealJob{};
                int work = 0;
                {
                    std::unique_lock lock(mutex_);
                    textCondition_.wait(lock, [&] {
                        return stopping_ || pendingReveal_.has_value() || pendingText_.has_value() ||
                               pendingDocument_.has_value();
                    });
                    if (stopping_) break;
                    if (pendingReveal_) {
                        work = 2; revealJob = *pendingReveal_; pendingReveal_.reset();
                    } else if (pendingText_) {
                        work = 1; job = *pendingText_; pendingText_.reset();
                    } else {
                        work = 3; documentJob = *pendingDocument_; pendingDocument_.reset();
                    }
                }
                if (work == 2) {
                    vf::RevealResult revealResult;
                    try {
                        if (provider == 1 && native) revealResult = native->reveal(revealJob.hit);
                        else if (provider == 2 && controls) revealResult = controls->reveal(revealJob.hit);
                        else revealResult.error = L"Text reader is disabled";
                    } catch (...) { revealResult.error = L"The reveal request failed"; }
                    if (revealJob.revision.session == token_.load()) {
                        auto reply = std::make_unique<RevealReply>();
                        reply->revision = revealJob.revision; reply->request = revealJob.request;
                        reply->result = std::move(revealResult);
                        post(RevealMessage, std::move(reply));
                    }
                    continue;
                }
                if (work == 3) {
                    auto read = std::make_unique<DocumentRead>();
                    read->revision = documentJob.revision;
                    try {
                        provider = 0;
                        if (native) {
                            auto result = native->read(documentJob.target, documentJob.monitor);
                            if (result.supported) {
                                provider = 1;
                                read->supported = true;
                                read->partial = result.partial;
                                read->blocks = std::move(result.blocks);
                                read->regions = std::move(result.regions);
                            }
                        }
                        if (provider == 0 && controls) {
                            auto result = controls->read(documentJob.target, documentJob.monitor);
                            if (result.supported) {
                                provider = 2;
                                read->supported = true;
                                read->partial = result.partial;
                                read->blocks = std::move(result.blocks);
                                read->regions = std::move(result.regions);
                                read->controlTypes = std::move(result.controlTypes);
                            }
                        }
                    } catch (...) { /* visible search still works */ }
                    if (documentJob.revision.session == token_.load()) post(DocumentMessage, std::move(read));
                    continue;
                }
                auto result = std::make_unique<Finished>(); result->revision = job.revision; result->text = true;
                try { result->exact = collectText(job, reader.get()); } catch (...) { /* OCR still covers the screen */ }
                {
                    std::lock_guard lock(mutex_);
                    if (frame_.revision == job.revision) frame_.bitmap.reset();  // release the screenshot
                    textStatus_ = TextStatus{job.revision, true, result->exact.words.size()};
                }
                textDone_.notify_all();
                if (job.revision.session == token_.load()) post(FinishedMessage, std::move(result));
            }
        }
        if (SUCCEEDED(initialised)) CoUninitialize();
    }
    // Live raster scanner worker (PLANS.md P1): captures the selected pane, verifies movement
    // from pixels, recognizes only padded changed crops, maintains the spatial index and posts
    // progressive updates back to the UI thread.
    void rasterWork() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            {
            vf::Ocr ocr(options_.language);
            struct Live {
                bool valid{};
                vf::TargetId target{};
                HMONITOR monitor{};
                vf::Id paneId{1};
                std::uint64_t epoch{};
                vf::Box paneDesktop{};
                int paneX{}, paneY{}, paneW{}, paneH{};
                int monitorW{}, monitorH{};
                vf::Coordinates coordinates{};
                std::vector<unsigned char> previousMonitor, previousPane;
                vf::RasterSpatialIndex index;
                vf::StickyLayerTracker sticky;
                vf::StartAnchor anchor;
                int lineHeight{20};
                int offset{};
                int anchorOffset{};
                bool hasBounds{};
                int topBoundary{}, bottomBoundary{};
                vf::FrameWorkingSet frames{3};
                vf::Id frame{};
                std::int64_t cursor{-1};
                std::wstring cursorQuery;
                std::uint64_t generation{};
            } live;

            const auto markerTicks = [&](const RasterCommand& command) {
                std::vector<vf::OverlayMarker> ticks;
                if (!live.valid || !live.hasBounds || live.bottomBoundary <= live.topBoundary ||
                    command.query.empty())
                    return ticks;
                const auto blocks = live.index.blocks(live.paneId);
                vf::DocumentIndex document(blocks);
                std::vector<vf::MarkerHit> hits;
                std::size_t sequence = 0;
                for (const auto& hit : document.find(command.query)) {
                    const vf::RasterRecord* record = live.index.record(hit.block);
                    if (!record || record->fixed) continue;
                    hits.push_back(vf::MarkerHit{++sequence, 1,
                                                 0.5 * double(record->docTop + record->docBottom)});
                }
                if (hits.empty()) return ticks;
                const vf::ContentExtent extent{true, double(live.topBoundary),
                                               double(live.bottomBoundary - live.topBoundary)};
                const double trackHeight = 300.0;
                const auto track = vf::buildMarkerTrack(hits, trackHeight, extent, 4.0);
                if (track.presentation == vf::MarkerPresentation::GroupedList) return ticks;
                for (const auto& group : track.groups)
                    for (const auto& cluster : group.clusters)
                        if (cluster.position)
                            ticks.push_back(vf::OverlayMarker{*cluster.position / trackHeight,
                                                              int(cluster.count), false});
                return ticks;
            };
            const auto postUpdate = [&](const RasterCommand& command, std::wstring status,
                                        std::vector<vf::Match> matches, std::size_t selected,
                                        bool finished, bool found, bool complete, bool failed) {
                auto update = std::make_unique<RasterUpdate>();
                update->revision = command.revision;
                update->request = command.request;
                update->status = std::move(status);
                update->matches = std::move(matches);
                update->selected = selected;
                update->finished = finished;
                update->found = found;
                update->complete = complete;
                update->failed = failed;
                update->markers = markerTicks(command);
                post(RasterMessage, std::move(update));
            };

            for (;;) {
                RasterCommand command;
                {
                    std::unique_lock lock(mutex_);
                    rasterCondition_.wait(lock, [&] {
                        return stopping_ || pendingRaster_.has_value();
                    });
                    if (stopping_) break;
                    command = *pendingRaster_;
                    pendingRaster_.reset();
                }
                const std::uint64_t generation = command.request;
                const auto cancelled = [&] { return rasterGeneration_.load() != generation; };
                const HWND targetRoot = GetAncestor(command.target, GA_ROOT);
                const POINT panePoint{int(command.paneDesktop.x + command.paneDesktop.width * 0.5),
                                      int(command.paneDesktop.y + command.paneDesktop.height * 0.5)};

                const bool sameSession = live.valid && live.epoch == command.epoch &&
                    live.target.window ==
                        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(command.target)) &&
                    live.monitor == command.monitor && live.paneId == command.paneId &&
                    std::abs(live.paneDesktop.x - command.paneDesktop.x) <= 2 &&
                    std::abs(live.paneDesktop.y - command.paneDesktop.y) <= 2 &&
                    std::abs(live.paneDesktop.width - command.paneDesktop.width) <= 2 &&
                    std::abs(live.paneDesktop.height - command.paneDesktop.height) <= 2 &&
                    live.index.size() > 0;

                if (command.kind == RasterCommand::Kind::Return) {
                    if (!sameSession) {
                        postUpdate(command, L"No visual scan has a saved starting position.",
                                   {}, 0, true, false, false, true);
                        continue;
                    }
                    const int maxOffset = live.hasBounds ? live.bottomBoundary - live.paneH : -1;
                    const auto plan = vf::resolveReturn(live.anchor, live.index, live.offset,
                                                        live.paneH, maxOffset);
                    // Build a one-request controller just to drive the anchor jump measurement.
                    vf::ScanController controller;
                    controller.setConfig(vf::ScanConfig{live.paneH});
                    controller.setMode(vf::ScanMode::FindNext);
                    controller.setDirection(plan.targetOffset >= live.offset ? vf::SearchDirection::Down
                                                                              : vf::SearchDirection::Up);
                    const vf::TargetGate gate{true, true, true, true, live.paneId};
                    if (!controller.prepare(live.paneId, gate, live.anchorOffset)) {
                        postUpdate(command, L"Visual target is no longer supported.",
                                   {}, 0, true, false, false, true);
                        continue;
                    }
                    const auto jump = controller.returnToStart();
                    const int delta = plan.targetOffset - live.offset;
                    if (jump && std::abs(delta) > live.lineHeight) {
                        const vf::SearchDirection direction = delta > 0 ? vf::SearchDirection::Down
                                                                        : vf::SearchDirection::Up;
                        const int physicalStep = int(std::lround(
                            std::abs(delta) * double(live.coordinates.screenHeight) /
                            std::max(1, live.coordinates.imageHeight)));
                        if (!vf::scrollPaneDirect(panePoint, direction, physicalStep, live.paneH,
                                                  live.lineHeight)) {
                            const bool fallback = vf::scrollPaneWheelFallback(
                                panePoint, direction, physicalStep, targetRoot,
                                live.paneDesktop, live.lineHeight);
                            if (!fallback) {
                                postUpdate(command, L"Visual target cannot scroll from here.",
                                           {}, 0, true, false, false, true);
                                continue;
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(120));
                        vf::Capture cap = vf::captureScreen(command.monitor, vf::Ocr::maxDimension());
                        auto pixels = copyPixels(*cap.bitmap);
                        const vf::FrameBuffer oldView{live.previousMonitor.data(), live.monitorW,
                                                      live.monitorH, 0};
                        const vf::FrameBuffer newView{pixels.data(), live.monitorW, live.monitorH, 0};
                        vf::PanelGeometry geometry;
                        geometry.moving = vf::PanelArea{live.paneX, live.paneY, live.paneW, live.paneH};
                        const auto check = vf::verifyPanelMotion(oldView, newView, geometry, direction);
                        if (check.accepted && check.dy != 0) {
                            live.offset += check.dy;
                            live.previousMonitor = pixels;
                            live.previousPane = cropPanePixels(pixels, live.monitorW, live.paneX,
                                                               live.paneY, live.paneW, live.paneH);
                            live.frames.add(++live.frame,
                                static_cast<long long>(live.monitorW) * live.monitorH * 4);
                        }
                    }
                    std::vector<vf::Match> matches;
                    std::size_t selected = 0;
                    const auto blocks = live.index.blocks(live.paneId);
                    vf::DocumentIndex document(blocks);
                    const auto hits = document.find(command.query);
                    const int residual = plan.targetOffset - live.offset;
                    for (const auto& hit : hits) {
                        const auto box = live.index.frameBoxForHit(hit, live.offset, vf::PanelInsets{});
                        if (!box || box->y + box->height < 0 || box->y > live.paneH) continue;
                        const vf::Box captureBox{live.paneX + box->x, live.paneY + box->y,
                                                 box->width, box->height};
                        vf::Match match;
                        match.bounds = vf::captureToDesktop(live.coordinates, captureBox);
                        match.regions = {match.bounds};
                        matches.push_back(match);
                    }
                    std::wstring status = plan.message;
                    if (std::abs(residual) > live.lineHeight)
                        status += L" (residual " + std::to_wstring(residual) + L" px)";
                    postUpdate(command, status, std::move(matches), selected, true, false,
                               false, plan.manifestLost);
                    continue;
                }

                if (!sameSession) {
                    live = Live{};
                    live.target = targetIdentity(command.target);
                    live.monitor = command.monitor;
                    live.paneId = command.paneId;
                    live.epoch = command.epoch;
                    live.paneDesktop = command.paneDesktop;
                    live.anchorOffset = 0;
                    vf::Capture cap = vf::captureScreen(command.monitor, vf::Ocr::maxDimension());
                    live.coordinates = cap.coordinates;
                    live.monitorW = cap.bitmap->width;
                    live.monitorH = cap.bitmap->height;
                    const vf::Box captureBox = vf::desktopToCapture(live.coordinates, command.paneDesktop);
                    const int left = std::clamp(int(std::floor(captureBox.x)), 0, live.monitorW - 1);
                    const int top = std::clamp(int(std::floor(captureBox.y)), 0, live.monitorH - 1);
                    const int right = std::clamp(int(std::ceil(captureBox.x + captureBox.width)),
                                                 left + 1, live.monitorW);
                    const int bottom = std::clamp(int(std::ceil(captureBox.y + captureBox.height)),
                                                  top + 1, live.monitorH);
                    live.paneX = left; live.paneY = top;
                    live.paneW = right - left; live.paneH = bottom - top;
                    live.previousMonitor = copyPixels(*cap.bitmap);
                    live.previousPane = cropPanePixels(live.previousMonitor, live.monitorW,
                                                       live.paneX, live.paneY, live.paneW, live.paneH);
                    std::vector<vf::Word> words;
                    std::vector<double> heights;
                    try {
                    auto output = ocr.recognizeRegion(cap, live.paneX, live.paneY, live.paneW, live.paneH);
                    for (auto word : output.words) {
                        const vf::Box box = vf::desktopToCapture(cap.coordinates, word.bounds);
                        word.bounds = vf::Box{box.x - live.paneX, box.y - live.paneY,
                                              box.width, box.height};
                        heights.push_back(word.bounds.height);
                        words.push_back(std::move(word));
                    }
                    } catch (...) {
                        postUpdate(command, L"OCR failed while reading this visual pane.",
                                   {}, 0, true, false, false, true);
                        continue;
                    }
                    std::sort(heights.begin(), heights.end());
                    live.lineHeight = heights.empty() ? 20
                        : std::max(8, int(std::lround(heights[heights.size() / 2])));
                    live.index = vf::RasterSpatialIndex(live.lineHeight);
                    live.sticky = vf::StickyLayerTracker(2, std::max(3.0, live.lineHeight * 0.3));
                    live.index.insertObservation(live.paneId, 1, 0, vf::PanelInsets{}, words, ++live.frame);
                    live.sticky.observe(groupFrameLines(words), 0);
                    const auto telemetry = vf::scrollTelemetryAt(panePoint);
                    double percent = -1.0;
                    if (telemetry.supported && telemetry.viewSize > 0.0) {
                        const double extent = double(live.paneH) * 100.0 / telemetry.viewSize;
                        const double current = (telemetry.percent >= 0.0 ? telemetry.percent : 0.0) /
                                               100.0 * std::max(0.0, extent - live.paneH);
                        live.topBoundary = -int(std::lround(current));
                        live.bottomBoundary = int(std::lround(extent - current));
                        live.hasBounds = true;
                        percent = telemetry.percent;
                    }
                    live.anchor = vf::captureStartAnchor(live.paneId, 0, live.paneH, live.index,
                                                         0, live.lineHeight, percent);
                    live.frames.add(live.frame,
                                    static_cast<long long>(live.paneW) * live.paneH * 4);
                    live.valid = true;
                }

                vf::ScanController controller;
                vf::ScanConfig scanConfig;
                scanConfig.paneHeight = live.paneH;
                controller.setConfig(scanConfig);
                const bool findAll = command.kind == RasterCommand::Kind::FindAll;
                controller.setMode(findAll ? vf::ScanMode::FindAll : vf::ScanMode::FindNext);
                vf::SearchDirection direction = command.kind == RasterCommand::Kind::Previous
                    ? vf::SearchDirection::Up : vf::SearchDirection::Down;
                controller.setDirection(direction);
                const vf::TargetGate gate{true, true, true, true, live.paneId};
                if (!controller.prepare(live.paneId, gate, live.offset)) {
                    postUpdate(command, L"Visual pane target is unsupported.", {},
                               0, true, false, false, true);
                    continue;
                }
                if (!findAll && live.cursor >= 0 && live.cursorQuery == command.query)
                    controller.setCursor(live.cursor);

                const auto buildSample = [&]() {
                    vf::StableSample sample;
                    sample.visibleBegin = live.offset;
                    sample.visibleEnd = live.offset + live.paneH;
                    const auto blocks = live.index.blocks(live.paneId);
                    vf::DocumentIndex document(blocks);
                    for (const auto& hit : document.find(command.query)) {
                        const vf::RasterRecord* rec = live.index.record(hit.block);
                        if (!rec || rec->fixed) continue;
                        if (rec->docTop < sample.visibleBegin || rec->docTop >= sample.visibleEnd)
                            continue;
                        sample.hits.push_back(vf::ObservedHit{hit, rec->docTop, rec->docBottom, true});
                    }
                    if (live.hasBounds) {
                        sample.providerTopBoundary = live.topBoundary;
                        sample.providerBottomBoundary = live.bottomBoundary;
                    }
                    return sample;
                };
                const auto visibleMatches = [&](std::optional<vf::Hit> selectedHit,
                                                std::size_t& selectedIndex,
                                                std::wstring& status) {
                    std::vector<vf::Match> matches;
                    selectedIndex = 0;
                    const auto blocks = live.index.blocks(live.paneId);
                    vf::DocumentIndex document(blocks);
                    for (const auto& hit : document.find(command.query)) {
                        const vf::RasterRecord* rec = live.index.record(hit.block);
                        if (!rec) continue;
                        std::optional<vf::Box> box;
                        if (rec->fixed) {
                            box = rec->lastFrameBox;
                        } else if (rec->docTop >= live.offset && rec->docTop < live.offset + live.paneH) {
                            box = live.index.frameBoxForHit(hit, live.offset, vf::PanelInsets{});
                        }
                        if (!box) continue;
                        if (selectedHit && *selectedHit == hit) selectedIndex = matches.size();
                        const vf::Box captureBox{live.paneX + box->x, live.paneY + box->y,
                                                 box->width, box->height};
                        vf::Match match;
                        match.bounds = vf::captureToDesktop(live.coordinates, captureBox);
                        match.regions = {match.bounds};
                        matches.push_back(std::move(match));
                    }
                    status = vf::formatProgress(controller.progressSnapshot());
                    return matches;
                };

                auto sample = buildSample();
                if (!controller.observe(sample)) {
                    postUpdate(command, L"Visual scan could not start from this pane.",
                               {}, 0, true, false, false, true);
                    continue;
                }
                std::wstring lastStatus = L"Searching the pixel pane...";
                std::vector<vf::Match> lastMatches;
                std::size_t lastSelected = 0;
                bool finalFound = false, finalComplete = false, finalFailed = false;
                bool finished = false;
                std::wstring finalStatus;
                for (int guard = 0; guard < 120 && !finished; ++guard) {
                    if (cancelled()) { finished = true; finalStatus.clear(); break; }
                    if (controller.state() == vf::ScanState::Reveal) {
                        const auto candidate = controller.candidateHit();
                        controller.confirmReveal();
                        if (candidate) {
                            live.cursor = candidate->top;
                            live.cursorQuery = command.query;
                        }
                        std::size_t selected = 0;
                        std::wstring status;
                        lastMatches = visibleMatches(candidate ? std::optional<vf::Hit>(candidate->hit)
                                                               : std::nullopt, selected, status);
                        lastSelected = selected;
                        if (!findAll) {
                            finalFound = true;
                            finalStatus = status;
                            finished = true;
                            postUpdate(command, finalStatus, lastMatches, lastSelected, false,
                                       true, false, false);
                            break;
                        }
                        postUpdate(command, status, lastMatches, selected, false, false, false, false);
                        lastStatus = status;
                        continue;
                    }
                    if (controller.state() == vf::ScanState::Observe) {
                        controller.observe(buildSample());
                        continue;
                    }
                    if (controller.state() == vf::ScanState::Advance) {
                        const auto request = controller.advance();
                        if (!request) {
                            finalFailed = true;
                            finalStatus = L"Visual movement blocked: foreground or pointer mismatch.";
                            finished = true;
                            break;
                        }
                        int delta = 0;
                        if (request->kind == vf::MoveKind::AnchorJump) {
                            delta = int(request->targetOffset - live.offset);
                        } else {
                            delta = request->direction == vf::SearchDirection::Down ? request->step
                                                                                   : -request->step;
                        }
                        int targetOffset = live.offset + delta;
                        if (live.hasBounds)
                            targetOffset = std::clamp(targetOffset, live.topBoundary,
                                                      live.bottomBoundary - live.paneH);
                        delta = targetOffset - live.offset;
                        const bool unchangedRequested = delta == 0;
                        const vf::SearchDirection moveDirection = delta >= 0
                            ? vf::SearchDirection::Down : vf::SearchDirection::Up;
                        if (!unchangedRequested) {
                            const int physicalStep = int(std::lround(
                                std::abs(delta) * double(live.coordinates.screenHeight) /
                                std::max(1, live.coordinates.imageHeight)));
                            bool moved = vf::scrollPaneDirect(panePoint, moveDirection, physicalStep,
                                                              live.paneH, live.lineHeight);
                            if (!moved) {
                                moved = vf::scrollPaneWheelFallback(
                                    panePoint, moveDirection, physicalStep, targetRoot,
                                    live.paneDesktop, live.lineHeight);
                            }
                            if (!moved) {
                                finalFailed = true;
                                finalStatus = L"Visual pane cannot scroll: direct scrolling unavailable.";
                                finished = true;
                                break;
                            }
                        }
                        // Wait for a stable frame (two equal captures), allowing time for animation.
                        vf::Capture settled;
                        std::vector<unsigned char> settledPixels;
                        const auto started = vf::Clock::now();
                        std::vector<unsigned char> last;
                        vf::Capture lastCapture;
                        const int minimumWait = unchangedRequested ? 90 : 140;
                        std::this_thread::sleep_for(std::chrono::milliseconds(70));
                        for (int poll = 0; poll < 24; ++poll) {
                            if (cancelled()) break;
                            vf::Capture cap = vf::captureScreen(command.monitor, vf::Ocr::maxDimension());
                            auto pixels = copyPixels(*cap.bitmap);
                            if (!last.empty() && frameChangeFraction(last, pixels) <= 0.00025 &&
                                vf::milliseconds(started) >= minimumWait) {
                                settled = std::move(cap);
                                settledPixels = std::move(pixels);
                                break;
                            }
                            last = pixels;
                            lastCapture = std::move(cap);
                            std::this_thread::sleep_for(std::chrono::milliseconds(28));
                        }
                        if (cancelled()) { finished = true; break; }
                        if (settledPixels.empty()) {
                            settled = std::move(lastCapture);
                            settledPixels = std::move(last);
                        }
                        if (settledPixels.empty()) {
                            finalFailed = true;
                            finalStatus = L"Could not capture the visual pane.";
                            finished = true;
                            break;
                        }
                        const bool changed = frameChangeFraction(live.previousMonitor, settledPixels) > 0.0004;
                        const vf::FrameBuffer oldView{live.previousMonitor.data(), live.monitorW,
                                                      live.monitorH, 0};
                        const vf::FrameBuffer newView{settledPixels.data(), live.monitorW,
                                                      live.monitorH, 0};
                        vf::PanelGeometry geometry;
                        geometry.moving = vf::PanelArea{live.paneX, live.paneY, live.paneW, live.paneH};
                        if (command.parentCheck) {
                            if (live.paneX > 8)
                                geometry.parent.push_back(vf::PanelArea{0, 0, live.paneX - 4, live.monitorH});
                            if (live.paneX + live.paneW + 8 < live.monitorW)
                                geometry.parent.push_back(vf::PanelArea{live.paneX + live.paneW + 4, 0,
                                    live.monitorW - live.paneX - live.paneW - 4, live.monitorH});
                        }
                        vf::PanelMotionCheck check;
                        if (changed)
                            check = vf::verifyPanelMotion(oldView, newView, geometry,
                                                          moveDirection, true, {}, 6.0);
                        else {
                            check.interiorStill = true;
                            check.alignmentStatus = vf::AlignmentStatus::Confident;
                        }
                        const bool confident = check.interiorMoved;
                        const vf::Alignment alignment{
                            confident,
                            check.alignmentStatus != vf::AlignmentStatus::NoOverlap &&
                                check.alignmentStatus != vf::AlignmentStatus::InsufficientOverlap,
                            check.alignmentStatus == vf::AlignmentStatus::Ambiguous ||
                                check.alignmentStatus == vf::AlignmentStatus::InsufficientEvidence,
                            false,
                            confident ? check.dy : 0};
                        int newOffset = live.offset;
                        if (confident) {
                            const auto newPane = cropPanePixels(settledPixels, live.monitorW,
                                                                live.paneX, live.paneY, live.paneW, live.paneH);
                            const vf::FrameBuffer oldPaneView{live.previousPane.data(), live.paneW,
                                                              live.paneH, 0};
                            const vf::FrameBuffer newPaneView{newPane.data(), live.paneW,
                                                              live.paneH, 0};
                            const int dy = check.dy;
                            const bool agrees = vf::overlapPixelsAgree(oldPaneView, newPaneView,
                                vf::PanelArea{0, 0, live.paneW, live.paneH}, dy);
                            std::vector<vf::CropRect> dirty;
                            if (!agrees)
                                dirty = vf::detectChangedRegions(oldPaneView, newPaneView,
                                    vf::PanelArea{0, 0, live.paneW, live.paneH}, dy);
                            const auto plan = vf::planIncrementalOcr(live.paneW, live.paneH,
                                vf::PanelInsets{}, dy, live.lineHeight, dirty, agrees);
                            newOffset = live.offset + dy;
                            std::vector<vf::Word> newWords;
                            for (const auto& crop : plan.crops) {
                                try {
                                    auto output = ocr.recognizeRegion(settled, live.paneX + crop.x,
                                        live.paneY + crop.y, crop.width, crop.height);
                                    for (auto word : output.words) {
                                        const vf::Box box =
                                            vf::desktopToCapture(settled.coordinates, word.bounds);
                                        word.bounds = vf::Box{box.x - live.paneX, box.y - live.paneY,
                                                              box.width, box.height};
                                        newWords.push_back(std::move(word));
                                    }
                                } catch (...) {
                                    // Leave this dirty crop unread; coverage stays partial.
                                }
                            }
                            if (!newWords.empty()) {
                                auto outcome = live.sticky.observe(groupFrameLines(newWords), dy);
                                for (const auto& newly : outcome.newlyFixed)
                                    live.index.retireStationaryFlowAt(newly.text,
                                        int(newly.frameBox.y), newOffset);
                                live.index.replaceFixedLayer(live.paneId, 0, outcome.fixed);
                                std::vector<vf::Word> flowWords;
                                for (const auto& word : newWords) {
                                    bool skip = false;
                                    for (const auto& fixed : outcome.fixed)
                                        if (word.bounds.y >= fixed.frameBox.y - 1 &&
                                            word.bounds.y <= fixed.frameBox.y + fixed.frameBox.height + 1)
                                            skip = true;
                                    for (const auto& suppressed : outcome.suppressed)
                                        if (word.bounds.y >= suppressed.frameBox.y - 1 &&
                                            word.bounds.y <= suppressed.frameBox.y + suppressed.frameBox.height + 1)
                                            skip = true;
                                    if (!skip) flowWords.push_back(word);
                                }
                                live.index.insertObservation(live.paneId, 1, newOffset,
                                                             vf::PanelInsets{}, flowWords, ++live.frame);
                            }
                            live.previousMonitor = std::move(settledPixels);
                            live.previousPane = std::move(newPane);
                            live.coordinates = settled.coordinates;
                            live.offset = newOffset;
                            live.frames.add(live.frame,
                                static_cast<long long>(live.monitorW) * live.monitorH * 4);
                        } else if (changed) {
                            // Keep the last verified frame (parent motion or uncertain shift).
                            live.previousMonitor = std::move(settledPixels);
                            live.previousPane = cropPanePixels(live.previousMonitor, live.monitorW,
                                                               live.paneX, live.paneY, live.paneW, live.paneH);
                        }
                        vf::MoveResult result;
                        result.requestId = request->id;
                        result.moved = changed && !unchangedRequested;
                        result.unchanged = !result.moved;
                        result.displacement = confident ? check.dy : 0;
                        result.stableSample = confident || !result.moved;
                        result.parentMovedUnexpectedly = check.parentMoved;
                        vf::StableSample movedSample = buildSample();
                        controller.settle(result, movedSample);
                        if (controller.state() == vf::ScanState::Align) {
                            controller.align(alignment);
                            if (controller.state() == vf::ScanState::Index) controller.index();
                            if (controller.state() == vf::ScanState::Observe)
                                controller.observe(buildSample());
                        } else if (controller.state() == vf::ScanState::Recover) {
                            controller.recover();
                        } else if (controller.state() == vf::ScanState::Paused) {
                            controller.resume();
                        } else if (controller.state() == vf::ScanState::Observe) {
                            controller.observe(buildSample());
                        }
                        std::size_t selected = 0;
                        std::wstring status;
                        lastMatches = visibleMatches(std::nullopt, selected, status);
                        lastStatus = status;
                        postUpdate(command, status, lastMatches, selected, false, false, false, false);
                        continue;
                    }
                    if (controller.state() == vf::ScanState::Recover) {
                        if (!controller.recover()) { finished = true; finalFailed = true; break; }
                        continue;
                    }
                    if (controller.state() == vf::ScanState::Paused) {
                        if (!controller.resume()) { finished = true; finalFailed = true; break; }
                        continue;
                    }
                    if (controller.state() == vf::ScanState::Finished) {
                        finished = true;
                        finalComplete = controller.complete();
                        finalFailed = !finalComplete && controller.partial() &&
                                      controller.stopReason() != vf::ScanStopReason::BoundaryReached;
                        finalStatus = vf::formatProgress(controller.progressSnapshot());
                        if (!controller.message().empty()) finalStatus += L" \u00B7 " + controller.message();
                        break;
                    }
                    break;
                }
                if (cancelled()) continue;
                std::size_t selected = 0;
                std::wstring status;
                lastMatches = visibleMatches(controller.selectedHit() ? std::optional<vf::Hit>(controller.selectedHit()->hit)
                                                                      : std::nullopt,
                                             selected, status);
                const bool found = finalFound || controller.foundTarget();
                const std::wstring finalText = finalStatus.empty() ? status : finalStatus;
                const bool complete = finalComplete || controller.complete();
                postUpdate(command, finalText, lastMatches, selected, true, found,
                           complete, finalFailed && !found);
            }
            }
            winrt::uninit_apartment();
        } catch (const winrt::hresult_error& e) {
            // Wake the UI with no structured error; regular OCR lane reports init failures.
            (void)e;
        } catch (...) {
        }
    }
    void addTray(bool notify) {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = window_; data.uID = 1; data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        data.uCallbackMessage = TrayMessage;
        data.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
        const auto tip = L"Visual Find - " + options_.hotkey;
        wcsncpy_s(data.szTip,tip.c_str(),_TRUNCATE);
        if (notify) {
            data.uFlags |= NIF_INFO; data.dwInfoFlags = NIIF_INFO;
            wcscpy_s(data.szInfoTitle,L"Visual Find is ready");
            const auto info = L"Press " + options_.hotkey + L" to search the monitor under your cursor. Right-click this icon to exit.";
            wcsncpy_s(data.szInfo,info.c_str(),_TRUNCATE);
        }
        trayAdded_ = Shell_NotifyIconW(NIM_ADD,&data) != FALSE;
    }
    void trayMenu() {
        const HWND foreground = GetForegroundWindow();
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu,MF_STRING,TraySearchId,L"Search screen");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING,TrayExitId,L"Exit Visual Find");
        POINT point{}; GetCursorPos(&point);
        SetForegroundWindow(window_);
        const int selected = TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,
                                            point.x,point.y,0,window_,nullptr);
        DestroyMenu(menu);
        if (selected == TraySearchId) activateSearch(foreground);
        else if (selected == TrayExitId) exit();
    }
    void exit() {
        exiting_ = true; closeSession(false);
        if (hotkeyRegistered_) { UnregisterHotKey(window_,1); hotkeyRegistered_ = false; }
        if (trayAdded_) {
            NOTIFYICONDATAW data{sizeof(data)}; data.hWnd = window_; data.uID = 1;
            Shell_NotifyIconW(NIM_DELETE,&data); trayAdded_ = false;
        }
        PostQuitMessage(smokePassed_ ? 0 : 1);
    }
    void finishSmoke() {
        KillTimer(window_, 7); KillTimer(window_, 8);
        std::ofstream file(std::filesystem::path(options_.smokeOutput));
        file << "{\n  \"passed\": " << (smokePassed_ ? "true" : "false")
             << ",\n  \"sessions\": " << smokeSessions_ << ",\n  \"cached_searches\": " << smokeSearches_
             << ",\n  \"startup_ms\": " << startupMs_ << ",\n  \"search_ui_ms\": " << uiMs_
             << ",\n  \"capture_ms\": " << captureMs_ << ",\n  \"ocr_ms\": " << ocrMs_
             << ",\n  \"first_result_ms\": " << firstMs_ << ",\n  \"index_ms\": " << indexMs_ << ",\n  \"search_ms\": " << searchMs_
             << ",\n  \"overlay_ms\": " << overlayMs_ << ",\n  \"session_total_ms\": " << totalMs_
             << ",\n  \"failed_checks\": [";
        for (size_t i = 0; i < smokeFailures_.size(); ++i)
            file << (i ? ", " : "") << '"' << smokeFailures_[i] << '"';
        file << "]\n}\n";
        file.close(); exit();
    }
    void smoke() {
        ++smokeSessions_;
        const auto check = [this](bool condition, const char* label) {
            if (!condition) smokeFailures_.push_back(std::to_string(smokeSessions_) + ": " + label);
            smokePassed_ &= condition;
        };
        check(index_->find(L"capture exclusion marker").size() == 1, "underlying text captured behind search box");
        check(index_->find(L"Reading this monitor locally").empty(), "search UI excluded from capture");
        // Fixture text is supplied by the separate benchmark tool, never extracted into logs.
        SetWindowTextW(edit_,L"algorithm"); ++smokeSearches_;
        check(matches_.size() >= 2, "multiple cached matches");
        check(GetForegroundWindow() == window_, "search retains foreground");
        const auto first = selection_;
        SendMessageW(edit_,WM_KEYDOWN,VK_RETURN,0);
        check(!matches_.empty() && selection_ == (first+1) % matches_.size(), "Enter moves to next match");
        navigate(-1); check(selection_ == first, "previous match restores selection");
        for (const auto* text : {L"a",L"al",L"alg",L"algorithm",L"binary search",L"nothing-to-match-here"}) {
            SetWindowTextW(edit_,text); ++smokeSearches_;
        }
        check(matches_.empty(), "absent query returns zero matches");
        if (smokeSessions_ == 1) {
            SetWindowTextW(edit_,L"algorithm"); ++smokeSearches_;
            SendMessageW(edit_,WM_KEYDOWN,VK_F5,0);
        } else {
            const auto overlayWindow = overlay_->window();
            SendMessageW(edit_,WM_KEYDOWN,VK_ESCAPE,0);
            check(!IsWindowVisible(window_) && !IsWindowVisible(overlayWindow) && !index_, "Escape releases search and overlay");
            finishSmoke();
        }
    }
    LRESULT message(UINT message, WPARAM w, LPARAM l) {
        if (message == taskbarCreated_) { addTray(false); return 0; }
        if (message == activateMessage_) { activateSearch(); return 0; }
        switch (message) {
        case ScrollMessage: onScroll(); return 0;
        case FocusMessage: onForegroundChange(); return 0;
        case GeometryMessage: onGeometryChange(); return 0;
        case WM_HOTKEY: if (w == 1) activateSearch(); return 0;
        case CapturedMessage: {
            std::unique_ptr<Captured> captured(reinterpret_cast<Captured*>(l));
            if (session_.active() && session_.acceptsFrame(captured->revision)) {
                if (!SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */))
                    throw vf::winError("Cannot restore search bar in screenshots");
                overlay_->prepare(captured->coordinates);
                armChangeBaseline(captured->revision, captured->coordinates);
                if (options_.liveChanges && changeBaseline_)
                    SetTimer(window_, VisualSampleTimer, 700, nullptr);
                if (options_.hasVisualExample())
                    runVisualExample(captured->revision, captured->coordinates);
            }
            return 0;
        }
        case FinishedMessage: {
            std::unique_ptr<Finished> finished(reinterpret_cast<Finished*>(l));
            if (!session_.active() || !session_.acceptsFrame(finished->revision)) return 0;
            if (failed_) return 0;  // an error is on screen; F5 starts over
            if (!finished->error.empty()) {
                SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
                showError(finished->error); return 0;
            }
            if (finished->text) { exact_ = std::move(finished->exact); textFinal_ = true; }
            else {
                SetWindowDisplayAffinity(window_, 0 /* WDA_NONE */);
                ocrWords_ = std::move(finished->words); ocrFinal_ = finished->final; ocrArrived_ = true;
                captureMs_ = finished->captureMs; ocrMs_ = finished->ocrMs;
            }
            rebuild();
            return 0;
        }
        case DocumentMessage: {
            std::unique_ptr<DocumentRead> read(reinterpret_cast<DocumentRead*>(l));
            if (!session_.active() || !session_.acceptsFrame(read->revision)) return 0;
            applyDocumentResult(*read);
            return 0;
        }
        case RasterMessage: {
            std::unique_ptr<RasterUpdate> update(reinterpret_cast<RasterUpdate*>(l));
            onRasterUpdate(*update);
            return 0;
        }
        case RevealMessage: {
            std::unique_ptr<RevealReply> reply(reinterpret_cast<RevealReply*>(l));
            if (!session_.active() || !session_.acceptsFrame(reply->revision) ||
                !session_.navigationCurrent(reply->request) || !navigating_ ||
                reply->request != pendingMove_.request) return 0;
            navigating_ = false;
            ShowWindow(stop_, SW_HIDE);
            if (!reply->result.confirmed) {
                notice_ = reply->result.error.empty()
                    ? std::wstring(L"Could not reveal that occurrence; the current selection stays.")
                    : L"Could not reveal: " + reply->result.error +
                      L" The current selection stays.";
                setStatus(notice_ + L"\nEnter next   |   Shift+Enter previous   |   Esc close");
                return 0;
            }
            notice_.clear();
            if (!navigator_.commit(pendingMove_.index)) return 0;
            if (pendingMove_.index < documentHits_.size()) {
                documentRegions_.clear();
                if (!reply->result.regions.empty()) {
                    const auto hit = documentHits_[pendingMove_.index];
                    documentRegions_[hit.block] = reply->result.regions;
                }
                trackNavigatorSelection();
                const auto hit = documentHits_[pendingMove_.index];
                if (const auto* block = documentIndex_ ? documentIndex_->block(hit.block) : nullptr) {
                    const auto excerpt = vf::buildExcerpt(*block, hit, 30, 30);
                    preview_ = excerpt.text.empty() ? vf::selectionExcerpt(*block, hit, 20)
                                                    : excerpt.text;
                }
                recomputeMerged();
            }
            refreshPixels(true);
            return 0;
        }
        case WM_TIMER:
            if (w == 7) { KillTimer(window_,7); PostMessageW(window_,WM_HOTKEY,1,0); }
            else if (w == 8) { KillTimer(window_,8); smoke(); }
            else if (w == VisualSampleTimer) onVisualSample();
            else if (w == ScrollDebounceTimer || w == ScrollMaxTimer) refreshPixels(true);
            else if (w == 9) { KillTimer(window_,9); smokePassed_ = false; finishSmoke(); }
            return 0;
        case WM_COMMAND:
            if (LOWORD(w) == TrayExitId) exit();
            else if (LOWORD(w) == TraySearchId) activateSearch();
            else if (LOWORD(w) == SearchId && HIWORD(w) == EN_CHANGE) updateSearch();
            else if (HIWORD(w) == BN_CLICKED) {
                switch (LOWORD(w)) {
                case PreviousId: navigate(-1); break;
                case NextId: navigate(1); break;
                case RefreshId: refreshPixels(); break;
                case CloseId: closeSession(); break;
                case StopId: stopMovement(); break;
                }
            }
            return 0;
        case WM_ACTIVATE:
            if (session_.active()) PostMessageW(window_, FocusMessage, 0, 0);
            return 0;
        case WM_DISPLAYCHANGE: if (session_.active()) closeSession(); return 0;
        case WM_DPICHANGED: {
            const auto rect = reinterpret_cast<RECT*>(l);
            SetWindowPos(window_,nullptr,rect->left,rect->top,rect->right-rect->left,
                         rect->bottom-rect->top,SWP_NOZORDER|SWP_NOACTIVATE);
            session_.relayout();
            layout(HIWORD(w)); return 0;
        }
        case WM_CLOSE: closeSession(); return 0;
        case WM_QUERYENDSESSION: exit(); return TRUE;
        case TrayMessage:
            if (l == WM_RBUTTONUP || l == WM_CONTEXTMENU) trayMenu();
            else if (l == WM_LBUTTONDBLCLK) activateSearch();
            return 0;
        case WM_CTLCOLOREDIT:
            SetTextColor(reinterpret_cast<HDC>(w),RGB(24,34,52));
            SetBkColor(reinterpret_cast<HDC>(w),RGB(245,247,250));
            return reinterpret_cast<LRESULT>(editBrush_);
        case WM_CTLCOLORSTATIC:
            SetTextColor(reinterpret_cast<HDC>(w), reinterpret_cast<HWND>(l) == status_ ? RGB(92,102,119) : RGB(35,52,75));
            SetBkColor(reinterpret_cast<HDC>(w),RGB(255,255,255));
            return reinterpret_cast<LRESULT>(whiteBrush_);
        case WM_DRAWITEM: {
            const auto draw = reinterpret_cast<DRAWITEMSTRUCT*>(l);
            const bool pressed = draw->itemState & ODS_SELECTED;
            FillRect(draw->hDC,&draw->rcItem,pressed ? editBrush_ : whiteBrush_);
            SetTextColor(draw->hDC,RGB(57,77,106)); SetBkMode(draw->hDC,TRANSPARENT);
            SelectObject(draw->hDC,font_);
            wchar_t text[8]{}; GetWindowTextW(draw->hwndItem,text,8);
            auto rect = draw->rcItem;
            DrawTextW(draw->hDC,text,-1,&rect,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
            if (draw->itemState & ODS_FOCUS) DrawFocusRect(draw->hDC,&rect);
            return TRUE;
        }
        case WM_ERASEBKGND: {
            RECT rect{}; GetClientRect(window_,&rect); FillRect(reinterpret_cast<HDC>(w),&rect,whiteBrush_); return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{}; const HDC dc = BeginPaint(window_, &paint);
            RECT rect{}; GetClientRect(window_, &rect);
            SetDCBrushColor(dc, RGB(170,182,198));
            for (int offset : {-8,-1,6}) {
                RECT dot{rect.right/2+px(offset),px(5),rect.right/2+px(offset+3),px(8)};
                FillRect(dc, &dot, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            EndPaint(window_, &paint); return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(l) == HTCAPTION) { SetCursor(LoadCursorW(nullptr, IDC_SIZEALL)); return TRUE; }
            break;
        case WM_NCHITTEST: {
            auto result = DefWindowProcW(window_,message,w,l);
            if (result == HTCLIENT) {
                POINT point{GET_X_LPARAM(l),GET_Y_LPARAM(l)}; ScreenToClient(window_,&point);
                const HWND child = ChildWindowFromPointEx(window_, point, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
                if (child != edit_ && child != previous_ && child != next_ && child != refresh_ &&
                    child != close_ && child != stop_)
                    return HTCAPTION;
            }
            return result;
        }
        }
        return DefWindowProcW(window_,message,w,l);
    }
public:
    Application(HINSTANCE instance, Options options, vf::Clock::time_point launch)
        : instance_(instance), options_(std::move(options)), launch_(launch) {
        vf::enableDpiAwareness();
        INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_STANDARD_CLASSES}; InitCommonControlsEx(&controls);
        WNDCLASSW cls{};
        cls.hInstance = instance_; cls.lpfnWndProc = procedure;
        cls.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
        cls.hCursor = LoadCursorW(nullptr,IDC_ARROW); cls.hbrBackground = whiteBrush_;
        cls.lpszClassName = L"VisualFind.Search";
        if (!RegisterClassW(&cls)) throw vf::winError("Cannot register search window");
        if (!CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls.lpszClassName,L"Visual Find",
                              WS_POPUP,0,0,568,110,nullptr,nullptr,instance_,this))
            throw vf::winError("Cannot create search window");
        // Consume the launcher's initial show command while the window is idle.
        ShowWindow(window_,SW_HIDE);
        if (!SetWindowDisplayAffinity(window_,0x00000011))
            throw std::runtime_error("Capture exclusion is unavailable. Visual Find requires Windows 10 version 2004 or newer with desktop composition enabled.");
        SetWindowDisplayAffinity(window_,0 /* WDA_NONE */);
        edit_ = control(L"EDIT",L"",ES_AUTOHSCROLL|WS_TABSTOP,SearchId);
        SendMessageW(edit_,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Find text on screen"));
        SendMessageW(edit_,EM_SETLIMITTEXT,1024,0);
        count_ = control(L"STATIC",L"0 matches",SS_CENTER,0);
        status_ = control(L"STATIC",L"",SS_LEFT,0);
        previous_ = control(L"BUTTON",L"\u2191",BS_OWNERDRAW|WS_TABSTOP,PreviousId);
        next_ = control(L"BUTTON",L"\u2193",BS_OWNERDRAW|WS_TABSTOP,NextId);
        refresh_ = control(L"BUTTON",L"\u21BB",BS_OWNERDRAW|WS_TABSTOP,RefreshId);
        close_ = control(L"BUTTON",L"\u00D7",BS_OWNERDRAW|WS_TABSTOP,CloseId);
        stop_ = control(L"BUTTON",L"Stop",BS_OWNERDRAW|WS_TABSTOP,StopId);
        ShowWindow(stop_, SW_HIDE);
        layout(96);
        overlay_ = std::make_unique<vf::Overlay>();
        if (!RegisterHotKey(window_,1,options_.modifiers|MOD_NOREPEAT,options_.key))
            throw std::runtime_error("Hotkey is already in use. Restart with --hotkey Ctrl+Alt+F (or another combination).");
        hotkeyRegistered_ = true;
        addTray(options_.smokeOutput.empty() && !options_.quiet);
        worker_ = std::thread([this] { work(); });
        textWorker_ = std::thread([this] { textWork(); });
        rasterWorker_ = std::thread([this] { rasterWork(); });
        startupMs_ = vf::milliseconds(launch_);
        if (!options_.smokeOutput.empty()) {
            SetTimer(window_,7,100,nullptr); SetTimer(window_,9,15000,nullptr);
        }
    }
    ~Application() {
        exiting_ = true;
        stopFocusWatch(); stopGeometryWatch(); stopScrollWatch();
        session_.close(); token_ = session_.revision().session;
        rasterGeneration_.fetch_add(1);
        {
            std::lock_guard lock(mutex_);
            stopping_ = true; pending_.reset(); pendingText_.reset();
            pendingDocument_.reset(); pendingReveal_.reset(); pendingRaster_.reset();
        }
        condition_.notify_all(); textCondition_.notify_all(); frameCondition_.notify_all();
        textDone_.notify_all(); rasterCondition_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (textWorker_.joinable()) textWorker_.join();
        if (rasterWorker_.joinable()) rasterWorker_.join();
        MSG message{};
        while (PeekMessageW(&message,window_,CapturedMessage,RasterMessage,PM_REMOVE)) {
            if (message.message == CapturedMessage) delete reinterpret_cast<Captured*>(message.lParam);
            else if (message.message == FinishedMessage) delete reinterpret_cast<Finished*>(message.lParam);
            else if (message.message == DocumentMessage) delete reinterpret_cast<DocumentRead*>(message.lParam);
            else if (message.message == RevealMessage) delete reinterpret_cast<RevealReply*>(message.lParam);
            else if (message.message == RasterMessage) delete reinterpret_cast<RasterUpdate*>(message.lParam);
        }
        if (hotkeyRegistered_) UnregisterHotKey(window_,1);
        if (trayAdded_) {
            NOTIFYICONDATAW data{sizeof(data)}; data.hWnd = window_; data.uID = 1;
            Shell_NotifyIconW(NIM_DELETE,&data);
        }
        overlay_.reset();
        if (window_) DestroyWindow(window_);
        if (font_) DeleteObject(font_);
        if (smallFont_) DeleteObject(smallFont_);
        DeleteObject(whiteBrush_); DeleteObject(editBrush_);
    }
    int run() {
        MSG message{}; int result;
        while ((result = GetMessageW(&message,nullptr,0,0)) > 0) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
        return result < 0 ? 1 : int(message.wParam);
    }
};
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const auto start = vf::Clock::now();
    HANDLE mutex = CreateMutexW(nullptr,FALSE,L"Local\\VisualFind.Desktop.Instance");
    if (!mutex) { MessageBoxW(nullptr,L"Cannot create application instance.",L"Visual Find",MB_OK|MB_ICONERROR); return 1; }
    const bool existing = GetLastError() == ERROR_ALREADY_EXISTS;
    std::unique_ptr<void, decltype(&CloseHandle)> guard(mutex,CloseHandle);
    if (existing) {
        const HWND window = FindWindowW(L"VisualFind.Search",nullptr);
        if (window) {
            DWORD process{}; GetWindowThreadProcessId(window,&process); AllowSetForegroundWindow(process);
            PostMessageW(window,RegisterWindowMessageW(L"VisualFind.Activate"),0,0);
        }
        return 0;
    }
    try {
        Application application(instance,parseOptions(),start);
        return application.run();
    } catch (const winrt::hresult_error& e) {
        MessageBoxW(nullptr,e.message().c_str(),L"Visual Find",MB_OK|MB_ICONERROR);
    } catch (const std::exception& e) {
        MessageBoxW(nullptr,wide(e.what()).c_str(),L"Visual Find",MB_OK|MB_ICONERROR);
    }
    return 1;
}
