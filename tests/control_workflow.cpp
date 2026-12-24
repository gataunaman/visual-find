// Interactive desktop check for named-control navigation (first milestone):
// a long settings-like panel (left navigation pane + scrolling ListView of 100 rows) with three
// identical "Automatic" labels on rows 8, 48 and 86. The real app is driven with hotkey, query,
// Enter and Shift+Enter; each reveal must bring the expected row into view, keep foreground/edit
// focus, leave the left navigation pane still, and keep highlights current.
#include "../src/native_reader.hpp"
#include <commctrl.h>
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
            throw std::runtime_error("Cannot start Visual Find for the control workflow test");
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
    wait(100);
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
bool waitForCount(HWND search, const std::wstring& expected, double timeout = 8000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (hasChildText(search, expected)) return true;
        wait(20);
    }
    return false;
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
bool waitOverlayVisible(bool visible = true, double timeout = 6000) {
    const auto start = vf::Clock::now();
    while (vf::milliseconds(start) < timeout) {
        if (IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)) == visible) return true;
        wait(20);
    }
    return IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)) == visible;
}
bool editHasFocus(HWND search) {
    const DWORD thread = GetWindowThreadProcessId(search, nullptr);
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(thread, &info)) return false;
    return info.hwndFocus == GetDlgItem(search, 100);
}

LRESULT CALLBACK fixtureProc(HWND w, UINT m, WPARAM p, LPARAM l) {
    return DefWindowProcW(w, m, p, l);
}

// Independent UIA probe for the fixture's ListView items (not using the app's reader code).
class ControlProbe {
    vf::detail::Com<IUIAutomation> automation_;
    HWND target_{};
    std::vector<IUIAutomationElement*> items_;
public:
    ~ControlProbe() { for (auto* item : items_) if (item) item->Release(); }
    bool attach(HWND target) {
        target_ = target;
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
        for (int i = 0; i < count && i < 6000; ++i) {
            vf::detail::Com<IUIAutomationElement> item;
            if (FAILED(found->GetElement(i, item.put())) || !item) continue;
            CONTROLTYPEID type{};
            if (FAILED(item->get_CurrentControlType(&type)) || type != UIA_ListItemControlTypeId) continue;
            BSTR name{};
            if (FAILED(item->get_CurrentName(&name)) || !name) { if (name) SysFreeString(name); continue; }
            const bool automatic = std::wstring(name, SysStringLen(name)) == L"Automatic";
            SysFreeString(name);
            if (automatic) items_.push_back(item.detach());
        }
        return items_.size() == 3;
    }
    struct RowState { bool visible{}; RECT rect{}; bool insideWindow{}; bool uncovered{}; };
    RowState row(int occurrence) const {
        RowState state;
        if (occurrence < 0 || std::size_t(occurrence) >= items_.size()) return state;
        IUIAutomationElement* item = items_[static_cast<std::size_t>(occurrence)];
        BOOL offscreen{}; item->get_CurrentIsOffscreen(&offscreen);
        RECT rect{}; item->get_CurrentBoundingRectangle(&rect);
        if (offscreen || rect.right <= rect.left || rect.bottom <= rect.top) return state;
        RECT window{}; GetWindowRect(target_, &window);
        MONITORINFO monitor = vf::monitorInfo(MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST));
        state.rect = rect;
        state.insideWindow = rect.left >= window.left && rect.top >= window.top &&
                             rect.right <= window.right && rect.bottom <= window.bottom &&
                             rect.left >= monitor.rcWork.left && rect.top >= monitor.rcWork.top &&
                             rect.right <= monitor.rcWork.right && rect.bottom <= monitor.rcWork.bottom;
        const HWND at = WindowFromPoint(POINT{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2});
        state.uncovered = at && GetAncestor(at, GA_ROOT) == target_;
        state.visible = state.insideWindow && state.uncovered;
        return state;
    }
};
}  // namespace

int main() {
    try {
        std::cout << std::unitbuf; std::cerr << std::unitbuf;
        vf::enableDpiAwareness();
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK, "COM initialization failed");
        require(!FindWindowW(L"VisualFind.Search", nullptr), "Exit the existing Visual Find instance first");
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSW cls{}; cls.hInstance = GetModuleHandleW(nullptr); cls.lpfnWndProc = fixtureProc;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW); cls.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        cls.lpszClassName = L"VisualFind.ControlWorkflowFixture";
        require(RegisterClassW(&cls), "Cannot register the fixture window class");
        const RECT work = vf::monitorInfo(vf::cursorMonitor()).rcWork;
        const int width = std::min(1000, int(work.right - work.left) - 80);
        const int height = std::min(680, int(work.bottom - work.top) - 80);
        const int left = work.left + 40, top = work.top + 40;
        const HWND fixture = CreateWindowExW(0, cls.lpszClassName, L"Visual Find settings fixture",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, left, top, width, height,
            nullptr, nullptr, cls.hInstance, nullptr);
        require(fixture, "Cannot create the fixture window");
        SetWindowPos(fixture, HWND_TOPMOST, left, top, width, height, SWP_SHOWWINDOW);
        RECT client{}; GetClientRect(fixture, &client);
        const HWND nav = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LBS_NOTIFY,
            10, 10, 190, client.bottom - 20, fixture, reinterpret_cast<HMENU>(101), cls.hInstance, nullptr);
        for (const wchar_t* item : {L"General", L"System", L"Display", L"Sound", L"Notifications"})
            SendMessageW(nav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        const HWND list = CreateWindowExW(0, WC_LISTVIEW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            210, 10, client.right - 220, client.bottom - 20, fixture,
            reinterpret_cast<HMENU>(102), cls.hInstance, nullptr);
        require(nav && list, "Cannot create the fixture controls");
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
        LVCOLUMNW column{}; column.mask = LVCF_TEXT | LVCF_WIDTH; column.cx = client.right - 250;
        column.pszText = const_cast<LPWSTR>(L"Setting");
        ListView_InsertColumn(list, 0, &column);
        for (int row = 1; row <= 100; ++row) {
            const std::wstring text = (row == 8 || row == 48 || row == 86)
                ? L"Automatic" : (L"Setting row " + std::to_wstring(row));
            LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = row - 1;
            item.pszText = const_cast<LPWSTR>(text.c_str());
            ListView_InsertItem(list, &item);
        }
        ListView_EnsureVisible(list, 0, FALSE);
        ShowWindow(fixture, SW_SHOW); UpdateWindow(fixture);
        wait(250);
        SetForegroundWindow(fixture);
        clickAt(left + 400, top + 180);
        wait(200);
        require(GetForegroundWindow() == fixture || GetAncestor(GetForegroundWindow(), GA_ROOT) == fixture,
                "The settings fixture did not receive foreground");
        const int navTopBefore = int(SendMessageW(nav, LB_GETTOPINDEX, 0, 0));
        const int navSelBefore = int(SendMessageW(nav, LB_GETCURSEL, 0, 0));

        ControlProbe probe;
        require(probe.attach(fixture), "Independent probe could not find the three ListView labels");
        require(probe.row(0).visible, "Row 8 (first Automatic) should start visible");
        require(!probe.row(1).visible && !probe.row(2).visible,
                "Rows 48 and 86 should start off-screen");
        std::cout << "PASS 100-row settings fixture starts with only row 8 visible\n";

        Child app(std::filesystem::current_path() / L"dist" / L"VisualFind" / L"VisualFind.exe", L"--quiet");
        require(WaitForInputIdle(app.process.hProcess, 10000) == 0, "App did not become input-ready");
        const HWND search = app.window();
        require(search, "Visual Find search window is missing");
        clickAt(left + 400, top + 180);
        wait(150);
        require(GetForegroundWindow() == fixture || GetAncestor(GetForegroundWindow(), GA_ROOT) == fixture,
                "The settings fixture did not regain foreground before the hotkey");
        hotkey();
        {
            const auto start = vf::Clock::now();
            while ((!IsWindowVisible(search) || GetForegroundWindow() != search) &&
                   vf::milliseconds(start) < 5000) wait(20);
        }
        require(IsWindowVisible(search) && GetForegroundWindow() == search,
                "Search bar did not open and take foreground over the settings panel");
        const HWND edit = GetDlgItem(search, 100);
        SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"automatic"));
        if (!waitForCount(search, L"1 / 3")) {
            std::wcout << L"Timed out waiting for 1 / 3. Search window texts:\n";
            EnumChildWindows(search, [](HWND child, LPARAM) -> BOOL {
                std::wcout << L"  [" << childText(child) << L"]\n";
                return TRUE;
            }, 0);
        }
        require(waitForCount(search, L"1 / 3"), "Control search did not report 1 / 3 occurrences");
        require(waitOverlayVisible(), "Highlights did not appear for the visible control");
        require(editHasFocus(search), "Search edit lost focus after opening");
        require(probe.row(0).visible, "Initial selection row 8 should still be visible");
        std::cout << "PASS query reports 1 / 3 with row 8 visible and search bar focused\n";

        const auto checkAfter = [&](const std::wstring& count, int occurrence, const char* label) {
            const bool reached = waitForCount(search, count);
            if (!reached) {
                std::wcout << L"diag checkAfter expected [" << count << L"] texts:\n";
                EnumChildWindows(search, [](HWND child, LPARAM) -> BOOL {
                    std::wcout << L"  [" << childText(child) << L"]\n";
                    return TRUE;
                }, 0);
            }
            require(reached, label);
            require(IsWindowVisible(search), "Search bar hid during reveal");
            require(GetForegroundWindow() == search, "Reveal stole foreground from the search bar");
            require(editHasFocus(search), "Reveal moved focus away from the query field");
            require(waitOverlayVisible(), "Highlights did not return after reveal");
            const auto wanted = probe.row(occurrence);
            if (!wanted.visible) {
                const auto row0 = probe.row(0), row1 = probe.row(1), row2 = probe.row(2);
                RECT window{}; GetWindowRect(fixture, &window);
                std::wcout << L"reveal diag: window=" << window.left << L"," << window.top << L"-" << window.right << L"," << window.bottom
                           << L" expected=" << occurrence << L" rect=" << wanted.rect.left << L"," << wanted.rect.top << L"-" << wanted.rect.right << L"," << wanted.rect.bottom
                           << L" inside=" << wanted.insideWindow << L" uncovered=" << wanted.uncovered << L"\n";
                for (int k = 0; k < 3; ++k) {
                    const auto r = k == 0 ? row0 : (k == 1 ? row1 : row2);
                    std::wcout << L"  row" << ((k == 0) ? 8 : (k == 1 ? 48 : 86)) << L": visible=" << r.visible << L" rect=" << r.rect.left << L"," << r.rect.top << L"-" << r.rect.right << L"," << r.rect.bottom << L" inside=" << r.insideWindow << L" uncovered=" << r.uncovered << L"\n";
                }
            }
            require(wanted.visible, "Expected control row is not visible with current bounds");
            for (int other = 0; other < 3; ++other)
                if (other != occurrence)
                    require(!probe.row(other).visible, "Another Automatic row should be off-screen here");
            require(int(SendMessageW(nav, LB_GETTOPINDEX, 0, 0)) == navTopBefore &&
                    int(SendMessageW(nav, LB_GETCURSEL, 0, 0)) == navSelBefore,
                    "The left navigation pane moved or changed selection during reveal");
        };

        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        checkAfter(L"2 / 3", 1, "Enter did not reveal the second control occurrence");
        std::cout << "PASS Enter reveals row 48; bounds visible, foreground/focus and left nav kept\n";

        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        checkAfter(L"3 / 3", 2, "Second Enter did not reveal the third control occurrence");
        std::cout << "PASS second Enter reveals row 86; bounds visible and navigation kept\n";

        shiftEnter();
        checkAfter(L"2 / 3", 1, "Shift+Enter did not return to the second occurrence");
        std::cout << "PASS Shift+Enter returns to row 48\n";

        shiftEnter();
        checkAfter(L"1 / 3", 0, "Second Shift+Enter did not return to the first occurrence");
        std::cout << "PASS second Shift+Enter returns to row 8\n";

        // A failed jump must leave the last confirmed selection, highlight and navigation intact.
        SendMessageW(list, LVM_DELETEITEM, 47, 0);  // remove the row-48 target control
        wait(120);
        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        wait(700);
        require(hasChildText(search, L"1 / 3"), "Failed jump changed the selected occurrence count");
        require(!hasChildText(search, L"2 / 3"), "Failed jump moved the selection");
        if (!hasChildTextContaining(search, L"Could not reveal")) {
            std::wcout << L"diag failed jump expected a reveal failure notice; texts:\n";
            EnumChildWindows(search, [](HWND child, LPARAM) -> BOOL {
                std::wcout << L"  [" << childText(child) << L"]\n";
                return TRUE;
            }, 0);
        }
        require(hasChildTextContaining(search, L"Could not reveal"),
                "Failed jump did not report the failure");
        require(GetForegroundWindow() == search && editHasFocus(search),
                "Failed jump lost foreground or edit focus");
        require(probe.row(0).visible && !probe.row(1).visible,
                "Failed jump changed the visible target row");
        require(int(SendMessageW(nav, LB_GETTOPINDEX, 0, 0)) == navTopBefore,
                "Failed jump moved the left navigation pane");
        std::cout << "PASS failed jump keeps row 8 selected and reports failure\n";

        SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
        wait(120);
        require(!IsWindowVisible(search), "Escape did not close the control workflow session");
        require(!IsWindowVisible(FindWindowW(L"VisualFind.Overlay", nullptr)), "Escape did not hide highlights");
        PostMessageW(search, WM_COMMAND, 202, 0);
        require(WaitForSingleObject(app.process.hProcess, 5000) == WAIT_OBJECT_0, "App did not exit");
        require(app.code() == 0, "App exited with a failure code");
        DestroyWindow(fixture);
        pump();
        std::cout << "All control workflow checks passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
