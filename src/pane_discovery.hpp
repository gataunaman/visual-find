#pragma once
#include "targeting.hpp"
#include "accessible.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vf {

// Result of live pane/ancestor discovery under the pointer. The first chain entry is the
// smallest useful document/independently scrolling pane; the rest walk outward to the root.
struct PaneDiscoveryResult {
    std::vector<PaneCandidate> panes;
    std::vector<std::size_t> chain;
    std::optional<std::size_t> selected;
    TargetIdentity identity;
    std::wstring description;
    std::vector<std::wstring> roles;
    bool supported{};
};

namespace pane_detail {
inline Id stablePaneId(const std::vector<int>& runtimeId, Id fallback) {
    if (runtimeId.empty()) return fallback ? fallback : 1;
    std::uint64_t hash = 1469598103934665603ull;
    for (int value : runtimeId) {
        const std::uint32_t bits = static_cast<std::uint32_t>(value);
        for (int byte = 0; byte < 4; ++byte) {
            hash ^= (bits >> (byte * 8)) & 0xFFu;
            hash *= 1099511628211ull;
        }
        hash ^= 0xFFu;
        hash *= 1099511628211ull;
    }
    return hash ? hash : 1;
}
inline std::vector<int> runtimeIdOf(IUIAutomationElement* element) {
    std::vector<int> result;
    if (!element) return result;
    SAFEARRAY* array{};
    if (FAILED(element->GetRuntimeId(&array)) || !array) {
        if (array) SafeArrayDestroy(array);
        return result;
    }
    long lower{}, upper{};
    if (SUCCEEDED(SafeArrayGetLBound(array, 1, &lower)) &&
        SUCCEEDED(SafeArrayGetUBound(array, 1, &upper))) {
        for (long i = lower; i <= upper; ++i) {
            int value{};
            if (SUCCEEDED(SafeArrayGetElement(array, &i, &value))) result.push_back(value);
        }
    }
    SafeArrayDestroy(array);
    return result;
}
inline std::wstring typeName(CONTROLTYPEID type) {
    switch (type) {
    case UIA_TextControlTypeId: return L"Text";
    case UIA_EditControlTypeId: return L"Edit";
    case UIA_DocumentControlTypeId: return L"Document";
    case UIA_ListControlTypeId: return L"List";
    case UIA_ListItemControlTypeId: return L"List item";
    case UIA_DataGridControlTypeId: return L"Data grid";
    case UIA_TableControlTypeId: return L"Table";
    case UIA_ButtonControlTypeId: return L"Button";
    case UIA_PaneControlTypeId: return L"Pane";
    case UIA_WindowControlTypeId: return L"Window";
    case UIA_TreeControlTypeId: return L"Tree";
    case UIA_TabControlTypeId: return L"Tab";
    default: return L"Control";
    }
}
}  // namespace pane_detail

// Live UI Automation discovery under `pointer`: walks the element beneath the pointer through its
// ancestors to `targetRoot`, recording desktop bounds, roles, text and scroll support. A single
// text label therefore resolves to its containing document/content pane; candidates without a
// stable element identity stay out of the chain (a manual rectangle is never a scroll target).
inline PaneDiscoveryResult discoverPanesAt(HWND targetRoot, POINT pointer, const Box& visibleDesktop,
                                           TargetId target = {}) {
    PaneDiscoveryResult result;
    if (!targetRoot || !IsWindow(targetRoot)) return result;
    detail::Com<IUIAutomation> automation;
    static const GUID automation8 = {0xe22ad333, 0xb25f, 0x460c,
                                     {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
    static const GUID automation7 = {0xff48dba4, 0x60ef, 0x4201,
                                     {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
    HRESULT hr = CoCreateInstance(automation8, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IUIAutomation), reinterpret_cast<void**>(automation.put()));
    if (FAILED(hr))
        hr = CoCreateInstance(automation7, nullptr, CLSCTX_INPROC_SERVER,
                              __uuidof(IUIAutomation), reinterpret_cast<void**>(automation.put()));
    if (FAILED(hr) || !automation) return result;
    detail::Com<IUIAutomation2> extended;
    if (SUCCEEDED(automation->QueryInterface(__uuidof(IUIAutomation2),
                                             reinterpret_cast<void**>(extended.put()))) && extended) {
        extended->put_ConnectionTimeout(800);
        extended->put_TransactionTimeout(500);
    }
    detail::Com<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(targetRoot, root.put())) || !root) return result;
    const auto rootRuntime = pane_detail::runtimeIdOf(root.get());
    detail::Com<IUIAutomationElement> hit;
    bool hitUnderRoot = false;
    std::vector<detail::Com<IUIAutomationElement>> nodes;
    if (SUCCEEDED(automation->ElementFromPoint(pointer, hit.put())) && hit) {
        detail::Com<IUIAutomationTreeWalker> walker;
        automation->get_ControlViewWalker(walker.put());
        detail::Com<IUIAutomationElement> current;
        current.attach(hit.get()); hit.get()->AddRef();
        for (int depth = 0; depth < 64 && current; ++depth) {
            const auto id = pane_detail::runtimeIdOf(current.get());
            nodes.push_back(detail::Com<IUIAutomationElement>());
            nodes.back().attach(current.get()); current.get()->AddRef();
            UIA_HWND native{};
            if (SUCCEEDED(current.get()->get_CurrentNativeWindowHandle(&native)) &&
                reinterpret_cast<HWND>(native) == targetRoot) { hitUnderRoot = true; break; }
            if (!rootRuntime.empty() && id == rootRuntime) { hitUnderRoot = true; break; }
            if (!walker) break;
            detail::Com<IUIAutomationElement> parent;
            if (FAILED(walker->GetParentElement(current.get(), parent.put())) || !parent) break;
            current.attach(parent.detach());
        }
    }
    if (!hitUnderRoot) {
        nodes.clear();
        nodes.push_back(detail::Com<IUIAutomationElement>());
        nodes.back().attach(root.get()); root.get()->AddRef();
    } else {
        std::reverse(nodes.begin(), nodes.end());
    }
    RECT windowRect{};
    GetWindowRect(targetRoot, &windowRect);
    const Box windowBox{double(windowRect.left), double(windowRect.top),
                        double(windowRect.right - windowRect.left),
                        double(windowRect.bottom - windowRect.top)};
    const Box visible = (visibleDesktop.width > 0 && visibleDesktop.height > 0) ? visibleDesktop : windowBox;
    const Box clip = intersectBox(windowBox, visible);
    PanePath path;
    for (const auto& node : nodes) {
        RECT raw{};
        if (FAILED(node.get()->get_CurrentBoundingRectangle(&raw))) continue;
        Box desktop{std::max<double>(raw.left, clip.x), std::max<double>(raw.top, clip.y),
                    std::min<double>(raw.right, clip.x + clip.width) - std::max<double>(raw.left, clip.x),
                    std::min<double>(raw.bottom, clip.y + clip.height) - std::max<double>(raw.top, clip.y)};
        if (desktop.width <= 0 || desktop.height <= 0) continue;
        CONTROLTYPEID type{};
        node.get()->get_CurrentControlType(&type);
        const auto runtime = pane_detail::runtimeIdOf(node.get());
        const Id id = pane_detail::stablePaneId(runtime, static_cast<Id>(path.levels.size() + 1));
        path.levels.push_back(id);
        BOOL offscreen{};
        node.get()->get_CurrentIsOffscreen(&offscreen);
        if (offscreen) continue;
        bool textSupport = false;
        bool scrollSupport = false;
        switch (type) {
        case UIA_DocumentControlTypeId:
        case UIA_EditControlTypeId:
        case UIA_ListControlTypeId:
        case UIA_DataGridControlTypeId:
        case UIA_TableControlTypeId:
            textSupport = type == UIA_DocumentControlTypeId || type == UIA_EditControlTypeId;
            scrollSupport = type == UIA_ListControlTypeId || type == UIA_DataGridControlTypeId ||
                            type == UIA_DocumentControlTypeId;
            break;
        default:
            break;
        }
        // Probe actual patterns without assuming every provider implements them.
        detail::Com<IUIAutomationTextPattern> textPattern;
        if (SUCCEEDED(node.get()->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                                      reinterpret_cast<void**>(textPattern.put()))) &&
            textPattern) textSupport = true;
        detail::Com<IUIAutomationScrollPattern> scrollPattern;
        if (SUCCEEDED(node.get()->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                                      reinterpret_cast<void**>(scrollPattern.put()))) &&
            scrollPattern) scrollSupport = true;
        PaneCandidate candidate;
        candidate.desktop = desktop;
        candidate.path = path;
        candidate.document = textSupport;
        candidate.scrollable = scrollSupport;
        candidate.element = id;
        result.panes.push_back(std::move(candidate));
        result.roles.push_back(pane_detail::typeName(type));
    }
    if (result.panes.empty()) return result;
    const Point pointerPoint{double(pointer.x), double(pointer.y)};
    result.chain = paneChainAt(result.panes, pointerPoint);
    if (result.chain.empty()) {
        // Pointer may fall in a non-useful gap; fall back to the first useful pane covering it
        // only when the pointer is inside the root window, otherwise keep no selection.
        return result;
    }
    result.selected = result.chain.front();
    result.supported = true;
    const PaneCandidate& chosen = result.panes[result.chain.front()];
    if (result.chain.front() < result.roles.size())
        result.description = result.roles[result.chain.front()];
    result.identity.process = target.process;
    result.identity.window = target.window;
    if (!result.identity.process || !result.identity.window) {
        DWORD process{};
        GetWindowThreadProcessId(targetRoot, &process);
        result.identity.process = process;
        result.identity.window = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(targetRoot));
    }
    result.identity.panes = chosen.path;
    result.identity.element = chosen.element;
    return result;
}

}  // namespace vf
