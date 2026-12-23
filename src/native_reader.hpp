#pragma once
#include "accessible.hpp"
#include "desktop.hpp"
#include "document.hpp"
#include "document_reader.hpp"
#include <algorithm>
#include <chrono>
#include <thread>

namespace vf {

struct NativeReadResult {
    bool supported{};
    std::vector<Block> blocks;
    std::wstring error;
};

// Reads a window's UI Automation TextPattern Document as line blocks, and reveals an occurrence by
// cloning its DocumentRange, moving the endpoints in character units, verifying the resulting text,
// and reading fresh screen rectangles after scrolling. One instance is owned by one worker thread.
class NativeTextReader {
    detail::Com<IUIAutomation> automation_;
    detail::Com<IUIAutomationTextRange> document_;
    HWND target_{};
    RECT monitor_{};
    Id documentRevision_{1};
    std::wstring text_;
    std::size_t totalUnits_{};
    std::vector<Block> blocks_;

    static std::wstring widen(const char* value) {
        std::wstring result;
        if (value) for (; *value; ++value) result += wchar_t(static_cast<unsigned char>(*value));
        return result;
    }
    static std::size_t unitOffset(const std::wstring& text, std::size_t charOffset) {
        std::size_t units{};
        const std::size_t end = std::min(charOffset, text.size());
        for (std::size_t i = 0; i < end; ++i) {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') continue;
            ++units;
        }
        return units;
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
        document_.attach(nullptr);
        automation_.attach(nullptr);
        target_ = nullptr;
        monitor_ = {};
        text_.clear();
        totalUnits_ = 0;
        blocks_.clear();
    }
    static bool rectangles(IUIAutomationTextRange* range, const RECT& clip, std::vector<Box>& regions) {
        SAFEARRAY* array{};
        if (FAILED(range->GetBoundingRectangles(&array)) || !array) return false;
        VARTYPE type{};
        if (FAILED(SafeArrayGetVartype(array, &type)) || type != VT_R8) { SafeArrayDestroy(array); return false; }
        long lower{}, upper{};
        if (FAILED(SafeArrayGetLBound(array, 1, &lower)) || FAILED(SafeArrayGetUBound(array, 1, &upper))) {
            SafeArrayDestroy(array); return false;
        }
        double* values{};
        if (FAILED(SafeArrayAccessData(array, reinterpret_cast<void**>(&values)))) {
            SafeArrayDestroy(array); return false;
        }
        const long count = upper - lower + 1;
        for (long i = 0; i + 3 < count; i += 4) {
            const double x = values[i], y = values[i + 1], w = values[i + 2], h = values[i + 3];
            if (w <= 0 || h <= 0) continue;
            const double left = std::max(x, double(clip.left)), top = std::max(y, double(clip.top));
            const double right = std::min(x + w, double(clip.right)), bottom = std::min(y + h, double(clip.bottom));
            if (right > left && bottom > top)
                regions.push_back(Box{left, top, right - left, bottom - top});
        }
        SafeArrayUnaccessData(array);
        SafeArrayDestroy(array);
        return true;
    }
public:
    bool attached() const { return document_ && target_; }

    NativeReadResult read(HWND target, const RECT& monitor, Id revision = 1) {
        reset();
        NativeReadResult result;
        documentRevision_ = revision;
        if (!target || !IsWindow(target)) { result.error = L"Target window is unavailable"; return result; }
        if (isBrowserWindow(target) || avoidsAccessibility(target) || isDesktopWindow(target)) {
            result.error = L"TextPattern is not used for this target";
            return result;
        }
        try {
            if (!ensureAutomation()) { result.error = L"UI Automation is unavailable"; return result; }
            detail::Com<IUIAutomationElement> root;
            if (FAILED(automation_->ElementFromHandle(target, root.put())) || !root) {
                result.error = L"Cannot access the target window";
                return result;
            }
            VARIANT documentType{};
            documentType.vt = VT_I4;
            documentType.lVal = UIA_DocumentControlTypeId;
            detail::Com<IUIAutomationCondition> documents;
            if (FAILED(automation_->CreatePropertyCondition(UIA_ControlTypePropertyId, documentType,
                                                            documents.put())) || !documents) {
                result.error = L"Cannot query document providers";
                return result;
            }
            detail::Com<IUIAutomationElementArray> found;
            if (FAILED(root->FindAll(TreeScope_Descendants, documents.get(), found.put())) || !found) {
                result.error = L"Cannot enumerate document providers";
                return result;
            }
            int count{};
            found->get_Length(&count);
            count = std::min(count, 128);
            for (int i = 0; i < count && !document_; ++i) {
                detail::Com<IUIAutomationElement> item;
                if (FAILED(found->GetElement(i, item.put())) || !item) continue;
                detail::Com<IUIAutomationTextPattern> pattern;
                if (FAILED(item->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                                     reinterpret_cast<void**>(pattern.put()))) || !pattern)
                    continue;
                detail::Com<IUIAutomationTextRange> range;
                if (FAILED(pattern->get_DocumentRange(range.put())) || !range) continue;
                BSTR bstr{};
                if (FAILED(range->GetText(-1, &bstr)) || !bstr) continue;
                std::wstring text(bstr, SysStringLen(bstr));
                SysFreeString(bstr);
                if (text.empty()) continue;
                document_.attach(range.detach());
                text_ = std::move(text);
                target_ = target;
                monitor_ = monitor;
            }
            if (!document_) {
                result.error = L"No TextPattern document was found";
                return result;
            }
            totalUnits_ = unitOffset(text_, text_.size());
            // Split into line blocks. Empty lines stay out of the index but keep their line number.
            std::size_t pos = 0;
            Id lineNumber = 1;
            while (pos <= text_.size()) {
                std::size_t end = pos;
                while (end < text_.size() && text_[end] != L'\r' && text_[end] != L'\n') ++end;
                if (end > pos) {
                    std::wstring line = text_.substr(pos, end - pos);
                    Block block = makeBlock(lineNumber, 1, documentRevision_, std::move(line),
                                            {RangeRef{1, unitOffset(text_, pos), documentRevision_}});
                    if (!block.normalized.empty()) blocks_.push_back(std::move(block));
                }
                if (end >= text_.size()) break;
                if (text_[end] == L'\r' && end + 1 < text_.size() && text_[end + 1] == L'\n') end += 2;
                else ++end;
                pos = end;
                ++lineNumber;
            }
            result.supported = true;
            result.blocks = blocks_;
            return result;
        } catch (const std::exception& e) {
            reset();
            result.error = L"TextPattern read failed: " + widen(e.what());
            return result;
        }
    }

    RevealResult reveal(const Hit& hit) {
        RevealResult result;
        if (!document_ || !target_) { result.error = L"No document is attached"; return result; }
        const Block* block = nullptr;
        for (const auto& candidate : blocks_) {
            if (candidate.id == hit.block && candidate.revision == hit.revision) { block = &candidate; break; }
        }
        if (!block) { result.error = L"The occurrence is no longer in the document"; return result; }
        if (hit.begin >= hit.end || hit.end > block->normalized.size() ||
            block->originalOffsets.size() != block->normalized.size() + 1) {
            result.error = L"The occurrence span is invalid";
            return result;
        }
        const RangeRef* locator = nullptr;
        for (const auto& location : block->locations) {
            if (const auto* range = std::get_if<RangeRef>(&location)) { locator = range; break; }
        }
        if (!locator) { result.error = L"No text range locator"; return result; }
        const auto sourceBegin = block->originalOffsets[hit.begin];
        const auto sourceEnd = block->originalOffsets[hit.end];
        if (sourceBegin > sourceEnd || sourceEnd > block->original.size()) {
            result.error = L"The occurrence does not map to source text";
            return result;
        }
        const std::size_t unitStart = std::size_t(locator->range) + sourceBegin;
        const std::size_t unitEnd = std::size_t(locator->range) + sourceEnd;
        if (unitEnd > totalUnits_) { result.error = L"The occurrence is outside the document"; return result; }

        detail::Com<IUIAutomationTextRange> range;
        if (FAILED(document_->Clone(range.put())) || !range) {
            result.error = L"Cannot clone the document range";
            return result;
        }
        int movedStart{}, movedEnd{};
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character,
                                             LONG(unitStart), &movedStart)) ||
            movedStart != int(unitStart)) {
            result.error = L"Cannot position the start of the occurrence";
            return result;
        }
        const long endMove = -long(totalUnits_ - unitEnd);
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character,
                                             endMove, &movedEnd)) || movedEnd != endMove) {
            result.error = L"Cannot position the end of the occurrence";
            return result;
        }
        BSTR bstr{};
        if (FAILED(range->GetText(-1, &bstr)) || !bstr) {
            result.error = L"Cannot read the occurrence";
            return result;
        }
        std::wstring actual(bstr, SysStringLen(bstr));
        SysFreeString(bstr);
        const std::wstring expected = block->normalized.substr(hit.begin, hit.end - hit.begin);
        if (normalize(actual) != expected) {
            result.error = L"The document changed at that occurrence";
            return result;
        }
        if (FAILED(range->ScrollIntoView(TRUE))) {
            result.error = L"The provider could not scroll the occurrence into view";
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(160));

        // Verify current geometry after scrolling and clip it to both the window and monitor.
        if (!IsWindow(target_) || !IsWindowVisible(target_) || IsIconic(target_)) {
            result.error = L"The target window is no longer visible";
            return result;
        }
        RECT windowRect{};
        if (!GetWindowRect(target_, &windowRect)) {
            result.error = L"Cannot read the target window bounds";
            return result;
        }
        RECT clip{std::max<long>(monitor_.left, windowRect.left),
                  std::max<long>(monitor_.top, windowRect.top),
                  std::min<long>(monitor_.right, windowRect.right),
                  std::min<long>(monitor_.bottom, windowRect.bottom)};
        if (clip.right <= clip.left || clip.bottom <= clip.top) {
            result.error = L"The target window is outside the searched monitor";
            return result;
        }
        if (!rectangles(range.get(), clip, result.regions)) {
            result.error = L"The provider returned no current geometry";
            return result;
        }
        if (result.regions.empty()) {
            // One settling retry for providers that finish scrolling asynchronously.
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            rectangles(range.get(), clip, result.regions);
        }
        if (result.regions.empty()) {
            result.error = L"The occurrence is not visible after scrolling";
            return result;
        }
        result.confirmed = true;
        return result;
    }
};

}  // namespace vf
