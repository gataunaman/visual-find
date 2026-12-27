#pragma once
#include "accessible.hpp"
#include "desktop.hpp"
#include "document.hpp"
#include "document_reader.hpp"
#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <thread>

namespace vf {

struct NativeReadResult {
    bool supported{};
    bool partial{};
    std::vector<Block> blocks;
    // Parallel to blocks: current clipped screen rectangles when the reader already knows them.
    std::vector<std::vector<Box>> regions;
    // Parallel to blocks for named-control reads: UI Automation control type per block. Empty for
    // TextPattern documents, whose blocks are plain provider text.
    std::vector<int> controlTypes;
    std::wstring error;
};

// Reads a window's UI Automation TextPattern Document as line blocks, and reveals an occurrence by
// cloning its DocumentRange, moving the endpoints in character units, verifying the resulting text,
// and reading fresh screen rectangles after scrolling. One instance is owned by one worker thread.
class NativeTextReader {
    detail::Com<IUIAutomation> automation_;
    detail::Com<IUIAutomationTextRange> document_;
    detail::Com<IUIAutomationElement> documentElement_;
    HWND target_{};
    RECT monitor_{};
    Id documentRevision_{1};
    std::wstring text_;
    std::size_t totalUnits_{};
    std::vector<Block> blocks_;
    bool partial_{};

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
        documentElement_.attach(nullptr);
        document_.attach(nullptr);
        automation_.attach(nullptr);
        target_ = nullptr;
        monitor_ = {};
        text_.clear();
        totalUnits_ = 0;
        blocks_.clear();
        partial_ = false;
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
    // Extracts a TextPattern document in bounded character-unit chunks, advancing the range
    // endpoint by its measured unit count and requiring forward progress. Long documents are
    // yielded between batches so reveal/navigation stays responsive on the shared worker.
    bool extractChunked(IUIAutomationTextRange* document, std::wstring& output, std::wstring& error) {
        output.clear();
        constexpr int kChunkCharacters = 2048;
        constexpr std::size_t kYieldEvery = 12;
        constexpr std::size_t kMaxCharacters = 4u * 1024u * 1024u;
        detail::Com<IUIAutomationTextRange> remaining;
        if (FAILED(document->Clone(remaining.put())) || !remaining) {
            error = L"Cannot clone the document range for extraction";
            return false;
        }
        std::size_t chunks = 0;
        for (;;) {
            int request = kChunkCharacters;
            BSTR bstr{};
            HRESULT hr = remaining->GetText(request, &bstr);
            if (FAILED(hr)) {
                if (bstr) SysFreeString(bstr);
                error = L"Cannot read a document chunk";
                return false;
            }
            std::wstring piece(bstr ? bstr : L"", bstr ? SysStringLen(bstr) : 0);
            if (bstr) SysFreeString(bstr);
            if (piece.empty()) break;
            // Avoid splitting a CRLF pair or a surrogate pair across chunks when possible.
            const bool trailingCarriageReturn = piece.back() == L'\r' && piece.size() > 1;
            const wchar_t last = piece.back();
            const bool trailingHighSurrogate = last >= 0xD800 && last <= 0xDBFF && piece.size() > 1;
            if (trailingCarriageReturn || trailingHighSurrogate) {
                request = int(piece.size() - 1);
                BSTR shorter{};
                hr = remaining->GetText(request, &shorter);
                if (SUCCEEDED(hr) && shorter) {
                    piece.assign(shorter, SysStringLen(shorter));
                }
                if (shorter) SysFreeString(shorter);
                if (piece.empty()) break;
            }
            detail::Com<IUIAutomationTextRange> before;
            if (FAILED(remaining->Clone(before.put())) || !before) {
                error = L"Cannot snapshot the chunk range";
                return false;
            }
            const std::size_t units = unitOffset(piece, piece.size());
            int moved{};
            const HRESULT move = remaining->MoveEndpointByUnit(TextPatternRangeEndpoint_Start,
                                                               TextUnit_Character, LONG(units), &moved);
            if (FAILED(move)) {
                error = L"The text provider cannot advance the chunk range";
                return false;
            }
            int relation{};
            if (FAILED(remaining->CompareEndpoints(TextPatternRangeEndpoint_Start, before.get(),
                                                   TextPatternRangeEndpoint_Start,
                                                   &relation)) || relation <= 0 || moved <= 0) {
                error = L"The text provider returned the same range endpoints repeatedly";
                return false;
            }
            if (moved != int(units)) {
                // Character-unit movement is provider-defined. Never assume a UTF-16 offset maps
                // identically; stop cleanly and report partial extraction instead of duplicating.
                partial_ = true;
                error = L"The text provider did not advance by the requested character units";
                break;
            }
            output += piece;
            if (output.size() > kMaxCharacters) {
                partial_ = true;
                error = L"The document exceeds the bounded extraction size";
                break;
            }
            if (++chunks % kYieldEvery == 0) {
                std::this_thread::yield();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return true;
    }
    struct DocumentCandidate {
        detail::Com<IUIAutomationTextRange> range;
        detail::Com<IUIAutomationElement> element;
        std::wstring text;
    };
    bool findDocument(HWND target, DocumentCandidate& chosen, std::wstring& error) {
        if (!ensureAutomation()) { error = L"UI Automation is unavailable"; return false; }
        detail::Com<IUIAutomationElement> root;
        if (FAILED(automation_->ElementFromHandle(target, root.put())) || !root) {
            error = L"Cannot access the target window";
            return false;
        }
        auto consider = [&](IUIAutomationElement* item, DocumentCandidate& out) {
            detail::Com<IUIAutomationTextPattern> pattern;
            if (FAILED(item->GetCurrentPatternAs(UIA_TextPatternId, IID_IUIAutomationTextPattern,
                                                 reinterpret_cast<void**>(pattern.put()))) || !pattern)
                return false;
            detail::Com<IUIAutomationTextRange> range;
            if (FAILED(pattern->get_DocumentRange(range.put())) || !range) return false;
            std::wstring text;
            std::wstring chunkError;
            if (!extractChunked(range.get(), text, chunkError) || text.empty()) return false;
            if (chunkError.empty() == false) partial_ = true;
            out.range.attach(range.detach());
            out.element.attach(item);
            item->AddRef();
            out.text = std::move(text);
            return true;
        };
        // Prefer the Document provider(s), choosing the largest non-empty document (some apps
        // expose multiple hidden/offscreen documents). Then broaden to any non-empty TextPattern
        // element such as a rich edit control that does not identify itself as Document.
        VARIANT documentType{};
        documentType.vt = VT_I4;
        documentType.lVal = UIA_DocumentControlTypeId;
        detail::Com<IUIAutomationCondition> documents;
        if (FAILED(automation_->CreatePropertyCondition(UIA_ControlTypePropertyId, documentType,
                                                         documents.put())) || !documents) {
            error = L"Cannot query document providers";
            return false;
        }
        detail::Com<IUIAutomationElementArray> found;
        if (FAILED(root->FindAll(TreeScope_Descendants, documents.get(), found.put())) || !found) {
            error = L"Cannot enumerate document providers";
            return false;
        }
        int count{};
        found->get_Length(&count);
        count = std::min(count, 128);
        std::size_t bestSize = 0;
        for (int i = 0; i < count; ++i) {
            detail::Com<IUIAutomationElement> item;
            if (FAILED(found->GetElement(i, item.put())) || !item) continue;
            DocumentCandidate candidate;
            if (!consider(item.get(), candidate)) continue;
            if (candidate.text.size() >= bestSize) {
                bestSize = candidate.text.size();
                chosen = std::move(candidate);
            }
        }
        if (chosen.range) return true;
        detail::Com<IUIAutomationCondition> any;
        if (FAILED(automation_->CreateTrueCondition(any.put())) || !any) {
            error = L"Cannot query text providers";
            return false;
        }
        detail::Com<IUIAutomationElementArray> all;
        if (FAILED(root->FindAll(TreeScope_Descendants, any.get(), all.put())) || !all) {
            error = L"Cannot enumerate text providers";
            return false;
        }
        int allCount{};
        all->get_Length(&allCount);
        allCount = std::min(allCount, 2000);
        for (int i = 0; i < allCount; ++i) {
            detail::Com<IUIAutomationElement> item;
            if (FAILED(all->GetElement(i, item.put())) || !item) continue;
            DocumentCandidate candidate;
            if (!consider(item.get(), candidate)) continue;
            if (candidate.text.size() >= bestSize) {
                bestSize = candidate.text.size();
                chosen = std::move(candidate);
            }
        }
        if (!chosen.range) error = L"No TextPattern document was found";
        return chosen.range.get() != nullptr;
    }

    // Reacquires the document once after an expired/stale range and resolves the enclosing line
    // block by its text and neighbor context. Ties stay ambiguous and never move the selection.
    bool reacquireBlock(const Block& oldBlock, const Hit& oldHit, Block& recoveredBlock,
                        Hit& recoveredHit, std::wstring& error) {
        std::size_t oldIndex = blocks_.size();
        for (std::size_t i = 0; i < blocks_.size(); ++i)
            if (blocks_[i].id == oldBlock.id) { oldIndex = i; break; }
        std::wstring previous, next;
        if (oldIndex > 0) previous = blocks_[oldIndex - 1].normalized;
        if (oldIndex + 1 < blocks_.size()) next = blocks_[oldIndex + 1].normalized;
        const std::wstring expected = oldBlock.normalized.substr(
            std::min<std::size_t>(oldHit.begin, oldBlock.normalized.size()),
            std::min<std::size_t>(oldHit.end, oldBlock.normalized.size()) -
                std::min<std::size_t>(oldHit.begin, oldBlock.normalized.size()));
        if (expected.empty()) { error = L"The occurrence span is empty"; return false; }

        auto read = this->read(target_, monitor_, documentRevision_);
        if (!read.supported || blocks_.empty()) {
            error = L"The document provider expired and could not be reacquired";
            return false;
        }
        std::vector<std::pair<std::size_t, std::uint32_t>> candidates;
        std::vector<std::wstring> excerpts;
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            const Block& block = blocks_[i];
            const std::size_t at = block.normalized.find(expected);
            if (at == std::wstring::npos) continue;
            const wchar_t* left = i > 0 ? blocks_[i - 1].normalized.c_str() : L"";
            const wchar_t* right = i + 1 < blocks_.size() ? blocks_[i + 1].normalized.c_str() : L"";
            const bool contextMatch =
                (previous.empty() || std::wstring(left) == previous) &&
                (next.empty() || std::wstring(right) == next);
            if (block.normalized != oldBlock.normalized && !contextMatch) continue;
            if (block.normalized == oldBlock.normalized || contextMatch ||
                blocks_.size() == 1) {
                candidates.emplace_back(i, static_cast<std::uint32_t>(at));
                const std::size_t cBegin = at > 12 ? at - 12 : 0;
                const std::size_t cEnd = std::min(block.normalized.size(),
                                                  at + expected.size() + 12);
                excerpts.push_back((cBegin ? L"\u2026" : L"") +
                                   block.normalized.substr(cBegin, cEnd - cBegin) +
                                   (cEnd < block.normalized.size() ? L"\u2026" : L""));
            }
        }
        if (candidates.empty()) {
            // Last resort: a unique line with matching adjacent context even if wrapped differently.
            for (std::size_t i = 0; i < blocks_.size(); ++i) {
                const bool leftOk = previous.empty() || (i > 0 && blocks_[i - 1].normalized == previous);
                const bool rightOk = next.empty() || (i + 1 < blocks_.size() && blocks_[i + 1].normalized == next);
                if (!leftOk || !rightOk) continue;
                const std::size_t at = blocks_[i].normalized.find(expected);
                if (at == std::wstring::npos) continue;
                candidates.emplace_back(i, static_cast<std::uint32_t>(at));
                excerpts.push_back(blocks_[i].normalized.substr(
                    at > 12 ? at - 12 : 0,
                    std::min(blocks_[i].normalized.size(), at + expected.size() + 12) -
                        (at > 12 ? at - 12 : 0)));
            }
        }
        if (candidates.size() != 1) {
            error = candidates.empty()
                ? L"The occurrence is no longer in the document after reacquisition"
                : L"Ambiguous occurrence after reacquisition: " + std::to_wstring(candidates.size()) +
                  L" candidates" + (excerpts.empty() ? L"" : L" | " + excerpts.front()) +
                  (excerpts.size() > 1 ? L" | " + excerpts[1] : L"");
            return false;
        }
        const auto [index, offset] = candidates.front();
        recoveredBlock = blocks_[index];
        recoveredHit = Hit{recoveredBlock.id, recoveredBlock.revision, offset,
                           offset + static_cast<std::uint32_t>(expected.size())};
        return true;
    }

    bool coveredByFixedControl(const Box& region) const {
        if (!automation_ || !target_) return false;
        const LONG x = LONG(region.x + region.width / 2.0);
        const LONG y = LONG(region.y + region.height / 2.0);
        const HWND at = WindowFromPoint(POINT{x, y});
        if (at && GetAncestor(at, GA_ROOT) != GetAncestor(target_, GA_ROOT)) return true;
        detail::Com<IUIAutomationElement> element;
        if (FAILED(automation_->ElementFromPoint(POINT{x, y}, element.put())) || !element) return false;
        CONTROLTYPEID type{};
        if (FAILED(element->get_CurrentControlType(&type))) return false;
        switch (type) {
        case UIA_ToolBarControlTypeId:
        case UIA_MenuBarControlTypeId:
        case UIA_HeaderControlTypeId:
        case UIA_HeaderItemControlTypeId:
        case UIA_ButtonControlTypeId:
            return true;
        default:
            return false;
        }
    }
    bool correctiveScroll(bool upward) {
        if (!documentElement_) return false;
        detail::Com<IUIAutomationTreeWalker> walker;
        automation_->get_ControlViewWalker(walker.put());
        detail::Com<IUIAutomationElement> current;
        current.attach(documentElement_.get());
        documentElement_.get()->AddRef();
        const wchar_t* value = nullptr;
        for (int depth = 0; depth < 8 && current; ++depth) {
            detail::Com<IUIAutomationScrollPattern> pattern;
            if (SUCCEEDED(current->GetCurrentPatternAs(UIA_ScrollPatternId, IID_IUIAutomationScrollPattern,
                                                       reinterpret_cast<void**>(pattern.put()))) && pattern) {
                HRESULT hr = pattern->Scroll(ScrollAmount_NoAmount,
                    upward ? ScrollAmount_SmallDecrement : ScrollAmount_SmallIncrement);
                return SUCCEEDED(hr);
            }
            if (!walker) break;
            detail::Com<IUIAutomationElement> parent;
            if (FAILED(walker->GetParentElement(current.get(), parent.put())) || !parent) break;
            current.attach(parent.detach());
        }
        (void)value;
        return false;
    }
    RevealResult revealAttempt(const Hit& hit, bool allowRecovery) {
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
        auto recoverOnce = [&]() -> std::optional<RevealResult> {
            if (!allowRecovery) return std::nullopt;
            const Block oldBlock = *block;
            Block recoveredBlock;
            Hit recoveredHit;
            std::wstring recoveryError;
            if (!reacquireBlock(oldBlock, hit, recoveredBlock, recoveredHit, recoveryError)) {
                RevealResult failed;
                failed.error = recoveryError;
                return failed;
            }
            return revealAttempt(recoveredHit, false);
        };
        const auto source = sourceSpanFor(*block, hit.begin, hit.end);
        if (!source || source->begin > source->end || source->end > block->original.size()) {
            result.error = L"The occurrence does not map to source text";
            return result;
        }
        const auto sourceBegin = source->begin;
        const auto sourceEnd = source->end;
        const std::size_t unitStart = std::size_t(locator->range) + sourceBegin;
        const std::size_t unitEnd = std::size_t(locator->range) + sourceEnd;
        if (unitEnd > totalUnits_) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"The occurrence is outside the document";
            return result;
        }

        detail::Com<IUIAutomationTextRange> range;
        if (FAILED(document_->Clone(range.put())) || !range) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"Cannot clone the document range";
            return result;
        }
        int movedStart{}, movedEnd{};
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character,
                                             LONG(unitStart), &movedStart)) ||
            movedStart != int(unitStart)) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"Cannot position the start of the occurrence";
            return result;
        }
        const long endMove = -long(totalUnits_ - unitEnd);
        if (FAILED(range->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character,
                                             endMove, &movedEnd)) || movedEnd != endMove) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"Cannot position the end of the occurrence";
            return result;
        }
        BSTR bstr{};
        if (FAILED(range->GetText(-1, &bstr)) || !bstr) {
            if (bstr) SysFreeString(bstr);
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"Cannot read the occurrence";
            return result;
        }
        std::wstring actual(bstr, SysStringLen(bstr));
        SysFreeString(bstr);
        const std::wstring expected = block->normalized.substr(hit.begin, hit.end - hit.begin);
        if (normalize(actual) != expected) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"The document changed at that occurrence";
            return result;
        }
        if (FAILED(range->ScrollIntoView(TRUE))) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = L"The provider could not scroll the occurrence into view";
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(160));

        auto currentRectangles = [&](std::vector<Box>& regions, std::wstring& error) -> bool {
            if (!IsWindow(target_) || !IsWindowVisible(target_) || IsIconic(target_)) {
                error = L"The target window is no longer visible";
                return false;
            }
            RECT windowRect{};
            if (!GetWindowRect(target_, &windowRect)) {
                error = L"Cannot read the target window bounds";
                return false;
            }
            RECT clip{std::max<long>(monitor_.left, windowRect.left),
                      std::max<long>(monitor_.top, windowRect.top),
                      std::min<long>(monitor_.right, windowRect.right),
                      std::min<long>(monitor_.bottom, windowRect.bottom)};
            if (clip.right <= clip.left || clip.bottom <= clip.top) {
                error = L"The target window is outside the searched monitor";
                return false;
            }
            if (!rectangles(range.get(), clip, regions)) {
                error = L"The provider returned no current geometry";
                return false;
            }
            if (regions.empty()) {
                // One settling retry for providers that finish scrolling asynchronously.
                std::this_thread::sleep_for(std::chrono::milliseconds(180));
                rectangles(range.get(), clip, regions);
            }
            if (regions.empty()) {
                error = L"The occurrence is not visible after scrolling";
                return false;
            }
            return true;
        };
        std::wstring geometryError;
        if (!currentRectangles(result.regions, geometryError)) {
            if (auto recovered = recoverOnce()) return *recovered;
            result.error = geometryError;
            return result;
        }
        const bool covered = std::any_of(result.regions.begin(), result.regions.end(),
            [&](const Box& region) { return coveredByFixedControl(region); });
        if (covered) {
            // One small corrective move for a fixed toolbar/header covering the match, then
            // re-read text and geometry rather than assuming ScrollIntoView made it visible.
            const double topEdge = result.regions.front().y;
            const bool upward = topEdge < monitor_.top + (monitor_.bottom - monitor_.top) / 3.0;
            if (correctiveScroll(upward)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                result.regions.clear();
                if (!currentRectangles(result.regions, geometryError)) {
                    result.error = geometryError;
                    return result;
                }
                BSTR check{};
                if (SUCCEEDED(range->GetText(-1, &check)) && check) {
                    const std::wstring text(check, SysStringLen(check));
                    SysFreeString(check);
                    if (normalize(text) != expected) {
                        result.regions.clear();
                        result.error = L"The document changed during the corrective move";
                        return result;
                    }
                }
                const bool stillCovered = std::any_of(result.regions.begin(), result.regions.end(),
                    [&](const Box& region) { return coveredByFixedControl(region); });
                if (stillCovered) {
                    result.regions.clear();
                    result.error = L"The occurrence is covered and corrective scrolling did not reveal it";
                    return result;
                }
            }
        }
        result.confirmed = true;
        return result;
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
            DocumentCandidate chosen;
            std::wstring error;
            if (!findDocument(target, chosen, error)) {
                result.error = error;
                return result;
            }
            document_.attach(chosen.range.detach());
            documentElement_.attach(chosen.element.detach());
            text_ = std::move(chosen.text);
            target_ = target;
            monitor_ = monitor;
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
            result.partial = partial_;
            result.blocks = blocks_;
            result.regions.assign(blocks_.size(), {});
            return result;
        } catch (const std::exception& e) {
            reset();
            result.error = L"TextPattern read failed: " + widen(e.what());
            return result;
        }
    }

    RevealResult reveal(const Hit& hit) { return revealAttempt(hit, true); }
};

}  // namespace vf
