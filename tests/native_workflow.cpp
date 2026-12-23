// Interactive desktop check for the native TextPattern reader wired into Visual Find.
// Creates a 100-row Notepad fixture with three identical "Automatic" labels (rows 8, 48, 86),
// drives the real app with hotkey/query/Enter/Shift+Enter, and verifies that each navigation
// scrolls the expected row into view while the search bar keeps foreground and edit focus.
#include "../src/native_reader.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void wait(int milliseconds) { Sleep(DWORD(milliseconds)); }

struct Child {
    PROCESS_INFORMATION process{};
    Child(const std::filesystem::path& executable, const std::wstring& args) {
        std::wstring command = L"\"" + executable.wstring() + L"\" " + args;
        STARTUPINFOW startup{sizeof(startup)};
        startup.dwFlags = STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, nullptr, &startup, &process))
            throw std::runtime_error("Cannot start Visual Find for the native workflow test");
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
    DWORD code() const { DWORD result{}; GetExitCodeProcess(process.hProcess, &result); return result; }
};

void clickAt(int x, int y) {
    POINT original{}; GetCursorPos(&original);
    require(SetCursorPos(x, y), "Cannot position fixture click");
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_MOUSE;
    input[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    input[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    require(SendInput(2, input, sizeof(INPUT)) == 2, "Cannot click fixture");
    wait(80);
    SetCursorPos(original.x, original.y);
}
void hotkey() {
    INPUT input[6]{};
    const WORD keys[] = {VK_CONTROL, VK_SHIFT, 'F', 'F', VK_SHIFT, VK_CONTROL};
    for (int i = 0; i < 6; ++i) {
        input[i].type = INPUT_KEYBOARD; input[i].ki.wVk = keys[i];
        if (i >= 3) input[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    require(SendInput(6, input, sizeof(INPUT)) == 6, "Could not send the hotkey");
}
void shiftEnter() {
    INPUT input[4]{};
    input[0].type = input[1].type = input[2].type = input[3].type = INPUT_KEYBOARD;
    input[0].ki.wVk = VK_SHIFT;
    input[1].ki.wVk = VK_RETURN;
    input[2].ki.wVk = VK_RETURN; input[2].ki.dwFlags = KEYEVENTF_KEYUP;
    input[3].ki.wVk = VK_SHIFT; input[3].ki.dwFlags = KEYEVENTF_KEYUP;
    require(SendInput(4, input, sizeof(INPUT)) == 4, "Could not send Shift+Enter");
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
bool waitForCount(HWND search, const std::wstring& expected, double timeout = 6000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (hasChildText(search, expected)) return true;
        wait(20);
    }
    return false;
}
bool waitOverlayVisible(bool visible = true, double timeout = 5000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)) == visible) return true;
        wait(20);
    }
    return IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)) == visible;
}
HWND windowForProcess(DWORD pid, const std::wstring& titleContains) {
    struct Search { DWORD pid; const std::wstring* title; HWND found{}; } search{pid, &titleContains};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto* s = reinterpret_cast<Search*>(data);
        if (!IsWindowVisible(window)) return TRUE;
        DWORD process{}; GetWindowThreadProcessId(window, &process);
        wchar_t title[512]{}; GetWindowTextW(window, title, 512);
        if ((process == s->pid || s->pid == 0) && std::wstring(title).find(*s->title) != std::wstring::npos) {
            s->found = window; return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}
HWND waitWindow(DWORD pid, const std::wstring& titleContains, double timeout = 8000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (const HWND window = windowForProcess(pid, titleContains)) return window;
        wait(50);
    }
    return nullptr;
}
bool editHasFocus(HWND search) {
    const DWORD thread = GetWindowThreadProcessId(search, nullptr);
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(thread, &info)) return false;
    return info.hwndFocus == GetDlgItem(search, 100);
}

// Independent TextPattern probe used by the test to check the live Notepad geometry.
class LiveTextProbe {
    vf::detail::Com<IUIAutomation> automation_;
    vf::detail::Com<IUIAutomationTextRange> document_;
    std::wstring text_;
    std::size_t totalUnits_{};
    HWND target_{};

    static std::size_t unitOffset(const std::wstring& text, std::size_t end) {
        std::size_t units{};
        for (std::size_t i = 0; i < end && i < text.size(); ++i)
            if (!(text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n')) ++units;
        return units;
    }
public:
    bool attach(HWND target) {
        target_ = target;
        automation_.attach(nullptr); document_.attach(nullptr); text_.clear(); totalUnits_ = 0;
        static const GUID automation8 = {0xe22ad333, 0xb25f, 0x460c,
                                         {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
        if (FAILED(CoCreateInstance(automation8, nullptr, CLSCTX_INPROC_SERVER,
                                    __uuidof(IUIAutomation), reinterpret_cast<void**>(automation_.put()))) ||
            !automation_) return false;
        vf::detail::Com<IUIAutomationElement> root;
        if (FAILED(automation_->ElementFromHandle(target, root.put())) || !root) return false;
        vf::detail::Com<IUIAutomationCondition> any;
        if (FAILED(automation_->CreateTrueCondition(any.put())) || !any) return false;
        vf::detail::Com<IUIAutomationElementArray> found;
        if (FAILED(root->FindAll(TreeScope_Descendants, any.get(), found.put())) || !found) return false;
        int count{}; found->get_Length(&count);
        for (int i = 0; i < count && i < 4000 && !document_; ++i) {
            vf::detail::Com<IUIAutomationElement> item;
            if (FAILED(found->GetElement(i, item.put())) || !item) continue;
            CONTROLTYPEID type{};
            if (FAILED(item->get_CurrentControlType(&type)) || type != UIA_DocumentControlTypeId) continue;
            vf::detail::Com<IUIAutomationTextPattern> pattern;
            if (FAILED(item->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                                 reinterpret_cast<void**>(pattern.put()))) || !pattern) continue;
            vf::detail::Com<IUIAutomationTextRange> range;
            if (FAILED(pattern->get_DocumentRange(range.put())) || !range) continue;
            BSTR value{};
            if (FAILED(range->GetText(-1, &value)) || !value) continue;
            text_.assign(value, SysStringLen(value));
            SysFreeString(value);
            document_.attach(range.detach());
        }
        if (!document_) return false;
        totalUnits_ = unitOffset(text_, text_.size());
        return true;
    }
    struct RectResult { bool visible{}; RECT rect{}; RECT window{}; bool insideWindow{}; bool uncovered{}; };
    RectResult occurrenceRect(int occurrence, const std::wstring& needle) {
        RectResult result;
        std::size_t pos = 0;
        for (int i = 0; i <= occurrence; ++i) {
            pos = text_.find(needle, pos);
            if (pos == std::wstring::npos) return result;
            if (i < occurrence) pos += needle.size();
        }
        const std::size_t start = pos, end = pos + needle.size();
        const std::size_t unitStart = unitOffset(text_, start), unitEnd = unitOffset(text_, end);
        vf::detail::Com<IUIAutomationTextRange> range;
        if (FAILED(document_->Clone(range.put())) || !range) return result;
        int movedStart{}, movedEnd{};
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character,
                                             LONG(unitStart), &movedStart)) || movedStart != int(unitStart)) return result;
        const long endMove = -long(totalUnits_ - unitEnd);
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character,
                                             endMove, &movedEnd)) || movedEnd != endMove) return result;
        BSTR value{};
        if (FAILED(range->GetText(-1, &value)) || !value) return result;
        const bool same = vf::normalize(std::wstring(value, SysStringLen(value))) == vf::normalize(needle);
        SysFreeString(value);
        if (!same) return result;
        SAFEARRAY* array{};
        if (FAILED(range->GetBoundingRectangles(&array)) || !array) return result;
        VARTYPE type{}; SafeArrayGetVartype(array, &type);
        long lower{}, upper{};
        SafeArrayGetLBound(array, 1, &lower); SafeArrayGetUBound(array, 1, &upper);
        const long count = upper - lower + 1;
        RECT found{};
        bool have{};
        if (type == VT_R8 && count >= 4) {
            double* values{};
            if (SUCCEEDED(SafeArrayAccessData(array, reinterpret_cast<void**>(&values)))) {
                for (long i = 0; i + 3 < count; i += 4) {
                    const double x = values[i], y = values[i + 1],
                                 w = values[i + 2], h = values[i + 3];
                    if (w > 0 && h > 0) {
                        found = {LONG(x), LONG(y), LONG(x + w), LONG(y + h)};
                        have = true;
                        break;
                    }
                }
                SafeArrayUnaccessData(array);
            }
        }
        SafeArrayDestroy(array);
        if (!have) return result;
        RECT window{}; GetWindowRect(target_, &window);
        MONITORINFO monitor = vf::monitorInfo(MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST));
        result.window = window; result.rect = found;
        result.insideWindow = found.left >= window.left && found.top >= window.top &&
                              found.right <= window.right && found.bottom <= window.bottom &&
                              found.left >= monitor.rcMonitor.left && found.top >= monitor.rcMonitor.top &&
                              found.right <= monitor.rcMonitor.right && found.bottom <= monitor.rcMonitor.bottom;
        const HWND at = WindowFromPoint(POINT{(found.left + found.right) / 2, (found.top + found.bottom) / 2});
        result.uncovered = at && GetAncestor(at, GA_ROOT) == GetAncestor(target_, GA_ROOT);
        result.visible = result.insideWindow && result.uncovered;
        return result;
    }
};
}  // namespace

int main() {
    try {
        std::cout << std::unitbuf; std::cerr << std::unitbuf;
        vf::enableDpiAwareness();
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK, "COM initialization failed");
        require(!FindWindowW(L"VisualFind.Search", nullptr), "Exit the existing Visual Find instance first");

        const auto root = std::filesystem::current_path();
        const auto fixturePath = root / L"build" / L"native-fixture.txt";
        {
            std::string content;
            for (int row = 1; row <= 100; ++row) {
                if (row == 8 || row == 48 || row == 86) content += "Automatic";
                else content += "Setting row " + std::to_string(row);
                content += "\r\n";
            }
            std::ofstream file(fixturePath, std::ios::binary | std::ios::trunc);
            file.write(content.data(), std::streamsize(content.size()));
            require(file.good(), "Cannot write the native reader fixture");
        }

        STARTUPINFOW noteStartup{sizeof(noteStartup)};
        PROCESS_INFORMATION note{};
        std::wstring noteCommand = L"notepad.exe \"" + fixturePath.wstring() + L"\"";
        require(CreateProcessW(nullptr, noteCommand.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                               &noteStartup, &note), "Cannot start Notepad fixture");
        struct ProcessGuard { PROCESS_INFORMATION& process; ~ProcessGuard() {
            if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 3000);
            CloseHandle(process.hThread); CloseHandle(process.hProcess);
        } } noteGuard{note};

        const HWND notepad = waitWindow(note.dwProcessId, L"native-fixture");
        if (!notepad) { TerminateProcess(note.hProcess, 1); throw std::runtime_error("Notepad fixture window did not appear"); }
        ShowWindow(notepad, SW_SHOW);
        SetWindowPos(notepad, HWND_TOP, 40, 80, 1180, 900, SWP_SHOWWINDOW);
        wait(300);
        RECT noteRect{}; GetWindowRect(notepad, &noteRect);
        clickAt(noteRect.left + 200, noteRect.top + 250);
        wait(200);
        require(GetForegroundWindow() == notepad || GetAncestor(GetForegroundWindow(), GA_ROOT) == notepad,
                "Notepad fixture did not receive foreground");

        LiveTextProbe probe;
        require(probe.attach(notepad), "Cannot attach to Notepad TextPattern for verification");
        const auto initial = probe.occurrenceRect(0, L"Automatic");
        if (!initial.visible)
            std::cout << "diag initial: rect=" << initial.rect.left << "," << initial.rect.top << "-"
                      << initial.rect.right << "," << initial.rect.bottom << " window=" << initial.window.left
                      << "," << initial.window.top << "-" << initial.window.right << "," << initial.window.bottom
                      << " inside=" << initial.insideWindow << " uncovered=" << initial.uncovered << '\n';
        require(initial.visible, "The first Automatic row should start visible");
        require(!probe.occurrenceRect(1, L"Automatic").visible &&
                !probe.occurrenceRect(2, L"Automatic").visible,
                "The second and third Automatic rows should start off-screen");
        std::cout << "PASS 100-row Notepad fixture starts with only row 8 visible\n";

        Child app(root / L"dist" / L"VisualFind" / L"VisualFind.exe", L"--quiet");
        require(WaitForInputIdle(app.process.hProcess, 10000) == 0, "App did not become input-ready");
        const HWND search = app.window();
        require(search, "Visual Find search window is missing");
        SetForegroundWindow(notepad); wait(150);
        hotkey();
        {
            const auto start = vf::Clock::now();
            while ((!IsWindowVisible(search) || GetForegroundWindow() != search) && vf::milliseconds(start) < 5000)
                wait(20);
        }
        require(IsWindowVisible(search) && GetForegroundWindow() == search,
                "Search bar did not open and take foreground over Notepad");
        const HWND edit = GetDlgItem(search, 100);
        SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"automatic"));
        require(waitForCount(search, L"1 / 3"), "Document search did not report 1 / 3 occurrences");
        require(waitOverlayVisible(), "Highlights did not appear for the initial occurrence");
        require(editHasFocus(search), "Search edit lost focus after opening");
        require(GetForegroundWindow() == search, "Search bar lost foreground while typing");
        require(probe.occurrenceRect(0, L"Automatic").visible,
                "Initial selection row should still be visible");
        std::cout << "PASS query reports 1 / 3 with row 8 visible and search bar focused\n";

        const auto checkAfter = [&](const std::wstring& count, int occurrence, const char* label) {
            require(waitForCount(search, count), label);
            require(IsWindowVisible(search), "Search bar hid during reveal");
            require(GetForegroundWindow() == search, "Reveal stole foreground from the search bar");
            require(editHasFocus(search), "Reveal moved focus away from the query field");
            require(waitOverlayVisible(), "Highlights did not return after reveal");
            const auto wanted = probe.occurrenceRect(occurrence, L"Automatic");
            require(wanted.visible, "Expected occurrence is not visible with current bounds");
            for (int other = 0; other < 3; ++other)
                if (other != occurrence)
                    require(!probe.occurrenceRect(other, L"Automatic").visible,
                            "Another occurrence should be off-screen at this scroll position");
        };

        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        checkAfter(L"2 / 3", 1, "Enter did not reveal occurrence 2 / 3");
        std::cout << "PASS Enter reveals row 48; bounds visible, foreground and edit focus kept\n";

        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        checkAfter(L"3 / 3", 2, "Second Enter did not reveal occurrence 3 / 3");
        std::cout << "PASS second Enter reveals row 86; bounds visible, foreground and edit focus kept\n";

        shiftEnter();
        checkAfter(L"2 / 3", 1, "Shift+Enter did not return to occurrence 2 / 3");
        std::cout << "PASS Shift+Enter returns to row 48\n";

        shiftEnter();
        checkAfter(L"1 / 3", 0, "Second Shift+Enter did not return to occurrence 1 / 3");
        std::cout << "PASS second Shift+Enter returns to row 8\n";

        // Wrap forward from the first occurrence after confirming complete coverage.
        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        require(waitForCount(search, L"2 / 3"), "Wrapping forward from row 8 did not reach row 48");
        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        require(waitForCount(search, L"3 / 3"), "Forward move did not reach row 86");
        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        checkAfter(L"1 / 3", 0, "Forward wrap from row 86 did not reach row 8");
        std::cout << "PASS forward wrap reaches row 8 with row bounds verified\n";

        SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
        wait(120);
        require(!IsWindowVisible(search), "Escape did not close the native workflow session");
        require(!IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)), "Escape did not hide highlights");
        PostMessageW(search, WM_COMMAND, 202, 0);
        require(WaitForSingleObject(app.process.hProcess, 5000) == WAIT_OBJECT_0, "App did not exit");
        require(app.code() == 0, "App exited with a failure code");
        std::filesystem::remove(fixturePath);
        std::cout << "All native workflow checks passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
