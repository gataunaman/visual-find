#pragma once
// Pure deterministic model for persistent document indexes (PLANS.md P4, feature 36).
// Source text is keyed by file identity + content revision + extraction config + language;
// visual geometry additionally by render dimensions, zoom and orientation. Saved records hold
// only plain values (no provider locators, element ids or UI Automation references). A live
// target is reacquired by the caller on every open and sample anchors are verified before any
// cached text is reused.
#include "document.hpp"
#include "search.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace vf {

struct ExtractionConfig {
    std::string extractor{"ocr"};
    int version{1};
    bool operator==(const ExtractionConfig&) const = default;
};

struct SourceTextKey {
    std::string fileId;
    std::uint64_t contentRevision{};
    std::string extractionConfig;
    std::string language;
    bool operator==(const SourceTextKey&) const = default;
    std::string encode() const {
        return fileId + "|" + std::to_string(contentRevision) + "|" + extractionConfig + "|" +
               language;
    }
};

struct GeometryKey {
    int renderWidth{}, renderHeight{};
    double zoom{1.0};
    int orientation{};
    bool operator==(const GeometryKey&) const = default;
    std::string encode() const {
        return std::to_string(renderWidth) + "x" + std::to_string(renderHeight) + "@" +
               std::to_string(zoom) + "#" + std::to_string(orientation);
    }
};

// Result of probing the document file. Identity is established only when the file is readable
// and both a stable file id and a content fingerprint are present.
struct FileIdentityProbe {
    std::string path;
    bool readable{true};
    std::string fileId;
    std::uint64_t contentRevision{};
    std::string fingerprint;
    bool established() const {
        return readable && !fileId.empty() && !fingerprint.empty();
    }
};

struct LiveViewport {
    int renderWidth{}, renderHeight{};
    double zoom{1.0};
    int orientation{};
};

// Live target freshly reacquired by the caller before an open. `liveTargetToken` is a
// transient handle and is never copied into saved records.
struct LiveDocument {
    Id liveTargetToken{};
    std::string fileId;
    std::uint64_t contentRevision{};
    std::vector<std::wstring> lines;
    std::vector<Box> boxes;  // frame geometry per line at the current viewport
};

struct SavedAnchor {
    std::size_t blockIndex{};
    std::wstring normalizedText;
    bool operator==(const SavedAnchor&) const = default;
};

struct SavedTextRecord {
    SourceTextKey key;
    std::vector<std::wstring> lines;
    std::size_t blockCount{};
    std::vector<SavedAnchor> anchors;
};

struct SavedGeometryRecord {
    SourceTextKey textKey;
    GeometryKey geometryKey;
    std::vector<Box> boxes;
};

enum class PersistentOpenStatus {
    CacheMiss,                  // identity established, nothing cached; fresh records saved
    NoDocumentIdentity,         // identity could not be established: nothing read or written
    TextReusedGeometryRebuilt,  // verified text reused, geometry rebuilt for the new view
    TextReusedGeometryReused,   // verified text and saved geometry reused
    RejectedContentChanged,     // file content changed: old records rejected, fresh saved
    RejectedAnchorsMismatch,    // cached text failed live anchor verification: old rejected
};

struct PersistentOpenResult {
    PersistentOpenStatus status{PersistentOpenStatus::CacheMiss};
    bool cacheable{};
    bool textReused{};
    bool textVerified{};
    bool geometryReused{};
    bool geometryRebuilt{};
    bool rejectedOld{};
    std::vector<std::wstring> lines;
    std::vector<Box> geometry;
    SourceTextKey textKey;
    GeometryKey geometryKey;
    std::wstring message;
};

inline std::vector<SavedAnchor> sampleDocumentAnchors(const std::vector<std::wstring>& lines,
                                                      std::size_t desired = 3) {
    std::vector<SavedAnchor> anchors;
    const std::size_t count = lines.size();
    if (count == 0 || desired == 0) return anchors;
    const std::size_t samples = std::min(desired, count);
    for (std::size_t i = 0; i < samples; ++i) {
        const std::size_t index = samples == 1 ? 0 : (i * (count - 1)) / (samples - 1);
        if (!anchors.empty() && anchors.back().blockIndex == index) continue;
        anchors.push_back(SavedAnchor{index, normalize(lines[index])});
    }
    return anchors;
}

inline bool verifyDocumentAnchors(const SavedTextRecord& record,
                                  const std::vector<std::wstring>& liveLines) {
    if (record.blockCount != liveLines.size() || record.anchors.empty()) return false;
    for (const auto& anchor : record.anchors) {
        if (anchor.blockIndex >= liveLines.size()) return false;
        if (normalize(liveLines[anchor.blockIndex]) != anchor.normalizedText) return false;
    }
    return true;
}

// Deterministic plain-text serialization of saved records (used to verify that no transient
// live target references or UI Automation handles are persisted).
inline std::string escapeWideForRecord(const std::wstring& text) {
    static const wchar_t* digits = L"0123456789abcdef";
    std::string out;
    for (wchar_t c : text) {
        const unsigned value = static_cast<unsigned>(c);
        out += "\\u";
        out += static_cast<char>(digits[(value >> 12) & 0xF]);
        out += static_cast<char>(digits[(value >> 8) & 0xF]);
        out += static_cast<char>(digits[(value >> 4) & 0xF]);
        out += static_cast<char>(digits[value & 0xF]);
    }
    return out;
}

inline std::string serializeTextRecord(const SavedTextRecord& record) {
    std::string out = "text{key=" + record.key.encode() + ";blocks=" +
                      std::to_string(record.blockCount) + ";anchors=";
    for (const auto& anchor : record.anchors) {
        out += "[" + std::to_string(anchor.blockIndex) + ":" +
               escapeWideForRecord(anchor.normalizedText) + "]";
    }
    out += ";lines=";
    for (const auto& line : record.lines) out += "(" + escapeWideForRecord(line) + ")";
    out += "}";
    return out;
}

inline std::string serializeGeometryRecord(const SavedGeometryRecord& record) {
    std::string out = "geometry{text=" + record.textKey.encode() +
                      ";view=" + record.geometryKey.encode() + ";boxes=";
    for (const auto& box : record.boxes) {
        out += "[" + std::to_string(box.x) + "," + std::to_string(box.y) + "," +
               std::to_string(box.width) + "," + std::to_string(box.height) + "]";
    }
    out += "}";
    return out;
}

class PersistentDocumentIndex {
    struct FileState {
        std::uint64_t contentRevision{};
        std::string fingerprint;
    };
    std::map<std::string, SavedTextRecord> textStore_;
    std::map<std::string, SavedGeometryRecord> geometryStore_;
    std::map<std::string, FileState> fileStates_;

    static std::string geometryRecordKey(const SourceTextKey& textKey,
                                         const GeometryKey& geometryKey) {
        return textKey.encode() + "##" + geometryKey.encode();
    }
    std::size_t eraseFileRecords(const std::string& fileId) {
        std::size_t erased = 0;
        for (auto it = textStore_.begin(); it != textStore_.end();) {
            if (it->second.key.fileId == fileId) { it = textStore_.erase(it); ++erased; }
            else ++it;
        }
        for (auto it = geometryStore_.begin(); it != geometryStore_.end();) {
            if (it->second.textKey.fileId == fileId) {
                it = geometryStore_.erase(it);
                ++erased;
            } else ++it;
        }
        return erased;
    }
    std::size_t eraseTextRecord(const SourceTextKey& textKey) {
        std::size_t erased = 0;
        const std::string encoded = textKey.encode();
        if (textStore_.erase(encoded) > 0) ++erased;
        for (auto it = geometryStore_.begin(); it != geometryStore_.end();) {
            if (it->second.textKey.encode() == encoded) {
                it = geometryStore_.erase(it);
                ++erased;
            } else ++it;
        }
        return erased;
    }
    void storeFresh(const SourceTextKey& textKey, const GeometryKey& geometryKey,
                    const LiveDocument& live, std::size_t anchorSamples) {
        SavedTextRecord text;
        text.key = textKey;
        text.lines = live.lines;
        text.blockCount = live.lines.size();
        text.anchors = sampleDocumentAnchors(live.lines, anchorSamples);
        textStore_[textKey.encode()] = std::move(text);
        SavedGeometryRecord geometry;
        geometry.textKey = textKey;
        geometry.geometryKey = geometryKey;
        geometry.boxes = live.boxes;
        geometryStore_[geometryRecordKey(textKey, geometryKey)] = std::move(geometry);
    }

public:
    // Reopens a document given a fresh file probe and a freshly acquired live target.
    PersistentOpenResult open(const FileIdentityProbe& probe, const LiveViewport& view,
                              const LiveDocument& live, const ExtractionConfig& config,
                              const std::string& language, std::size_t anchorSamples = 3) {
        PersistentOpenResult result;
        result.textKey = SourceTextKey{probe.fileId, probe.contentRevision,
                                       config.extractor + "@" + std::to_string(config.version),
                                       language};
        result.geometryKey = GeometryKey{view.renderWidth, view.renderHeight, view.zoom,
                                         view.orientation};
        if (!probe.established() || live.fileId != probe.fileId ||
            live.contentRevision != probe.contentRevision) {
            // Identity is not established (or the live target is not the probed file): never
            // read or write the cache. The caller still gets the live text and geometry.
            result.status = PersistentOpenStatus::NoDocumentIdentity;
            result.cacheable = false;
            result.lines = live.lines;
            result.geometry = live.boxes;
            result.geometryRebuilt = true;
            result.message = L"document identity not established; cache untouched";
            return result;
        }
        result.cacheable = true;

        // Content replacement at the same file identity invalidates every old record before
        // any lookup, even when the new revision happens to reuse an old cache key shape.
        const auto state = fileStates_.find(probe.fileId);
        if (state != fileStates_.end() &&
            (state->second.contentRevision != probe.contentRevision ||
             state->second.fingerprint != probe.fingerprint)) {
            const std::size_t erased = eraseFileRecords(probe.fileId);
            storeFresh(result.textKey, result.geometryKey, live, anchorSamples);
            fileStates_[probe.fileId] = FileState{probe.contentRevision, probe.fingerprint};
            result.cacheable = true;
            result.rejectedOld = true;
            result.status = PersistentOpenStatus::RejectedContentChanged;
            result.lines = live.lines;
            result.geometry = live.boxes;
            result.geometryRebuilt = true;
            result.message = L"file content changed; rejected " + std::to_wstring(erased) +
                             L" old record(s)";
            return result;
        }
        const std::string textRecordKey = result.textKey.encode();
        const auto cachedText = textStore_.find(textRecordKey);
        if (cachedText != textStore_.end()) {
            const SavedTextRecord record = cachedText->second;
            if (!verifyDocumentAnchors(record, live.lines)) {
                // An installed file changed underneath the same key: reject old results.
                const std::size_t erased = eraseTextRecord(result.textKey);
                result.rejectedOld = true;
                result.status = PersistentOpenStatus::RejectedAnchorsMismatch;
                result.textReused = false;
                result.textVerified = false;
                storeFresh(result.textKey, result.geometryKey, live, anchorSamples);
                fileStates_[probe.fileId] = FileState{probe.contentRevision, probe.fingerprint};
                result.lines = live.lines;
                result.geometry = live.boxes;
                result.geometryRebuilt = true;
                result.message = L"cached text failed anchor verification; rejected " +
                                 std::to_wstring(erased) + L" old record(s)";
                return result;
            }
            // Anchors match: reuse cached text without touching live provider references.
            result.textReused = true;
            result.textVerified = true;
            result.lines = record.lines;
            const std::string geometryKey = geometryRecordKey(result.textKey, result.geometryKey);
            const auto cachedGeometry = geometryStore_.find(geometryKey);
            if (cachedGeometry != geometryStore_.end()) {
                result.geometryReused = true;
                result.geometry = cachedGeometry->second.boxes;
                result.status = PersistentOpenStatus::TextReusedGeometryReused;
                result.message = L"verified text and saved geometry reused";
            } else {
                SavedGeometryRecord geometry;
                geometry.textKey = result.textKey;
                geometry.geometryKey = result.geometryKey;
                geometry.boxes = live.boxes;
                geometryStore_[geometryKey] = std::move(geometry);
                result.geometryRebuilt = true;
                result.geometry = live.boxes;
                result.status = PersistentOpenStatus::TextReusedGeometryRebuilt;
                result.message = L"verified text reused; geometry rebuilt for the current view";
            }
            return result;
        }

        result.status = PersistentOpenStatus::CacheMiss;
        result.message = L"no cached record; fresh extraction saved";
        storeFresh(result.textKey, result.geometryKey, live, anchorSamples);
        fileStates_[probe.fileId] = FileState{probe.contentRevision, probe.fingerprint};
        result.lines = live.lines;
        result.geometry = live.boxes;
        result.geometryRebuilt = true;
        return result;
    }

    std::size_t textRecordCount() const { return textStore_.size(); }
    std::size_t geometryRecordCount() const { return geometryStore_.size(); }
    const SavedTextRecord* cachedText(const SourceTextKey& key) const {
        const auto found = textStore_.find(key.encode());
        return found == textStore_.end() ? nullptr : &found->second;
    }
    const SavedGeometryRecord* cachedGeometry(const SourceTextKey& textKey,
                                              const GeometryKey& geometryKey) const {
        const auto found = geometryStore_.find(geometryRecordKey(textKey, geometryKey));
        return found == geometryStore_.end() ? nullptr : &found->second;
    }
    std::vector<std::string> savedTextKeys() const {
        std::vector<std::string> keys;
        for (const auto& [key, record] : textStore_) { (void)record; keys.push_back(key); }
        return keys;
    }
    std::vector<std::string> savedGeometryKeys() const {
        std::vector<std::string> keys;
        for (const auto& [key, record] : geometryStore_) { (void)record; keys.push_back(key); }
        return keys;
    }
};

}  // namespace vf
