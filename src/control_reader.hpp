#pragma once
#include "native_reader.hpp"
#include "document_reader.hpp"
#include <algorithm>
#include <chrono>
#include <thread>

namespace vf {

// Reads named controls from a target window's UI Automation tree (for providers without a
// TextPattern Document, such as lists, settings panes and named controls) and reveals an
// occurrence with ScrollItemPattern, verifying its current text and clipped bounds afterwards.
// One instance is owned by one worker thread.
class NativeControlReader {
    detail::Com<IUIAutomation> automation_;
    HWND target_{};
    RECT monitor_{};
    Id revision_{1};
    std::vector<Block> blocks_;
    std::vector<IUIAutomationElement*> elements_;  // parallel to blocks_; element i is blocks_[i]
    std::vector<CONTROLTYPEID> types_;             // provider control type per block
    std::vector<std::vector<int>> runtimeIds_;     // provider-stable identity per block

    bool prepareCache(detail::Com<IUIAutomationCacheRequest>& cache) {
        if (FAILED(automation_->CreateCacheRequest(cache.put())) || !cache ||
            FAILED(cache->AddProperty(UIA_NamePropertyId)) ||
            FAILED(cache->AddProperty(UIA_ControlTypePropertyId)) ||
            FAILED(cache->AddProperty(UIA_IsOffscreenPropertyId)) ||
            FAILED(cache->AddProperty(UIA_BoundingRectanglePropertyId)))
            return false;
        return true;
    }
    static std::vector<int> runtimeIdOf(IUIAutomationElement* element) {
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
    // Stable session identity for a control, independent of discovery order in the UIA tree.
    static Id stableIdFor(const std::vector<int>& runtimeId, Id fallback) {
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
    std::size_t blockIndex(Id id) const {
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            if (blocks_[i].id == id) return i;
        return blocks_.size();
    }

    static std::wstring widen(const char* value) {
        std::wstring result;
        if (value) for (; *value; ++value) result += wchar_t(static_cast<unsigned char>(*value));
        return result;
    }
    bool ensureAutomation() {
        if (automation_) return true;
        static const GUID automation8 = {0xe22ad333, 0xb25f, 0x460c,
                                         {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
        static const GUID automation7 = {0xff48dba4, 0x60ef, 0x4201,
                                         {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
        HRESULT hr = CoCreateInstance(automation8, nullptr, CLSCTX_INPROC_SERVER,
                                      __uuidof(IUIAutomation), reinterpret_cast<void**>(automation_.put()));
        if (FAILED(hr)) {
            hr = CoCreateInstance(automation7, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IUIAutomation), reinterpret_cast<void**>(automation_.put()));
        }
        if (FAILED(hr) || !automation_) { automation_.attach(nullptr); return false; }
        detail::Com<IUIAutomation2> extended;
        if (SUCCEEDED(automation_->QueryInterface(__uuidof(IUIAutomation2),
                                                  reinterpret_cast<void**>(extended.put()))) && extended) {
            extended->put_ConnectionTimeout(1000);
            extended->put_TransactionTimeout(800);
        }
        return true;
    }
    void reset() {
        for (auto* element : elements_) if (element) element->Release();
        elements_.clear();
        blocks_.clear();
        types_.clear();
        runtimeIds_.clear();
        automation_.attach(nullptr);
        target_ = nullptr;
        monitor_ = {};
    }
    static bool wantedType(CONTROLTYPEID type) {
        switch (type) {
        case UIA_TextControlTypeId:
        case UIA_ButtonControlTypeId:
        case UIA_CheckBoxControlTypeId:
        case UIA_RadioButtonControlTypeId:
        case UIA_ListItemControlTypeId:
        case UIA_DataItemControlTypeId:
        case UIA_MenuItemControlTypeId:
        case UIA_TabItemControlTypeId:
        case UIA_TreeItemControlTypeId:
        case UIA_HyperlinkControlTypeId:
        case UIA_HeaderItemControlTypeId:
            return true;
        default:
            return false;
        }
    }
    static bool samePlacement(bool aOff, const RECT& a, bool bOff, const RECT& b) {
        // Off-screen elements have no reliable rectangle; identical off-screen labels must stay
        // distinct occurrences. Container/Text duplicates are handled by the parent-name check.
        if (aOff || bOff) return false;
        return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
    }
    static bool clippedRect(const RECT& raw, const RECT& clip, Box& box) {
        RECT r{std::max(raw.left, clip.left), std::max(raw.top, clip.top),
               std::min(raw.right, clip.right), std::min(raw.bottom, clip.bottom)};
        if (r.right <= r.left || r.bottom <= r.top) return false;
        box = Box{double(r.left), double(r.top), double(r.right - r.left), double(r.bottom - r.top)};
        return true;
    }
    bool visibleBox(const RECT& clip, BOOL offscreen, const RECT& raw, Box& box) const {
        if (offscreen) return false;
        if (raw.right <= raw.left || raw.bottom <= raw.top) return false;
        return clippedRect(raw, clip, box);
    }
    struct FreshElement {
        detail::Com<IUIAutomationElement> element;
        RECT rect{};
        BOOL offscreen{};
    };
    // Reacquires the live element for block `index` from a fresh tree snapshot by its stored
    // RuntimeId and verifies its current type and text. Prevents stale cached names from
    // confirming a removed or changed control.
    bool findFresh(std::size_t index, const std::wstring& expected, FreshElement& fresh) {
        if (index >= runtimeIds_.size() || runtimeIds_[index].empty()) return false;
        detail::Com<IUIAutomationElement> root;
        if (FAILED(automation_->ElementFromHandle(target_, root.put())) || !root) return false;
        detail::Com<IUIAutomationCacheRequest> cache;
        if (!prepareCache(cache)) return false;
        detail::Com<IUIAutomationCondition> any;
        if (FAILED(automation_->CreateTrueCondition(any.put())) || !any) return false;
        detail::Com<IUIAutomationElementArray> found;
        if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, any.get(), cache.get(), found.put())) || !found)
            return false;
        int count{};
        found->get_Length(&count);
        count = std::min(count, 6000);
        for (int i = 0; i < count; ++i) {
            detail::Com<IUIAutomationElement> item;
            if (FAILED(found->GetElement(i, item.put())) || !item) continue;
            CONTROLTYPEID type{};
            if (FAILED(item->get_CachedControlType(&type)) || type != types_[index]) continue;
            BSTR name{};
            if (FAILED(item->get_CachedName(&name)) || !name) { if (name) SysFreeString(name); continue; }
            const bool same = normalize(std::wstring(name, SysStringLen(name))) == expected;
            SysFreeString(name);
            if (!same) continue;
            if (runtimeIdOf(item.get()) != runtimeIds_[index]) continue;
            item->get_CachedIsOffscreen(&fresh.offscreen);
            item->get_CachedBoundingRectangle(&fresh.rect);
            fresh.element.attach(item.detach());
            return true;
        }
        return false;
    }
public:
    ~NativeControlReader() { reset(); }
    bool attached() const { return !blocks_.empty(); }

    NativeReadResult read(HWND target, const RECT& monitor, Id revision = 1) {
        reset();
        revision_ = revision;
        NativeReadResult result;
        if (!target || !IsWindow(target) || !IsWindowVisible(target) || IsIconic(target)) {
            result.error = L"Target window is unavailable";
            return result;
        }
        if (isBrowserWindow(target) || avoidsAccessibility(target) || isDesktopWindow(target)) {
            result.error = L"The control tree is not used for this target";
            return result;
        }
        try {
            if (!ensureAutomation()) { result.error = L"UI Automation is unavailable"; return result; }
            detail::Com<IUIAutomationElement> root;
            if (FAILED(automation_->ElementFromHandle(target, root.put())) || !root) {
                result.error = L"Cannot access the target window";
                return result;
            }
            detail::Com<IUIAutomationCondition> any;
            if (FAILED(automation_->CreateTrueCondition(any.put())) || !any) {
                result.error = L"Cannot query the target window";
                return result;
            }
            detail::Com<IUIAutomationCacheRequest> cache;
            if (!prepareCache(cache)) {
                result.error = L"Cannot create a UIA cache request";
                return result;
            }
            detail::Com<IUIAutomationElementArray> found;
            if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, any.get(), cache.get(), found.put())) || !found) {
                result.error = L"Cannot enumerate the target window";
                return result;
            }
            int count{};
            found->get_Length(&count);
            count = std::min(count, 6000);
            detail::Com<IUIAutomationTreeWalker> walker;
            automation_->get_ControlViewWalker(walker.put());
            std::vector<bool> offscreen_;
            std::vector<RECT> rects_;
            for (int i = 0; i < count; ++i) {
                detail::Com<IUIAutomationElement> item;
                if (FAILED(found->GetElement(i, item.put())) || !item) continue;
                CONTROLTYPEID type{};
                if (FAILED(item->get_CachedControlType(&type)) || !wantedType(type)) continue;
                BSTR bstr{};
                if (FAILED(item->get_CachedName(&bstr)) || !bstr || !SysStringLen(bstr)) {
                    if (bstr) SysFreeString(bstr);
                    continue;
                }
                std::wstring name(bstr, SysStringLen(bstr));
                SysFreeString(bstr);
                BOOL offscreen{};
                item->get_CachedIsOffscreen(&offscreen);
                RECT rect{};
                item->get_CachedBoundingRectangle(&rect);
                if (!offscreen) {
                    const long w = rect.right - rect.left, h = rect.bottom - rect.top;
                    if (w < 3 || h < 3 || double(w) * h < 3.0 * double(name.size())) continue;
                }
                const std::wstring normalized = normalize(name);
                if (normalized.empty()) continue;
                // A Text child that only repeats its named container's accessible name (for example
                // a ListItem/DataItem and its inner Text run) is not a second occurrence. Keep the
                // container, which also owns the ScrollItemPattern used for reveal.
                if (type == UIA_TextControlTypeId && walker) {
                    detail::Com<IUIAutomationElement> parent;
                    if (SUCCEEDED(walker->GetParentElementBuildCache(item.get(), cache.get(), parent.put())) && parent) {
                        CONTROLTYPEID parentType{};
                        parent->get_CachedControlType(&parentType);
                        if (wantedType(parentType)) {
                            BSTR parentName{};
                            parent->get_CachedName(&parentName);
                            const bool repeated = parentName &&
                                normalize(std::wstring(parentName, SysStringLen(parentName))) == normalized;
                            if (parentName) SysFreeString(parentName);
                            if (repeated) continue;
                        }
                    }
                }
                bool skip = false;
                for (std::size_t existing = 0; existing < blocks_.size(); ++existing) {
                    if (blocks_[existing].normalized != normalized ||
                        !samePlacement(offscreen_ [existing], rects_[existing], offscreen != FALSE, rect))
                        continue;
                    // A container item (list row, button, ...) and the text child it exposes carry
                    // the same name and rectangle. Keep the interactive container that can scroll.
                    if (types_[existing] == UIA_TextControlTypeId && type != UIA_TextControlTypeId) {
                        elements_[existing]->Release();
                        elements_[existing] = item.detach();
                        types_[existing] = type;
                        runtimeIds_[existing] = runtimeIdOf(elements_[existing]);
                        offscreen_[existing] = offscreen != FALSE;
                        rects_[existing] = rect;
                        const Id id = stableIdFor(runtimeIds_[existing],
                                                  static_cast<Id>(existing + 1));
                        blocks_[existing] = makeBlock(id, 1, revision, std::move(name),
                                                      {ControlRef{1, id, revision}});
                    }
                    skip = true;
                    break;
                }
                if (skip) continue;
                elements_.push_back(item.detach());
                types_.push_back(type);
                runtimeIds_.push_back(runtimeIdOf(elements_.back()));
                offscreen_.push_back(offscreen != FALSE);
                rects_.push_back(rect);
                const Id id = stableIdFor(runtimeIds_.back(),
                                          static_cast<Id>(elements_.size()));
                blocks_.push_back(makeBlock(id, 1, revision, std::move(name),
                                            {ControlRef{1, id, revision}}));
            }
            if (blocks_.empty()) { result.error = L"No named controls were found"; return result; }
            target_ = target;
            monitor_ = monitor;
            result.supported = true;
            result.blocks = blocks_;
            return result;
        } catch (const std::exception& e) {
            reset();
            result.error = L"Control tree read failed: " + widen(e.what());
            return result;
        }
    }

    RevealResult reveal(const Hit& hit) {
        RevealResult result;
        if (!target_) {
            result.error = L"The control is no longer in the target";
            return result;
        }
        const std::size_t index = blockIndex(hit.block);
        if (index >= blocks_.size()) {
            result.error = L"The control is no longer in the target";
            return result;
        }
        const Block& block = blocks_[index];
        if (hit.revision != revision_ || hit.begin >= hit.end || hit.end > block.normalized.size() ||
            block.originalOffsets.size() != block.normalized.size() + 1) {
            result.error = L"The control occurrence is invalid or stale";
            return result;
        }
        const std::wstring expected = block.normalized.substr(hit.begin, hit.end - hit.begin);
        FreshElement fresh;
        if (!findFresh(index, expected, fresh)) {
            result.error = L"The control is no longer present or its text changed";
            return result;
        }
        RECT windowRect{};
        if (!IsWindow(target_) || !IsWindowVisible(target_) || IsIconic(target_) ||
            !GetWindowRect(target_, &windowRect)) {
            result.error = L"The target window is no longer visible";
            return result;
        }
        const RECT clip{std::max<long>(monitor_.left, windowRect.left),
                        std::max<long>(monitor_.top, windowRect.top),
                        std::min<long>(monitor_.right, windowRect.right),
                        std::min<long>(monitor_.bottom, windowRect.bottom)};
        if (clip.right <= clip.left || clip.bottom <= clip.top) {
            result.error = L"The target window is outside the searched monitor";
            return result;
        }
        Box box{};
        if (visibleBox(clip, fresh.offscreen, fresh.rect, box)) {
            result.confirmed = true;
            result.regions.push_back(box);
            return result;
        }

        // Ask the element, or its nearest ancestor that exposes one, to scroll into view.
        detail::Com<IUIAutomationElement> current;
        current.attach(fresh.element.get());
        fresh.element.get()->AddRef();
        detail::Com<IUIAutomationTreeWalker> walker;
        automation_->get_ControlViewWalker(walker.put());
        HRESULT scrollResult = E_FAIL;
        bool scrolled = false;
        for (int depth = 0; depth < 7 && current; ++depth) {
            detail::Com<IUIAutomationScrollItemPattern> pattern;
            if (SUCCEEDED(current->GetCurrentPatternAs(UIA_ScrollItemPatternId,
                                                      IID_IUIAutomationScrollItemPattern,
                                                      reinterpret_cast<void**>(pattern.put()))) &&
                pattern) {
                scrollResult = pattern->ScrollIntoView();
                scrolled = SUCCEEDED(scrollResult);
                break;
            }
            if (!walker) break;
            detail::Com<IUIAutomationElement> parent;
            if (FAILED(walker->GetParentElement(current.get(), parent.put())) || !parent) break;
            current.attach(parent.detach());
        }
        if (!scrolled) {
            result.error = L"The provider could not scroll the control into view";
            return result;
        }
        auto currentBox = [&](Box& visible) {
            BOOL offscreen{};
            RECT rect{};
            if (FAILED(fresh.element->get_CurrentIsOffscreen(&offscreen)) ||
                FAILED(fresh.element->get_CurrentBoundingRectangle(&rect))) return false;
            return visibleBox(clip, offscreen, rect, visible);
        };
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
        if (currentBox(box)) {
            result.confirmed = true;
            result.regions.push_back(box);
            return result;
        }
        // One settling retry for providers that finish scrolling asynchronously.
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        if (currentBox(box)) {
            result.confirmed = true;
            result.regions.push_back(box);
            return result;
        }
        result.error = L"The control is not visible after scrolling";
        return result;
    }
};

}  // namespace vf
