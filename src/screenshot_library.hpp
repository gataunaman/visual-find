#pragma once
// Pure deterministic model for the screenshot library (PLANS.md P4, feature 35).
// No Win32 capture, OCR engine or file system access lives here: callers inject a file probe
// and a recognizer so tests can drive readability/stability and content replacement
// synthetically. Archived content is never treated as a live navigable occurrence.
#include "document.hpp"
#include "search.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vf {

// Viewer transform applied to original image boxes when a stored result is opened.
// `rotation` is clockwise in degrees (0, 90, 180, 270); scale and pan apply afterwards.
struct ViewerTransform {
    int rotation{};
    double scale{1.0};
    double panX{}, panY{};
    bool operator==(const ViewerTransform&) const = default;
};

inline Box viewerTransformBox(Box b, int imageWidth, int imageHeight,
                              const ViewerTransform& view) {
    const int rotation = ((view.rotation % 360) + 360) % 360;
    double x = 0.0, y = 0.0, w = b.width, h = b.height;
    switch (rotation) {
    case 90:
        x = double(imageHeight) - (b.y + b.height);
        y = b.x;
        w = b.height;
        h = b.width;
        break;
    case 180:
        x = double(imageWidth) - (b.x + b.width);
        y = double(imageHeight) - (b.y + b.height);
        break;
    case 270:
        x = b.y;
        y = double(imageWidth) - (b.x + b.width);
        w = b.height;
        h = b.width;
        break;
    default:
        x = b.x;
        y = b.y;
        break;
    }
    return Box{x * view.scale + view.panX, y * view.scale + view.panY,
               w * view.scale, h * view.scale};
}

// One decoded screenshot, in original image coordinates. Word::line groups recognized lines.
struct RecognizedImage {
    int width{}, height{};
    int orientation{};  // source orientation recorded with the image (degrees clockwise)
    std::vector<Word> words;
};

// What a file probe reports once a queued path is readable. `contentId` is the content
// identity (for example a content hash); equal content behind different paths shares it.
struct ScreenshotFileObservation {
    std::uint64_t size{};
    std::string contentId;
    bool operator==(const ScreenshotFileObservation&) const = default;
};

using ScreenshotProbe =
    std::function<std::optional<ScreenshotFileObservation>(const std::string& path)>;
using ScreenshotRecognizer =
    std::function<std::optional<RecognizedImage>(const std::string& path,
                                                 const ScreenshotFileObservation& file)>;

// In-memory tables: Images, Paths, Blocks and Words.
struct ScreenshotImage {
    Id image{};
    std::string contentId;
    Id recognitionRevision{};
    int width{}, height{};
    int orientation{};
    std::uint64_t importedTick{};
};

struct ScreenshotPath {
    Id pathId{};
    std::string path;
    Id image{};
    std::uint64_t firstSeenTick{}, lastVerifiedTick{};
    std::uint64_t revision{1};
};

struct ScreenshotBlock {
    Id block{}, image{}, revision{};
    Block content;                // normalized block text used by literal search
    std::vector<Word> words;      // original image coordinates, grouped from one recognized line
    Box originalBounds{};         // union of the line's words in original image coordinates
};

struct ScreenshotWord {
    Id word{}, image{}, block{};
    std::wstring text;
    Box bounds;                   // original image coordinates
    unsigned line{};
};

struct ScreenshotHit {
    Id image{};
    Id block{};
    Id revision{};
    std::uint32_t begin{}, end{};  // half-open span in the block's normalized text
    std::wstring matchedText;      // original source spelling covered by the span
    std::vector<std::string> paths;  // current paths that resolve to this image
    Box bounds;                    // viewer coordinates
    std::vector<Box> regions;      // per-word viewer boxes
};

struct ScreenshotImportItem {
    Id job{};
    std::string folder;
    std::string path;
    std::uint64_t enqueuedTick{};
    std::optional<ScreenshotFileObservation> observed;
    std::uint64_t lastChangeTick{};
    int consecutiveObservations{};
    int decodeAttempts{};
};

struct ScreenshotPumpResult {
    int observed{};
    int waiting{};
    int decoded{};
    int committed{};
    int failed{};
    int reusedContent{};
    std::vector<Id> importedJobs;
};

class ScreenshotLibrary {
    std::uint64_t stabilityTicks_;
    Id recognitionRevision_;
    Id nextJobId_{1}, nextImageId_{1}, nextBlockId_{1}, nextWordId_{1}, nextPathId_{1};
    Id nextBlockRevision_{1};
    ViewerTransform viewer_;
    std::vector<std::string> folders_;
    std::vector<ScreenshotImportItem> queue_;
    std::vector<ScreenshotImage> images_;
    std::vector<ScreenshotPath> paths_;
    std::vector<ScreenshotBlock> blocks_;
    std::vector<ScreenshotWord> words_;
    // Literal substring index: bigram -> block ids in insertion order. Short queries search
    // these postings and then verify with wstring::find, so "tt" matches inside "battery".
    std::unordered_map<std::wstring, std::vector<Id>> bigrams_;
    std::unordered_map<Id, std::size_t> blockIndex_;
    std::uint64_t recognitions_{};

    const ScreenshotImage* findImage(Id image) const {
        for (const auto& entry : images_) if (entry.image == image) return &entry;
        return nullptr;
    }
    ScreenshotImage* findImage(Id image) {
        for (auto& entry : images_) if (entry.image == image) return &entry;
        return nullptr;
    }
    const ScreenshotImage* findImageByContent(const std::string& contentId) const {
        for (const auto& entry : images_)
            if (entry.contentId == contentId && entry.recognitionRevision == recognitionRevision_)
                return &entry;
        return nullptr;
    }
    std::size_t pathIndex(const std::string& path) const {
        for (std::size_t i = 0; i < paths_.size(); ++i)
            if (paths_[i].path == path) return i;
        return paths_.size();
    }
    const ScreenshotBlock* findBlock(Id id) const {
        const auto found = blockIndex_.find(id);
        return found == blockIndex_.end() ? nullptr : &blocks_[found->second];
    }
    bool isReferenced(Id image) const {
        for (const auto& p : paths_) if (p.image == image) return true;
        return false;
    }
    std::vector<std::string> pathsForImage(Id image) const {
        std::vector<std::string> result;
        for (const auto& p : paths_) if (p.image == image) result.push_back(p.path);
        return result;
    }
    void indexBlock(Id blockId, const std::wstring& normalized) {
        for (std::size_t i = 0; i + 1 < normalized.size(); ++i) {
            std::wstring gram = normalized.substr(i, 2);
            auto& posting = bigrams_[gram];
            if (posting.empty() || posting.back() != blockId) posting.push_back(blockId);
        }
    }
    void attachOrRetargetPath(const std::string& path, Id image, std::uint64_t tick) {
        const std::size_t found = pathIndex(path);
        if (found < paths_.size()) {
            ScreenshotPath& entry = paths_[found];
            if (entry.image != image) {
                entry.image = image;
                ++entry.revision;
            }
            entry.lastVerifiedTick = tick;
            return;
        }
        ScreenshotPath entry;
        entry.pathId = nextPathId_++;
        entry.path = path;
        entry.image = image;
        entry.firstSeenTick = tick;
        entry.lastVerifiedTick = tick;
        entry.revision = 1;
        paths_.push_back(std::move(entry));
    }

    void commitRecognition(const std::string& path, const ScreenshotFileObservation& file,
                           const RecognizedImage& recognized, std::uint64_t tick) {
        // Reuse blocks/words already stored for identical content and recognition revision.
        if (const ScreenshotImage* existing = findImageByContent(file.contentId)) {
            attachOrRetargetPath(path, existing->image, tick);
            return;
        }
        ScreenshotImage image;
        image.image = nextImageId_++;
        image.contentId = file.contentId;
        image.recognitionRevision = recognitionRevision_;
        image.width = recognized.width;
        image.height = recognized.height;
        image.orientation = recognized.orientation;
        image.importedTick = tick;
        const Id imageId = image.image;
        images_.push_back(std::move(image));

        // Group words by recognized line number; preserve input order inside each line.
        std::vector<unsigned> lineOrder;
        std::unordered_map<unsigned, std::vector<const Word*>> byLine;
        for (const auto& word : recognized.words) {
            if (word.text.empty() || word.bounds.width <= 0 || word.bounds.height <= 0) continue;
            if (byLine.find(word.line) == byLine.end()) lineOrder.push_back(word.line);
            byLine[word.line].push_back(&word);
        }
        std::sort(lineOrder.begin(), lineOrder.end());
        for (unsigned line : lineOrder) {
            const auto& lineWords = byLine[line];
            if (lineWords.empty()) continue;
            std::wstring text;
            ScreenshotBlock record;
            record.block = nextBlockId_++;
            record.image = imageId;
            record.revision = nextBlockRevision_++;
            for (const Word* word : lineWords) {
                if (!text.empty()) text += L' ';
                text += word->text;
                Word stored = *word;
                stored.line = line;
                if (record.words.empty()) record.originalBounds = stored.bounds;
                else record.originalBounds = unite(record.originalBounds, stored.bounds);
                record.words.push_back(stored);
                ScreenshotWord row;
                row.word = nextWordId_++;
                row.image = imageId;
                row.block = record.block;
                row.text = stored.text;
                row.bounds = stored.bounds;
                row.line = line;
                words_.push_back(std::move(row));
            }
            std::vector<Locator> locators;
            locators.push_back(VisualRef{imageId, record.block,
                                         static_cast<std::int64_t>(std::llround(record.originalBounds.x)),
                                         static_cast<std::int64_t>(std::llround(record.originalBounds.y)),
                                         static_cast<int>(std::llround(record.originalBounds.width)),
                                         static_cast<int>(std::llround(record.originalBounds.height))});
            record.content = makeBlock(record.block, imageId, record.revision, text,
                                       std::move(locators));
            const std::wstring normalized = record.content.normalized;
            const Id blockId = record.block;
            blockIndex_.emplace(blockId, blocks_.size());
            blocks_.push_back(std::move(record));
            indexBlock(blockId, normalized);
        }
        attachOrRetargetPath(path, imageId, tick);
    }

    std::vector<ScreenshotHit> hitsForBlock(const ScreenshotBlock& block, const std::wstring& needle,
                                            bool currentOnly) const {
        std::vector<ScreenshotHit> result;
        const ScreenshotImage* image = findImage(block.image);
        if (!image) return result;
        if (currentOnly && !isReferenced(block.image)) return result;
        const std::vector<std::string> paths = pathsForImage(block.image);
        if (paths.empty()) return result;
        const std::wstring& normalized = block.content.normalized;
        std::size_t pos = 0;
        while ((pos = normalized.find(needle, pos)) != std::wstring::npos) {
            const std::size_t begin = pos;
            const std::size_t end = pos + needle.size();
            ScreenshotHit hit;
            hit.image = block.image;
            hit.block = block.block;
            hit.revision = block.revision;
            hit.begin = static_cast<std::uint32_t>(begin);
            hit.end = static_cast<std::uint32_t>(end);
            hit.paths = paths;
            hit.matchedText = sourceText(block.content, hit.begin, hit.end);
            // Map the normalized span onto overlapping word boxes in original image coords.
            std::wstring built;
            std::vector<std::pair<std::size_t, std::size_t>> wordSpans;
            for (const auto& word : block.words) {
                const std::wstring nw = normalize(word.text);
                if (nw.empty()) { wordSpans.push_back({built.size(), built.size()}); continue; }
                if (!built.empty()) built += L' ';
                const std::size_t wb = built.size();
                built += nw;
                wordSpans.push_back({wb, built.size()});
            }
            bool haveOriginal = false;
            Box original{};
            for (std::size_t i = 0; i < block.words.size(); ++i) {
                const auto [wb, we] = wordSpans[i];
                if (wb >= we || we <= begin || wb >= end) continue;
                if (!haveOriginal) { original = block.words[i].bounds; haveOriginal = true; }
                else original = unite(original, block.words[i].bounds);
                hit.regions.push_back(viewerTransformBox(block.words[i].bounds, image->width,
                                                         image->height, viewer_));
            }
            if (!haveOriginal) {
                original = block.originalBounds;
                hit.regions.push_back(viewerTransformBox(original, image->width, image->height,
                                                         viewer_));
            }
            hit.bounds = viewerTransformBox(original, image->width, image->height, viewer_);
            result.push_back(std::move(hit));
            pos = end;
        }
        return result;
    }

public:
    explicit ScreenshotLibrary(std::uint64_t stabilityTicks = 2, Id recognitionRevision = 1)
        : stabilityTicks_(std::max<std::uint64_t>(1, stabilityTicks)),
          recognitionRevision_(recognitionRevision) {}

    // Viewer state used when stored hits are opened.
    void setViewerTransform(ViewerTransform viewer) {
        const int rotation = ((viewer.rotation % 360) + 360) % 360;
        viewer.rotation = (rotation == 90 || rotation == 180 || rotation == 270) ? rotation : 0;
        if (!(viewer.scale > 0.0)) viewer.scale = 1.0;
        viewer_ = viewer;
    }
    const ViewerTransform& viewerTransform() const { return viewer_; }
    std::uint64_t stabilityTicks() const { return stabilityTicks_; }
    Id recognitionRevision() const { return recognitionRevision_; }
    std::uint64_t recognitions() const { return recognitions_; }

    // Selected folders and the background import queue.
    void selectFolder(const std::string& folder) {
        if (std::find(folders_.begin(), folders_.end(), folder) == folders_.end())
            folders_.push_back(folder);
    }
    const std::vector<std::string>& folders() const { return folders_; }
    Id enqueue(const std::string& folder, const std::string& path, std::uint64_t tick) {
        selectFolder(folder);
        for (const auto& item : queue_)
            if (item.path == path) return item.job;
        ScreenshotImportItem item;
        item.job = nextJobId_++;
        item.folder = folder;
        item.path = path;
        item.enqueuedTick = tick;
        queue_.push_back(std::move(item));
        return queue_.back().job;
    }
    std::size_t enqueueFolder(const std::string& folder, const std::vector<std::string>& files,
                              std::uint64_t tick) {
        std::size_t added = 0;
        for (const auto& path : files) {
            const std::size_t before = queue_.size();
            enqueue(folder, path, tick);
            if (queue_.size() != before) ++added;
        }
        return added;
    }
    const std::vector<ScreenshotImportItem>& queue() const { return queue_; }
    std::size_t queueSize() const { return queue_.size(); }

    // Advances the queue to `tick`. A file must be readable and keep the same size/content
    // observation for at least stabilityTicks() before the recognizer is invoked. New blocks
    // and their literal search entries are committed together.
    ScreenshotPumpResult pump(std::uint64_t tick, const ScreenshotProbe& probe,
                              const ScreenshotRecognizer& recognize) {
        ScreenshotPumpResult result;
        std::vector<ScreenshotImportItem> pending;
        pending.reserve(queue_.size());
        for (auto& item : queue_) {
            const std::optional<ScreenshotFileObservation> file = probe ? probe(item.path)
                                                                        : std::nullopt;
            if (!file) {
                // Not readable (or vanished): discard stability evidence and keep waiting.
                item.observed.reset();
                item.consecutiveObservations = 0;
                ++result.waiting;
                pending.push_back(std::move(item));
                continue;
            }
            ++result.observed;
            if (!item.observed || !(*item.observed == *file)) {
                item.observed = file;
                item.lastChangeTick = tick;
                item.consecutiveObservations = 1;
                ++result.waiting;
                pending.push_back(std::move(item));
                continue;
            }
            ++item.consecutiveObservations;
            if (tick < item.lastChangeTick + stabilityTicks_ ||
                item.consecutiveObservations < 2) {
                ++result.waiting;
                pending.push_back(std::move(item));
                continue;
            }
            // Readable and stable: decode/recognize now.
            ++item.decodeAttempts;
            if (findImageByContent(file->contentId)) {
                commitRecognition(item.path, *file, RecognizedImage{}, tick);
                ++result.decoded;
                ++result.committed;
                ++result.reusedContent;
                result.importedJobs.push_back(item.job);
                continue;  // recognized lines already stored once for this content
            }
            const std::optional<RecognizedImage> recognized =
                recognize ? recognize(item.path, *file) : std::nullopt;
            ++recognitions_;
            if (!recognized || recognized->width <= 0 || recognized->height <= 0) {
                ++result.failed;
                item.observed.reset();
                item.consecutiveObservations = 0;
                pending.push_back(std::move(item));
                continue;
            }
            commitRecognition(item.path, *file, *recognized, tick);
            ++result.decoded;
            ++result.committed;
            result.importedJobs.push_back(item.job);
        }
        queue_ = std::move(pending);
        return result;
    }

    // Renames a stored path while keeping its image association. Refuses to overwrite another
    // existing path so no image becomes ambiguously reachable.
    bool renamePath(const std::string& oldPath, const std::string& newPath, std::uint64_t tick) {
        const std::size_t found = pathIndex(oldPath);
        if (found >= paths_.size()) return false;
        if (oldPath == newPath) {
            paths_[found].lastVerifiedTick = tick;
            return true;
        }
        if (pathIndex(newPath) < paths_.size()) return false;
        paths_[found].path = newPath;
        paths_[found].lastVerifiedTick = tick;
        ++paths_[found].revision;
        return true;
    }

    // Literal substring search over Blocks. `currentOnly` restricts results to images still
    // reachable from a current path, so archived content is never presented as a current hit.
    std::vector<ScreenshotHit> search(const std::wstring& query, bool currentOnly = true) const {
        std::vector<ScreenshotHit> results;
        const std::wstring needle = normalize(query);
        if (needle.empty()) return results;
        std::vector<Id> candidates;
        if (needle.size() == 1) {
            for (const auto& block : blocks_) candidates.push_back(block.block);
        } else {
            const std::vector<Id>* best = nullptr;
            for (std::size_t i = 0; i + 1 < needle.size(); ++i) {
                const auto found = bigrams_.find(needle.substr(i, 2));
                if (found == bigrams_.end()) return results;
                if (!best || found->second.size() < best->size()) best = &found->second;
            }
            if (!best) return results;
            candidates = *best;
        }
        for (Id id : candidates) {
            const ScreenshotBlock* block = findBlock(id);
            if (!block) continue;
            if (block->content.normalized.find(needle) == std::wstring::npos) continue;
            auto hits = hitsForBlock(*block, needle, currentOnly);
            for (auto& hit : hits) results.push_back(std::move(hit));
        }
        return results;
    }

    // Transforms an original image box with the current viewer transform (helper for callers
    // that stored their own boxes).
    Box transformOriginal(Id image, const Box& original) const {
        const ScreenshotImage* found = findImage(image);
        if (!found) return {};
        return viewerTransformBox(original, found->width, found->height, viewer_);
    }

    const std::vector<ScreenshotImage>& images() const { return images_; }
    const std::vector<ScreenshotPath>& paths() const { return paths_; }
    const std::vector<ScreenshotBlock>& blocks() const { return blocks_; }
    const std::vector<ScreenshotWord>& words() const { return words_; }
    const ScreenshotImage* image(Id id) const { return findImage(id); }
    const ScreenshotBlock* block(Id id) const { return findBlock(id); }
    bool imageReferenced(Id image) const { return isReferenced(image); }
    std::vector<std::string> pathsFor(Id image) const { return pathsForImage(image); }
    const ScreenshotPath* pathRecord(const std::string& path) const {
        const std::size_t found = pathIndex(path);
        return found < paths_.size() ? &paths_[found] : nullptr;
    }
};

}  // namespace vf
