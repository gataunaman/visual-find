// Deterministic test for the named-control UIA reader: no foreground input, no mouse or keyboard.
// A fixture thread owns a long settings-like panel (left nav + scrollable ListView with three
// identical "Automatic" labels); the test drives NativeControlReader directly and independently
// verifies visible bounds, identity preservation, stale/removed failures and left-nav stability.
#include "../src/control_reader.hpp"
#include "../src/pane_discovery.hpp"
#include <commctrl.h>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
    std::cout << "PASS " << message << '\n';
}

struct Fixture {
    std::thread thread;
    HWND window{}, nav{}, list{};
    RECT work{};
    std::mutex mutex;
    std::condition_variable ready;

    static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM p, LPARAM l) {
        if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
        return DefWindowProcW(w, m, p, l);
    }
    void start() {
        thread = std::thread([this] { run(); });
        std::unique_lock lock(mutex);
        ready.wait(lock, [&] { return window != nullptr; });
    }
    void stop() {
        if (window) SendMessageW(window, WM_CLOSE, 0, 0);
        if (thread.joinable()) thread.join();
    }
    void run() {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSW cls{}; cls.hInstance = GetModuleHandleW(nullptr); cls.lpfnWndProc = proc;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW); cls.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        cls.lpszClassName = L"VisualFind.ControlReaderFixture";
        RegisterClassW(&cls);
        MONITORINFO info = vf::monitorInfo(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
        work = info.rcWork;
        const int width = std::min(1000, int(work.right - work.left) - 80);
        const int height = std::min(680, int(work.bottom - work.top) - 80);
        const int left = work.left + 40, top = work.top + 40;
        HWND w = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"Visual Find control reader fixture",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, left, top, width, height,
            nullptr, nullptr, cls.hInstance, nullptr);
        RECT client{}; GetClientRect(w, &client);
        HWND n = CreateWindowExW(0, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LBS_NOTIFY,
            10, 10, 190, client.bottom - 20, w, reinterpret_cast<HMENU>(101), cls.hInstance, nullptr);
        for (const wchar_t* item : {L"General", L"System", L"Display", L"Sound", L"Notifications"})
            SendMessageW(n, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        HWND list = CreateWindowExW(0, WC_LISTVIEW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            210, 10, client.right - 220, client.bottom - 20, w,
            reinterpret_cast<HMENU>(102), cls.hInstance, nullptr);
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
        {
            std::lock_guard lock(mutex);
            window = w; nav = n; this->list = list;
        }
        ready.notify_all();
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    void removeItem(int rowIndex) { SendMessageW(list, LVM_DELETEITEM, WPARAM(rowIndex), 0); }
    int itemCount() const { return int(SendMessageW(list, LVM_GETITEMCOUNT, 0, 0)); }
    int navTop() const { return int(SendMessageW(nav, LB_GETTOPINDEX, 0, 0)); }
};

// Independent UIA probe for ListView ListItem rows named "Automatic".
class RowProbe {
    vf::detail::Com<IUIAutomation> automation_;
    std::vector<IUIAutomationElement*> items_;
    HWND fixture_{};
public:
    ~RowProbe() { for (auto* item : items_) if (item) item->Release(); }
    bool attach(HWND fixture) {
        fixture_ = fixture;
        static const GUID automation8 = {0xe22ad333, 0xb25f, 0x460c,
                                         {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
        if (FAILED(CoCreateInstance(automation8, nullptr, CLSCTX_INPROC_SERVER,
                                    __uuidof(IUIAutomation), reinterpret_cast<void**>(automation_.put()))) ||
            !automation_) return false;
        vf::detail::Com<IUIAutomationElement> root;
        if (FAILED(automation_->ElementFromHandle(fixture, root.put())) || !root) return false;
        vf::detail::Com<IUIAutomationCacheRequest> cache;
        if (FAILED(automation_->CreateCacheRequest(cache.put())) || !cache ||
            FAILED(cache->AddProperty(UIA_NamePropertyId)) ||
            FAILED(cache->AddProperty(UIA_ControlTypePropertyId))) return false;
        vf::detail::Com<IUIAutomationCondition> any;
        if (FAILED(automation_->CreateTrueCondition(any.put())) || !any) return false;
        vf::detail::Com<IUIAutomationElementArray> found;
        if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, any.get(), cache.get(), found.put())) || !found) return false;
        int count{}; found->get_Length(&count);
        for (int i = 0; i < count && i < 6000; ++i) {
            vf::detail::Com<IUIAutomationElement> item;
            if (FAILED(found->GetElement(i, item.put())) || !item) continue;
            CONTROLTYPEID type{};
            if (FAILED(item->get_CachedControlType(&type)) || type != UIA_ListItemControlTypeId) continue;
            BSTR name{};
            if (FAILED(item->get_CachedName(&name)) || !name) { if (name) SysFreeString(name); continue; }
            const bool automatic = std::wstring(name, SysStringLen(name)) == L"Automatic";
            SysFreeString(name);
            if (automatic) items_.push_back(item.detach());
        }
        return items_.size() == 3;
    }
    struct State { bool visible{}; RECT rect{}; bool inside{}; bool uncovered{}; };
    State row(int index) const {
        State state;
        if (index < 0 || std::size_t(index) >= items_.size()) return state;
        IUIAutomationElement* item = items_[static_cast<std::size_t>(index)];
        BOOL offscreen{}; item->get_CurrentIsOffscreen(&offscreen);
        RECT rect{}; item->get_CurrentBoundingRectangle(&rect);
        if (offscreen || rect.right <= rect.left || rect.bottom <= rect.top) return state;
        RECT window{}; GetWindowRect(fixture_, &window);
        MONITORINFO monitor = vf::monitorInfo(MonitorFromWindow(fixture_, MONITOR_DEFAULTTONEAREST));
        state.rect = rect;
        state.inside = rect.left >= window.left && rect.top >= window.top &&
                       rect.right <= window.right && rect.bottom <= window.bottom &&
                       rect.left >= monitor.rcWork.left && rect.top >= monitor.rcWork.top &&
                       rect.right <= monitor.rcWork.right && rect.bottom <= monitor.rcWork.bottom;
        const HWND at = WindowFromPoint(POINT{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2});
        state.uncovered = at && GetAncestor(at, GA_ROOT) == fixture_;
        state.visible = state.inside && state.uncovered;
        return state;
    }
};
}  // namespace

int main() {
    try {
        std::cout << std::unitbuf;
        vf::enableDpiAwareness();
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK, "COM initialization failed");
        Fixture fixture;
        fixture.start();
        struct Guard { Fixture& fixture; ~Guard() { fixture.stop(); } } guard{fixture};

        RowProbe probe;
        require(probe.attach(fixture.window), "Independent probe could not find three ListItem labels");
        require(probe.row(0).visible, "Row 8 should start visible");
        require(!probe.row(1).visible && !probe.row(2).visible, "Rows 48 and 86 should start off-screen");
        const int navTop = fixture.navTop();

        // Live pane/ancestor discovery under the pointer: the row label resolves to its
        // containing independently scrolling ListView, not to the single text/item beneath it.
        {
            const auto row = probe.row(0);
            const POINT point{(row.rect.left + row.rect.right) / 2,
                              (row.rect.top + row.rect.bottom) / 2};
            const vf::Box visible{double(fixture.work.left), double(fixture.work.top),
                                  double(fixture.work.right - fixture.work.left),
                                  double(fixture.work.bottom - fixture.work.top)};
            DWORD process{};
            GetWindowThreadProcessId(fixture.window, &process);
            const vf::TargetId target{process,
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(fixture.window))};
            const auto discovered = vf::discoverPanesAt(fixture.window, point, visible, target);
            check(discovered.supported && !discovered.chain.empty() && discovered.selected,
                  "live pane discovery finds a useful containing pane under the pointer");
            if (!discovered.chain.empty()) {
                const auto chosenIndex = discovered.chain.front();
                const auto& chosen = discovered.panes[chosenIndex];
                check(chosen.useful() && vf::containsPoint(chosen.desktop, {double(point.x), double(point.y)}),
                      "selected pane is useful and contains the pointer in desktop coordinates");
                check(discovered.identity.valid() &&
                      discovered.identity.panes == chosen.path &&
                      !discovered.identity.panes.levels.empty(),
                      "target identity carries process, window and the selected pane path");
                check(chosenIndex < discovered.roles.size() && discovered.roles[chosenIndex] == L"List",
                      "a label/row resolves to its containing List content pane");
            }
        }

        vf::NativeControlReader reader;
        const auto started = vf::Clock::now();
        const auto read = reader.read(fixture.window, fixture.work);
        const double readMs = vf::milliseconds(started);
        require(read.supported, "NativeControlReader did not support the fixture window");
        const vf::DocumentIndex index(read.blocks);
        const auto hits = index.find(L"automatic");
        check(hits.size() == 3, "control reader finds three identical Automatic labels");
        check(hits[0].block != hits[1].block && hits[1].block != hits[2].block &&
              hits[0].begin == 0 && hits[0].end == 9,
              "repeated labels keep distinct block identity and normalized spans");
        bool allAutomatic = true;
        for (const auto& block : read.blocks) {
            if (block.id == hits[0].block || block.id == hits[1].block || block.id == hits[2].block)
                allAutomatic &= block.original == L"Automatic" && block.locations.size() == 1 &&
                                std::holds_alternative<vf::ControlRef>(block.locations[0]);
        }
        check(allAutomatic, "labels carry exact spelling and control locators");
        check(index.find(L"general").empty() == false && index.find(L"automatic general").empty(),
              "left navigation labels are indexed separately without merging");
        std::cout << "       (read+index took " << readMs << " ms for " << read.blocks.size() << " controls)\n";

        auto result = reader.reveal(hits[1]);
        check(result.confirmed && !result.regions.empty(), "reveal scrolls row 48 into view with fresh bounds");
        check(probe.row(1).visible && !probe.row(0).visible && !probe.row(2).visible,
              "independent probe confirms row 48 visible and the others off-screen");
        check(fixture.navTop() == navTop, "left navigation pane did not scroll");
        check(result.regions[0].x >= 0 && result.regions[0].width > 0 && result.regions[0].height > 0,
              "revealed region is clipped and non-empty");
        {
            const auto reread = reader.read(fixture.window, fixture.work);
            const vf::DocumentIndex reindex(reread.blocks);
            const auto rehits = reindex.find(L"automatic");
            if (rehits.size() != 3 || rehits[1] != hits[1]) {
                std::wcout << L"diag reread: hits=" << rehits.size() << L" old ids=" << hits[0].block << L"," << hits[1].block
                           << L"," << hits[2].block << L" new ids=";
                for (const auto& h : rehits) std::wcout << h.block << L",";
                std::wcout << L"\n";
            }
            check(rehits.size() == 3 && rehits[1] == hits[1] &&
                  reindex.find(L"automatic")[2] == hits[2],
                  "re-reading after scrolling keeps the same hit identities");
        }

        result = reader.reveal(hits[2]);
        check(result.confirmed && probe.row(2).visible && !probe.row(1).visible && !probe.row(0).visible,
              "reveal scrolls row 86 into view with verified bounds");
        check(fixture.navTop() == navTop, "left navigation pane still did not move");

        result = reader.reveal(hits[1]);
        check(result.confirmed && probe.row(1).visible && !probe.row(2).visible,
              "backward reveal returns to row 48");
        result = reader.reveal(hits[0]);
        check(result.confirmed && probe.row(0).visible && !probe.row(1).visible,
              "backward reveal returns to row 8");
        result = reader.reveal(hits[0]);
        check(result.confirmed, "revealing an already visible row confirms without scrolling");

        // A removed/changed control is rejected instead of confirming the wrong row.
        fixture.removeItem(47);
        Sleep(300);
        result = reader.reveal(hits[1]);
        if (!(!result.confirmed && !result.error.empty() && probe.row(0).visible && !probe.row(1).visible)) {
            std::wcout << L"diag remove: itemCount=" << fixture.itemCount()
                       << L" confirmed=" << result.confirmed << L" error=[" << result.error
                       << L"] row0=" << probe.row(0).visible << L" row1=" << probe.row(1).visible << L"\n";
        }
        check(!result.confirmed && !result.error.empty() && probe.row(0).visible &&
              !probe.row(1).visible, "removed control fails verification and leaves the view");

        // Stale revision and invalid span are rejected.
        vf::Hit stale = hits[2];
        stale.revision += 1;
        result = reader.reveal(stale);
        check(!result.confirmed, "stale revision is rejected");
        vf::Hit invalid = hits[2];
        invalid.end = 99;
        result = reader.reveal(invalid);
        check(!result.confirmed, "invalid occurrence span is rejected");

        std::cout << "All control reader tests passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
