#pragma once
// Direct panel scrolling for the live raster scanner: UI Automation ScrollPattern where the
// provider exposes it, else a direct WM_MOUSEWHEEL message to the window under the pane point.
// A SendInput wheel fallback is used only when the foreground target and pointer destination
// both match the target pane (PLANS.md feature 10).
#include "accessible.hpp"
#include "targeting.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vf {

struct ScrollTelemetry {
    bool supported{};
    bool vertical{};
    double percent{-1.0};
    double viewSize{-1.0};
};

// Probes the ScrollPattern on the element under `point` (or an ancestor) without changing it.
inline ScrollTelemetry scrollTelemetryAt(POINT point) {
    ScrollTelemetry result;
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
        extended->put_ConnectionTimeout(600);
        extended->put_TransactionTimeout(400);
    }
    detail::Com<IUIAutomationElement> element;
    if (FAILED(automation->ElementFromPoint(point, element.put())) || !element) return result;
    detail::Com<IUIAutomationTreeWalker> walker;
    automation->get_ControlViewWalker(walker.put());
    for (int depth = 0; depth < 24 && element; ++depth) {
        detail::Com<IUIAutomationScrollPattern> scroll;
        if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                                   reinterpret_cast<void**>(scroll.put()))) && scroll) {
            BOOL vertical{};
            double percent{}, viewSize{};
            if (SUCCEEDED(scroll->get_CurrentVerticallyScrollable(&vertical)) && vertical &&
                SUCCEEDED(scroll->get_CurrentVerticalScrollPercent(&percent)) &&
                SUCCEEDED(scroll->get_CurrentVerticalViewSize(&viewSize))) {
                result.supported = true;
                result.vertical = true;
                result.percent = percent;
                result.viewSize = viewSize;
                return result;
            }
        }
        if (!walker) break;
        detail::Com<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(element.get(), parent.put())) || !parent) break;
        element.attach(parent.detach());
    }
    return result;
}

namespace scroll_detail {
inline int wheelDeltaFor(int pixelStep, int lineHeight) {
    const int perNotch = std::max(24, lineHeight * 3);
    const int notches = std::max(1, (pixelStep + perNotch - 1) / perNotch);
    return std::min(12000, notches * WHEEL_DELTA);
}

inline bool postWheelMessage(HWND window, POINT point, int wheelDelta) {
    if (!window) return false;
    const WPARAM wParam = MAKEWPARAM(0, static_cast<short>(wheelDelta));
    const LPARAM lParam = MAKELPARAM(point.x, point.y);
    return PostMessageW(window, WM_MOUSEWHEEL, wParam, lParam) != FALSE;
}
}  // namespace scroll_detail

// Attempts a direct panel scroll without foreground input injection. `paneHeight` is the visible
// viewport height in physical pixels. Returns false when neither ScrollPattern nor a window
// message accepted the request.
inline bool scrollPaneDirect(POINT point, SearchDirection direction, int pixelStep,
                             int paneHeight, int lineHeight) {
    const int scrollSign = direction == SearchDirection::Down ? 1 : -1;
    if (pixelStep <= 0 || paneHeight <= 0) return false;
    // 1. Direct provider scroll via UI Automation ScrollPattern.
    {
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
        if (SUCCEEDED(hr) && automation) {
            detail::Com<IUIAutomationElement> element;
            if (SUCCEEDED(automation->ElementFromPoint(point, element.put())) && element) {
                detail::Com<IUIAutomationTreeWalker> walker;
                automation->get_ControlViewWalker(walker.put());
                for (int depth = 0; depth < 24 && element; ++depth) {
                    detail::Com<IUIAutomationScrollPattern> scroll;
                    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ScrollPatternId,
                            IID_IUIAutomationScrollPattern, reinterpret_cast<void**>(scroll.put()))) &&
                        scroll) {
                        BOOL vertical{};
                        double percent{}, viewSize{};
                        if (SUCCEEDED(scroll->get_CurrentVerticallyScrollable(&vertical)) && vertical &&
                            SUCCEEDED(scroll->get_CurrentVerticalScrollPercent(&percent)) &&
                            SUCCEEDED(scroll->get_CurrentVerticalViewSize(&viewSize)) &&
                            percent >= 0.0 && viewSize > 0.0) {
                            const double deltaPercent = double(pixelStep) * viewSize / double(paneHeight);
                            const double target = std::clamp(percent + scrollSign * deltaPercent, 0.0, 100.0);
                            if (std::abs(target - percent) < 0.001) return false;
                            const HRESULT set = scroll->SetScrollPercent(-1.0, target);
                            if (SUCCEEDED(set)) return true;
                        }
                    }
                    if (!walker) break;
                    detail::Com<IUIAutomationElement> parent;
                    if (FAILED(walker->GetParentElement(element.get(), parent.put())) || !parent) break;
                    element.attach(parent.detach());
                }
            }
        }
    }
    // 2. Direct wheel message to the window under the pane point (no foreground requirement).
    const HWND window = WindowFromPoint(point);
    if (!window) return false;
    // Negative wheel delta scrolls content downward (toward later document rows).
    const int delta = -scrollSign * scroll_detail::wheelDeltaFor(pixelStep, lineHeight);
    if (scroll_detail::postWheelMessage(window, point, delta)) return true;
    const HWND root = GetAncestor(window, GA_ROOT);
    if (root && root != window) return scroll_detail::postWheelMessage(root, point, delta);
    return false;
}

// Wheel fallback using injected input. Only call after verifying the foreground target and
// pointer destination both match the selected pane; otherwise returns false.
inline bool scrollPaneWheelFallback(POINT point, SearchDirection direction, int pixelStep,
                                    HWND targetRoot, const Box& paneDesktop, int lineHeight) {
    if (!containsPoint(paneDesktop, Point{double(point.x), double(point.y)})) return false;
    const HWND foreground = GetForegroundWindow();
    if (!foreground || GetAncestor(foreground, GA_ROOT) != GetAncestor(targetRoot, GA_ROOT))
        return false;
    POINT cursor{};
    if (!GetCursorPos(&cursor) || cursor.x != point.x || cursor.y != point.y) return false;
    const int sign = direction == SearchDirection::Down ? -1 : 1;  // wheel down is negative
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(sign * scroll_detail::wheelDeltaFor(pixelStep, lineHeight));
    return SendInput(1, &input, sizeof(input)) == 1;
}

}  // namespace vf
