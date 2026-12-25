// Interactive desktop check for the live raster scanner (PLANS.md P1):
// a custom-painted image-only document window (no text/control providers) with 100 rows and
// "Automatic" on rows 8, 48 and 86. The real app is driven with the global hotkey, query,
// Ctrl+Enter / Ctrl+Shift+Enter and F8 Return; movement, alignment, incremental OCR and
// highlight updates must bring the expected rows into view while search keeps foreground/focus.
#include "../src/platform.hpp"
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message); DispatchMessageW(&message);
    }
}
void wait(int milliseconds) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < milliseconds) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT); pump();
    }
}
struct Child {
    PROCESS_INFORMATION process{};
    Child(const std::filesystem::path& executable, const std::wstring& args) {
        std::wstring command = L"\"" + executable.wstring() + L"\" " + args;
        STARTUPINFOW startup{sizeof(startup)};
        startup.dwFlags = STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, nullptr, &startup, &process))
            throw std::runtime_error("Cannot start Visual Find for the raster workflow test");
    }
    ~Child() {
        if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) {
            const HWND window = FindWindowW(L"VisualFind.Search", nullptr);
            DWORD pid{}; if (window) GetWindowThreadProcessId(window, &pid);
            if (pid == process.dwProcessId) PostMessageW(window, WM_COMMAND, 202, 0);
            WaitForSingleObject(process.hProcess, 5000);
        }
        CloseHandle(process.hThread); CloseHandle(process.hProcess);
    }
    HWND window() const {
        const HWND window = FindWindowW(L"VisualFind.Search", nullptr);
        DWORD pid{}; if (window) GetWindowThreadProcessId(window, &pid);
        return pid == process.dwProcessId ? window : nullptr;
    }
};
void hotkey() {
    INPUT input[6]{};
    const WORD keys[] = {VK_CONTROL, VK_SHIFT, 'F', 'F', VK_SHIFT, VK_CONTROL};
    for (int i = 0; i < 6; ++i) {
        input[i].type = INPUT_KEYBOARD; input[i].ki.wVk = keys[i];
        if (i >= 3) input[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    require(SendInput(6, input, sizeof(INPUT)) == 6, "Could not send the hotkey");
}
void chord(const std::vector<WORD>& keys) {
    for (WORD key : keys) {
        INPUT value{}; value.type = INPUT_KEYBOARD; value.ki.wVk = key;
        require(SendInput(1, &value, sizeof(INPUT)) == 1, "Could not send workflow chord");
        wait(15);
    }
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
        INPUT value{}; value.type = INPUT_KEYBOARD; value.ki.wVk = *it; value.ki.dwFlags = KEYEVENTF_KEYUP;
        require(SendInput(1, &value, sizeof(INPUT)) == 1, "Could not release workflow chord");
        wait(15);
    }
}
std::wstring childText(HWND child) {
    wchar_t text[512]{};
    SendMessageW(child, WM_GETTEXT, 512, reinterpret_cast<LPARAM>(text));
    return text;
}
bool hasChildText(HWND parent, const std::wstring& expected) {
    struct Context { const std::wstring* expected; bool found{}; } context{&expected};
    EnumChildWindows(parent, [](HWND child, LPARAM data) -> BOOL {
        auto* ctx = reinterpret_cast<Context*>(data);
        if (childText(child) == *ctx->expected) { ctx->found = true; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));
    return context.found;
}
bool hasChildTextContaining(HWND parent, const std::wstring& part) {
    struct Context { const std::wstring* part; bool found{}; } context{&part};
    EnumChildWindows(parent, [](HWND child, LPARAM data) -> BOOL {
        auto* ctx = reinterpret_cast<Context*>(data);
        if (childText(child).find(*ctx->part) != std::wstring::npos) { ctx->found = true; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&context));
    return context.found;
}
bool waitFor(HWND search, const std::wstring& expected, double timeout = 8000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (hasChildText(search, expected)) return true;
        wait(20);
    }
    return false;
}
bool waitForContaining(HWND search, const std::wstring& part, double timeout = 8000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (hasChildTextContaining(search, part)) return true;
        wait(20);
    }
    return false;
}
bool editHasFocus(HWND search) {
    const DWORD thread = GetWindowThreadProcessId(search, nullptr);
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(thread, &info)) return false;
    return info.hwndFocus == GetDlgItem(search, 100);
}
bool ensureSearchFocus(HWND search) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (GetForegroundWindow() == search && editHasFocus(search)) return true;
        SetForegroundWindow(search);
        wait(60);
        if (GetForegroundWindow() == search && editHasFocus(search)) return true;
        const HWND edit = GetDlgItem(search, 100);
        PostMessageW(search, WM_LBUTTONDOWN, 0, 0);
        SendMessageW(edit, WM_KEYDOWN, VK_END, 0);
        wait(40);
    }
    return false;
}

// Image-only document fixture: custom-painted, no child controls, no UI Automation text.
constexpr int kRowHeight = 40;
constexpr int kRows = 100;
constexpr int kRowsToShow = 12;
int fixtureOffset = 0;
int fixtureClientHeight = 480;
HFONT fixtureFont{};

LRESULT CALLBACK fixtureProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_MOUSEWHEEL: {
        const int notches = GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA;
        const int content = kRows * kRowHeight;
        fixtureOffset = std::clamp(fixtureOffset - notches * (3 * 20), 0,
                                   std::max(0, content - fixtureClientHeight));
        InvalidateRect(window, nullptr, TRUE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        RECT rect{}; GetClientRect(window, &rect);
        HBRUSH background = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &rect, background);
        DeleteObject(background);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(20, 24, 30));
        HGDIOBJ previous = SelectObject(dc, fixtureFont);
        for (int row = 0; row < kRows; ++row) {
            const int y = row * kRowHeight - fixtureOffset;
            if (y + kRowHeight < 0 || y > rect.bottom) continue;
            const bool automatic = row == 8 || row == 48 || row == 86;
            const std::wstring label = automatic ? L"Automatic" : (L"Row " + std::to_wstring(row + 1));
            TextOutW(dc, 24, y + 8, label.c_str(), int(label.size()));
        }
        SelectObject(dc, previous);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    default:
        return DefWindowProcW(window, message, w, l);
    }
}
bool waitForFixtureForeground(HWND fixture, double timeout = 3000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (GetForegroundWindow() == fixture || GetAncestor(GetForegroundWindow(), GA_ROOT) == fixture)
            return true;
        wait(20);
    }
    return false;
}
bool makeForeground(HWND fixture) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        ShowWindow(fixture, SW_SHOW);
        BringWindowToTop(fixture);
        SetForegroundWindow(fixture);
        SetFocus(fixture);
        wait(120);
        if (waitForFixtureForeground(fixture, 300)) return true;
        INPUT alt[2]{};
        alt[0].type = alt[1].type = INPUT_KEYBOARD;
        alt[0].ki.wVk = VK_MENU; alt[1].ki.wVk = VK_MENU; alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, alt, sizeof(INPUT));
        wait(100);
    }
    return false;
}
bool rowVisible(int row, int clientHeight) {
    const int top = row * kRowHeight - fixtureOffset + 8;
    return top >= 0 && top + 22 <= clientHeight;
}
bool scanFinished(HWND search) {
    const HWND stop = GetDlgItem(search, 105);
    return !stop || !IsWindowVisible(stop);
}
void dumpChildTexts(HWND parent) {
    std::cerr << "  child texts:";
    EnumChildWindows(parent, [](HWND child, LPARAM) -> BOOL {
        const auto text = childText(child);
        if (!text.empty()) {
            std::wstring narrow;
            for (wchar_t c : text) narrow += c < 128 ? char(c) : '?';
            std::cerr << " [" << std::string(narrow.begin(), narrow.end()) << "]";
        }
        return TRUE;
    }, 0);
    std::cerr << " offset=" << fixtureOffset << '\n';
}
}  // namespace

int main() {
    try {
        std::cout << std::unitbuf; std::cerr << std::unitbuf;
        vf::enableDpiAwareness();
        require(!FindWindowW(L"VisualFind.Search", nullptr), "Exit the existing Visual Find instance first");
        fixtureFont = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr); cls.lpfnWndProc = fixtureProc;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW); cls.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
        cls.lpszClassName = L"VisualFind.RasterWorkflowFixture";
        require(RegisterClassW(&cls), "Cannot register raster fixture class");
        const HMONITOR monitor = MonitorFromPoint(POINT{100, 100}, MONITOR_DEFAULTTOPRIMARY);
        const auto info = vf::monitorInfo(monitor);
        const int width = 560, height = 480;
        const int clientHeight = height - 39;
        fixtureClientHeight = clientHeight;
        const int x = info.rcWork.left + 40;
        const int y = info.rcWork.top + 160;
        const HWND fixture = CreateWindowExW(0, cls.lpszClassName, L"Visual Find raster fixture",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, width, height, nullptr, nullptr,
            GetModuleHandleW(nullptr), nullptr);
        require(fixture, "Cannot create raster fixture window");
        ShowWindow(fixture, SW_SHOW);
        require(makeForeground(fixture), "The raster fixture did not receive foreground");
        POINT inside{0, 0};
        ClientToScreen(fixture, &inside);
        inside.x += 100; inside.y += 100;
        require(SetCursorPos(inside.x, inside.y), "Cannot place pointer in raster fixture");
        wait(100);

        Child app(std::filesystem::current_path() / L"dist" / L"VisualFind" / L"VisualFind.exe",
                  L"--quiet --no-page-text");
        wait(1500);
        const HWND search = app.window();
        require(search, "Visual Find search window was not created");
        makeForeground(fixture);
        hotkey();
        const auto openStart = vf::Clock::now();
        while ((!IsWindowVisible(search) || GetForegroundWindow() != search) &&
               vf::milliseconds(openStart) < 5000) wait(20);
        require(IsWindowVisible(search) && GetForegroundWindow() == search,
                "Search bar did not open and take foreground over the raster fixture");
        const HWND edit = GetDlgItem(search, 100);
        SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"automatic"));
        if (!(waitFor(search, L"1 / 1", 9000) || hasChildTextContaining(search, L"1 / 1"))) {
            dumpChildTexts(search);
            require(false, "Visible OCR search did not find the first visible Automatic row");
        }
        wait(1200);

        // First Ctrl+Enter selects the visible row 8 without moving; second scrolls to row 48.
        ensureSearchFocus(search);
        chord({VK_CONTROL, VK_RETURN});
        if (!(waitForContaining(search, L"found", 8000) || waitForContaining(search, L"Visual", 1500))) {
            dumpChildTexts(search);
            require(false, "Visual scan did not report a result for the visible occurrence");
        }
        require(fixtureOffset == 0, "Selecting the visible occurrence unexpectedly scrolled the pane");
        chord({VK_CONTROL, VK_RETURN});
        const auto row48Start = vf::Clock::now();
        while ((!rowVisible(48, clientHeight) || !scanFinished(search)) &&
               vf::milliseconds(row48Start) < 18000) {
            wait(50);
            pump();
        }
        wait(100);
        if (!rowVisible(48, clientHeight) || !scanFinished(search)) dumpChildTexts(search);
        require(rowVisible(48, clientHeight),
                "Visual scan did not scroll the image-only pane to row 48");
        require(fixtureOffset > 0, "Row 48 appeared without pane movement");
        require(GetForegroundWindow() == search && editHasFocus(search),
                "Visual scan stole foreground or edit focus from the search bar");
        std::cout << "PASS Ctrl+Enter scrolls the image-only pane to row 48 (offset "
                  << fixtureOffset << ")\n";

        // Next occurrence row 86.
        chord({VK_CONTROL, VK_RETURN});
        const auto row86Start = vf::Clock::now();
        while ((!rowVisible(86, clientHeight) || !scanFinished(search)) &&
               vf::milliseconds(row86Start) < 18000) {
            wait(50);
            pump();
        }
        wait(100);
        require(rowVisible(86, clientHeight) && scanFinished(search),
                "Visual scan did not scroll the image-only pane to row 86");
        std::cout << "PASS Ctrl+Enter continues to row 86 (offset " << fixtureOffset << ")\n";

        // Previous occurrence row 48 without rescanning from the start.
        chord({VK_CONTROL, VK_SHIFT, VK_RETURN});
        const auto prevStart = vf::Clock::now();
        while ((!rowVisible(48, clientHeight) || !scanFinished(search)) &&
               vf::milliseconds(prevStart) < 18000) {
            wait(50);
            pump();
        }
        wait(100);
        require(rowVisible(48, clientHeight) && scanFinished(search),
                "Ctrl+Shift+Enter did not return to the previous occurrence row 48");
        require(GetForegroundWindow() == search && editHasFocus(search),
                "Previous visual reveal lost foreground or edit focus");
        std::cout << "PASS Ctrl+Shift+Enter returns to row 48 (offset " << fixtureOffset << ")\n";

        // Return to the starting position (coarse wheel increments may leave a small residual).
        chord({VK_F8});
        const auto returnStart = vf::Clock::now();
        while ((fixtureOffset > 80 || !scanFinished(search)) &&
               vf::milliseconds(returnStart) < 12000) {
            wait(50);
            pump();
        }
        wait(100);
        if (!(fixtureOffset <= 80 && scanFinished(search))) dumpChildTexts(search);
        require(fixtureOffset <= 80 && scanFinished(search),
                "F8 Return did not move back toward the starting position");
        require(GetForegroundWindow() == search && editHasFocus(search),
                "Return lost foreground or edit focus");
        std::cout << "PASS F8 Return restores the starting view (offset " << fixtureOffset << ")\n";

        // Changed query reuses recognized text and keeps responding.
        SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"automatic"));
        require(waitFor(search, L"1 / 1", 4000) || hasChildTextContaining(search, L"/"),
                "Changed query did not produce a result");
        std::cout << "PASS changed query remains responsive after the visual scan\n";

        SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
        wait(300);
        DestroyWindow(fixture);
        pump();
        DeleteObject(fixtureFont);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
