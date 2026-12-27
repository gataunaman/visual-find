// Standalone deterministic tests for PLANS.md P4 features 35-39:
//   35 screenshot library, 36 persistent document indexes, 37 previously seen screens,
//   38 search by visual example, 39 search by meaning.
// Synthetic fixtures only: no desktop, OCR engine, file system or network access.
#include "../src/persistent_index.hpp"
#include "../src/screen_history.hpp"
#include "../src/screenshot_library.hpp"
#include "../src/semantic_search.hpp"
#include "../src/visual_example.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace vf;

static int failures = 0;
static int total = 0;

static void check(bool condition, const std::string& name) {
    ++total;
    if (condition) {
        std::cout << "PASS " << name << '\n';
    } else {
        ++failures;
        std::cout << "FAIL " << name << '\n';
    }
}

static bool approx(double a, double b, double eps = 1e-6) {
    return std::fabs(a - b) <= eps;
}

static bool boxApprox(const Box& a, const Box& b, double eps = 1e-6) {
    return approx(a.x, b.x, eps) && approx(a.y, b.y, eps) &&
           approx(a.width, b.width, eps) && approx(a.height, b.height, eps);
}

// ---------------------------------------------------------------------------------------------
// Feature 35 - screenshot library
// ---------------------------------------------------------------------------------------------

struct FakeFile {
    bool readable{true};
    std::uint64_t size{100};
    std::string contentId;
    RecognizedImage image;
};

struct FakeFileSystem {
    std::map<std::string, FakeFile> files;
    int recognizeCalls{};
};

static Word testWord(const wchar_t* text, double x, double y, double w, double h, unsigned line) {
    return Word{text, Box{x, y, w, h}, line};
}

static void testScreenshotLibrary() {
    std::cout << "-- feature 35: screenshot library --\n";
    FakeFileSystem fs;
    FakeFile battery;
    battery.size = 100;
    battery.contentId = "sha:battery";
    battery.image.width = 200;
    battery.image.height = 100;
    battery.image.orientation = 0;
    battery.image.words = {
        testWord(L"Battery", 10, 20, 60, 16, 0),
        testWord(L"saver", 75, 20, 45, 16, 0),
        testWord(L"Turbo", 10, 50, 40, 16, 1),
        testWord(L"mode", 55, 50, 35, 16, 1),
    };
    fs.files["C:/shots/alpha.png"] = battery;
    fs.files["C:/shots/beta.png"] = battery;

    ScreenshotLibrary library(/*stabilityTicks=*/2, /*recognitionRevision=*/1);
    ScreenshotProbe probe = [&](const std::string& path) -> std::optional<ScreenshotFileObservation> {
        const auto found = fs.files.find(path);
        if (found == fs.files.end() || !found->second.readable) return std::nullopt;
        return ScreenshotFileObservation{found->second.size, found->second.contentId};
    };
    ScreenshotRecognizer recognize = [&](const std::string& path,
                                         const ScreenshotFileObservation& file)
        -> std::optional<RecognizedImage> {
        ++fs.recognizeCalls;
        const auto found = fs.files.find(path);
        if (found == fs.files.end() || !found->second.readable ||
            found->second.contentId != file.contentId)
            return std::nullopt;
        return found->second.image;
    };

    check(library.enqueueFolder("C:/shots", {"C:/shots/alpha.png"}, 0) == 1 &&
          library.folders().size() == 1 && library.folders()[0] == "C:/shots" &&
          library.queueSize() == 1,
          "enqueue selected folder seeds the background import queue");

    auto pump1 = library.pump(0, probe, recognize);
    check(pump1.observed == 1 && pump1.waiting == 1 && pump1.decoded == 0 &&
          fs.recognizeCalls == 0 && library.queueSize() == 1,
          "first readable observation records size/content and does not decode yet");
    auto pump2 = library.pump(1, probe, recognize);
    check(pump2.waiting == 1 && fs.recognizeCalls == 0,
          "file still inside the stability window is not decoded");
    // The file changes (size grows) before it was stable: stability evidence resets.
    fs.files["C:/shots/alpha.png"].size = 101;
    auto pump3 = library.pump(2, probe, recognize);
    check(pump3.waiting == 1 && fs.recognizeCalls == 0,
          "changing file resets stability and delays decoding");
    auto pump4 = library.pump(3, probe, recognize);
    check(pump4.waiting == 1 && fs.recognizeCalls == 0,
          "changed file must remain stable for the full window");
    auto pump5 = library.pump(4, probe, recognize);
    check(pump5.committed == 1 && pump5.decoded == 1 && fs.recognizeCalls == 1 &&
          library.queueSize() == 0,
          "file readable and stable is decoded and committed once");

    check(library.images().size() == 1 && library.paths().size() == 1 &&
          library.blocks().size() == 2 && library.words().size() == 4,
          "image, path, block and word tables populated once per recognized line");
    const ScreenshotImage& image = library.images()[0];
    check(image.contentId == "sha:battery" && image.width == 200 && image.height == 100 &&
          image.orientation == 0 && image.recognitionRevision == 1,
          "image records content identity, dimensions, orientation and recognition revision");
    check(library.pathRecord("C:/shots/alpha.png") &&
          library.pathRecord("C:/shots/alpha.png")->image == image.image &&
          library.pathRecord("C:/shots/alpha.png")->firstSeenTick == 4,
          "path table maps the imported path to the image");
    check(library.blocks()[0].content.normalized == L"battery saver" &&
          library.blocks()[1].content.normalized == L"turbo mode" &&
          library.blocks()[0].words.size() == 2 &&
          boxApprox(library.blocks()[0].words[0].bounds, Box{10, 20, 60, 16}) &&
          boxApprox(library.blocks()[0].words[1].bounds, Box{75, 20, 45, 16}),
          "recognized lines stored with word boxes in original image coordinates");
    check(library.words()[0].text == L"Battery" && library.words()[0].block == library.blocks()[0].block &&
          boxApprox(library.words()[0].bounds, Box{10, 20, 60, 16}) &&
          library.words()[0].image == image.image,
          "words table keeps original-coordinate boxes next to its block/image keys");

    // Duplicate file under another name: separate path, same content identity, stored once.
    check(library.enqueueFolder("C:/shots", {"C:/shots/beta.png"}, 10) == 1,
          "same screenshot can be queued under a second name");
    library.pump(10, probe, recognize);
    library.pump(11, probe, recognize);
    auto duplicate = library.pump(12, probe, recognize);
    check(duplicate.committed == 1 && duplicate.reusedContent == 1 && fs.recognizeCalls == 1 &&
          library.images().size() == 1 && library.paths().size() == 2 &&
          library.blocks().size() == 2 && library.words().size() == 4,
          "duplicate files are separate paths to one image whose lines are stored once");

    auto saver = library.search(L"saver");
    check(saver.size() == 1 && saver[0].paths.size() == 2 &&
          saver[0].paths[0] == "C:/shots/alpha.png" &&
          saver[0].paths[1] == "C:/shots/beta.png" &&
          saver[0].matchedText == L"saver" &&
          boxApprox(saver[0].bounds, Box{75, 20, 45, 16}),
          "search hits name both current paths and report original word geometry");

    // Literal substring behavior, including queries shorter than a token.
    auto shortHit = library.search(L"tt");
    check(shortHit.size() == 1 && shortHit[0].begin == 2 && shortHit[0].end == 4 &&
          shortHit[0].matchedText == L"tt" && shortHit[0].paths.size() == 2,
          "short two-character query matches literally inside a word");
    auto caseHit = library.search(L"AT");
    check(caseHit.size() == 1 && caseHit[0].begin == 1 && caseHit[0].end == 3,
          "literal search is case-insensitive via normalization");
    auto crossWord = library.search(L"ry s");
    check(crossWord.size() == 1 && crossWord[0].matchedText == L"ry s" &&
          boxApprox(crossWord[0].bounds, Box{10, 20, 110, 16}) &&
          crossWord[0].regions.size() == 2,
          "literal query spanning words reports both word regions");
    check(library.search(L"zz").empty(),
          "absent literal substring returns no hits");
    auto single = library.search(L"o");
    check(single.size() == 2 && single[0].block == library.blocks()[1].block,
          "single-character literal query finds every occurrence in a block");

    // Viewer orientation/scale/pan applied to original boxes.
    library.setViewerTransform(ViewerTransform{90, 1.5, 10.0, 20.0});
    auto rotated = library.search(L"saver");
    check(rotated.size() == 1 &&
          boxApprox(rotated[0].bounds, Box{106, 132.5, 24, 67.5}) &&
          rotated[0].regions.size() == 1 &&
          boxApprox(rotated[0].regions[0], Box{106, 132.5, 24, 67.5}),
          "viewer 90-degree rotation, scale and pan transform original word boxes");
    library.setViewerTransform(ViewerTransform{180, 1.0, 0.0, 0.0});
    auto flipped = library.search(L"saver");
    check(flipped.size() == 1 && boxApprox(flipped[0].bounds, Box{80, 64, 45, 16}),
          "viewer 180-degree rotation flips boxes inside image dimensions");
    library.setViewerTransform(ViewerTransform{270, 1.0, 5.0, 7.0});
    auto quarter = library.search(L"saver");
    // rot270 of word box {75,20,45,16}: x' = y = 20, y' = W - (x + w) = 200 - 120 = 80,
    // w = 16, h = 45; pan adds (5, 7).
    check(quarter.size() == 1 && boxApprox(quarter[0].bounds, Box{25, 87, 16, 45}),
          "viewer 270-degree rotation with pan transforms boxes");
    library.setViewerTransform(ViewerTransform{});

    // Rename one path; the image association survives and the old name is gone.
    check(!library.renamePath("C:/shots/missing.png", "C:/shots/x.png", 20) &&
          !library.renamePath("C:/shots/alpha.png", "C:/shots/beta.png", 20),
          "rename refuses unknown sources and refuses to overwrite an existing path");
    check(library.renamePath("C:/shots/alpha.png", "C:/shots/alpha-renamed.png", 20) &&
          library.pathRecord("C:/shots/alpha.png") == nullptr &&
          library.pathRecord("C:/shots/alpha-renamed.png") != nullptr &&
          library.paths().size() == 2 && library.images().size() == 1,
          "renaming one path keeps the shared image and drops the old name");
    auto renamed = library.search(L"saver");
    check(renamed.size() == 1 && renamed[0].paths.size() == 2 &&
          renamed[0].paths[0] == "C:/shots/alpha-renamed.png" &&
          renamed[0].paths[1] == "C:/shots/beta.png",
          "hit resolves through the renamed path and the other duplicate");

    // Replace the other image (beta) with different content: new image row + blocks, old
    // results for beta must disappear.
    FakeFile network;
    network.size = 222;
    network.contentId = "sha:network";
    network.image.width = 320;
    network.image.height = 200;
    network.image.orientation = 90;
    network.image.words = {
        testWord(L"Network", 20, 30, 70, 18, 0),
        testWord(L"settings", 95, 30, 70, 18, 0),
    };
    fs.files["C:/shots/beta.png"] = network;
    library.enqueueFolder("C:/shots", {"C:/shots/beta.png"}, 30);
    library.pump(30, probe, recognize);
    library.pump(31, probe, recognize);
    auto replaced = library.pump(32, probe, recognize);
    check(replaced.committed == 1 && replaced.reusedContent == 0 && fs.recognizeCalls == 2 &&
          library.images().size() == 2 && library.paths().size() == 2 &&
          library.blocks().size() == 3 && library.words().size() == 6,
          "replacement file at an existing path creates a new content image and blocks");
    const ScreenshotPath* betaPath = library.pathRecord("C:/shots/beta.png");
    check(betaPath && library.image(betaPath->image)->width == 320 &&
          library.image(betaPath->image)->height == 200 &&
          library.image(betaPath->image)->orientation == 90,
          "replaced path points at the new image dimensions and orientation");

    auto saverAfterReplace = library.search(L"saver");
    check(saverAfterReplace.size() == 1 && saverAfterReplace[0].paths.size() == 1 &&
          saverAfterReplace[0].paths[0] == "C:/shots/alpha-renamed.png" &&
          boxApprox(saverAfterReplace[0].bounds, Box{75, 20, 45, 16}),
          "old content is still reachable only through the renamed duplicate path");
    auto networkHit = library.search(L"network settings");
    check(networkHit.size() == 1 && networkHit[0].paths.size() == 1 &&
          networkHit[0].paths[0] == "C:/shots/beta.png" &&
          networkHit[0].matchedText == L"Network settings" &&
          boxApprox(networkHit[0].bounds, Box{20, 30, 145, 18}),
          "replacement content yields correct boxes for the new image only");
    auto turboAfterReplace = library.search(L"turbo");
    check(turboAfterReplace.size() == 1 && turboAfterReplace[0].paths.size() == 1 &&
          turboAfterReplace[0].paths[0] == "C:/shots/alpha-renamed.png",
          "replaced path no longer produces stale hits for old text");
    library.setViewerTransform(ViewerTransform{90, 2.0, 0.0, 0.0});
    auto rotatedNew = library.search(L"network settings");
    // new image 320x200, box {20,30,145,18}: rot90 -> x=200-48=152, y=20, w=18, h=145
    check(rotatedNew.size() == 1 &&
          boxApprox(rotatedNew[0].bounds, Box{304, 40, 36, 290}),
          "viewer transform uses the replacement image's own dimensions");
    library.setViewerTransform(ViewerTransform{});

    // Once every path moved to newer content, the old image is archived and yields no hit.
    FakeFile finalFile;
    finalFile.size = 333;
    finalFile.contentId = "sha:final";
    finalFile.image.width = 200;
    finalFile.image.height = 100;
    finalFile.image.words = {testWord(L"Final", 15, 15, 50, 20, 0)};
    fs.files["C:/shots/alpha-renamed.png"] = finalFile;
    library.enqueueFolder("C:/shots", {"C:/shots/alpha-renamed.png"}, 50);
    library.pump(50, probe, recognize);
    library.pump(51, probe, recognize);
    auto finalImport = library.pump(52, probe, recognize);
    check(finalImport.committed == 1 && library.images().size() == 3 &&
          library.paths().size() == 2 && library.blocks().size() == 4 &&
          library.words().size() == 7,
          "second replacement adds image/blocks while keeping one path row per path");
    check(library.search(L"turbo").empty() && library.search(L"battery").empty() &&
          library.search(L"saver").empty(),
          "archived image with no current path produces no stale search hits");
    const Id archivedImage = library.blocks()[0].image;
    check(!library.imageReferenced(archivedImage),
          "old image is retained in the library but marked unreferenced by any path");
    auto finalHit = library.search(L"final");
    check(finalHit.size() == 1 && finalHit[0].paths.size() == 1 &&
          finalHit[0].paths[0] == "C:/shots/alpha-renamed.png",
          "current path resolves only to its replacement content");

    // Readability wait and late import.
    FakeFile missing;
    missing.readable = false;
    fs.files["C:/shots/late.png"] = missing;
    library.enqueueFolder("C:/shots", {"C:/shots/late.png"}, 60);
    auto r1 = library.pump(60, probe, recognize);
    auto r2 = library.pump(61, probe, recognize);
    check(r1.observed == 0 && r1.waiting == 1 && r2.waiting == 1 && library.queueSize() == 1,
          "unreadable file stays queued without being decoded");
    fs.files["C:/shots/late.png"] = FakeFile{true, 444, "sha:late",
        RecognizedImage{100, 80, 0, {testWord(L"Late", 5, 5, 30, 12, 0)}}};
    library.pump(62, probe, recognize);
    library.pump(63, probe, recognize);
    auto late = library.pump(64, probe, recognize);
    check(late.committed == 1 && library.images().size() == 4 && library.queueSize() == 0 &&
          library.search(L"late").size() == 1,
          "file that becomes readable and stable is decoded and committed later");
}

// ---------------------------------------------------------------------------------------------
// Feature 36 - persistent document indexes
// ---------------------------------------------------------------------------------------------

static void testPersistentIndexes() {
    std::cout << "-- feature 36: persistent document indexes --\n";
    PersistentDocumentIndex index;
    const ExtractionConfig config{"ocr", 3};
    const std::string language = "en-US";
    const std::vector<std::wstring> linesV1 = {
        L"Quarterly report", L"Battery saver", L"Total 42"};
    auto boxesFor = [](double zoom, int w, int h, double x, double y, double w0, double h0) {
        std::vector<Box> boxes;
        for (int i = 0; i < 3; ++i)
            boxes.push_back(Box{x, y + i * 30.0 * zoom, w0 * zoom, h0 * zoom});
        (void)w; (void)h;
        return boxes;
    };
    FileIdentityProbe probe;
    probe.path = "C:/docs/report.pdf";
    probe.fileId = "file:doc-42";
    probe.contentRevision = 7;
    probe.fingerprint = "fp:abc";
    LiveViewport view1{800, 600, 1.0, 0};
    LiveDocument live1;
    live1.liveTargetToken = 4711;
    live1.fileId = "file:doc-42";
    live1.contentRevision = 7;
    live1.lines = linesV1;
    live1.boxes = boxesFor(1.0, 800, 600, 10, 20, 300, 20);

    auto miss = index.open(probe, view1, live1, config, language);
    check(miss.status == PersistentOpenStatus::CacheMiss && miss.cacheable &&
          !miss.textReused && !miss.geometryReused && miss.rejectedOld == false &&
          miss.lines == linesV1 && boxApprox(miss.geometry[0], live1.boxes[0]),
          "first open with established identity caches fresh text and geometry");
    check(index.textRecordCount() == 1 && index.geometryRecordCount() == 1 &&
          miss.textKey.fileId == "file:doc-42" && miss.textKey.contentRevision == 7 &&
          miss.textKey.language == "en-US" && miss.textKey.extractionConfig == "ocr@3",
          "source text is keyed by file identity, content revision, extraction config and language");
    check(miss.geometryKey.renderWidth == 800 && miss.geometryKey.renderHeight == 600 &&
          approx(miss.geometryKey.zoom, 1.0) && miss.geometryKey.orientation == 0,
          "geometry key records render dimensions, zoom and orientation");

    // Reopen the same file at another zoom: reuse verified text, rebuild geometry.
    LiveViewport view2{1200, 900, 1.5, 0};
    LiveDocument live2 = live1;
    live2.liveTargetToken = 4712;
    live2.boxes = boxesFor(1.5, 1200, 900, 10, 20, 300, 20);
    auto zoomed = index.open(probe, view2, live2, config, language);
    check(zoomed.status == PersistentOpenStatus::TextReusedGeometryRebuilt &&
          zoomed.cacheable && zoomed.textReused && zoomed.textVerified &&
          zoomed.geometryRebuilt && !zoomed.geometryReused && !zoomed.rejectedOld &&
          zoomed.lines == linesV1 &&
          zoomed.geometry.size() == 3 && boxApprox(zoomed.geometry[0], live2.boxes[0]) &&
          boxApprox(zoomed.geometry[2], live2.boxes[2]),
          "reopen at another zoom reuses verified text and rebuilds geometry");
    check(index.textRecordCount() == 1 && index.geometryRecordCount() == 2,
          "second view adds a geometry record without duplicating source text");
    const SavedGeometryRecord* oldGeometry =
        index.cachedGeometry(miss.textKey, GeometryKey{800, 600, 1.0, 0});
    check(oldGeometry && oldGeometry->boxes.size() == 3 &&
          boxApprox(oldGeometry->boxes[0], live1.boxes[0]),
          "geometry from the earlier view remains available under its own key");

    auto sameView = index.open(probe, view2, live2, config, language);
    check(sameView.status == PersistentOpenStatus::TextReusedGeometryReused &&
          sameView.textReused && sameView.geometryReused && !sameView.geometryRebuilt &&
          index.geometryRecordCount() == 2,
          "reopen at the same view reuses verified text and saved geometry");

    LiveViewport view3{1600, 1200, 2.0, 90};
    LiveDocument live3 = live1;
    live3.boxes = boxesFor(2.0, 1600, 1200, 10, 20, 300, 20);
    auto zoomed3 = index.open(probe, view3, live3, config, language);
    check(zoomed3.status == PersistentOpenStatus::TextReusedGeometryRebuilt &&
          zoomed3.textReused && zoomed3.geometryRebuilt &&
          index.geometryRecordCount() == 3,
          "a different zoom/orientation rebuilds geometry again under a new key");

    // Cache only when document identity can be established.
    FileIdentityProbe anonymous = probe;
    anonymous.fileId.clear();
    LiveDocument liveAnonymous = live1;
    liveAnonymous.fileId.clear();
    const std::size_t textBefore = index.textRecordCount();
    const std::size_t geomBefore = index.geometryRecordCount();
    auto noIdentity = index.open(anonymous, view1, liveAnonymous, config, language);
    check(noIdentity.status == PersistentOpenStatus::NoDocumentIdentity &&
          !noIdentity.cacheable && !noIdentity.textReused && !noIdentity.geometryReused &&
          noIdentity.lines == linesV1 && index.textRecordCount() == textBefore &&
          index.geometryRecordCount() == geomBefore,
          "open without file identity neither reads nor writes the cache");
    FileIdentityProbe noFingerprint = probe;
    noFingerprint.fingerprint.clear();
    auto noFp = index.open(noFingerprint, view1, live1, config, language);
    check(noFp.status == PersistentOpenStatus::NoDocumentIdentity && !noFp.cacheable &&
          index.textRecordCount() == textBefore && index.geometryRecordCount() == geomBefore,
          "missing content fingerprint also prevents caching");

    // Cache text keyed by language and extraction config too.
    auto otherLanguage = index.open(probe, view1, live1, config, "de-DE");
    check(otherLanguage.status == PersistentOpenStatus::CacheMiss &&
          !otherLanguage.textReused && index.textRecordCount() == textBefore + 1,
          "different language uses a separate source text key");
    ExtractionConfig otherConfig{"uia", 1};
    auto otherConfigOpen = index.open(probe, view1, live1, otherConfig, language);
    check(otherConfigOpen.status == PersistentOpenStatus::CacheMiss &&
          !otherConfigOpen.textReused && index.textRecordCount() == textBefore + 2,
          "different extraction configuration uses a separate source text key");

    // Same key but live content differs: anchor verification rejects the old results.
    LiveDocument tampered = live1;
    tampered.lines = {L"Quarterly report", L"Battery saver", L"Total 99"};
    auto rejectedAnchors = index.open(probe, view2, tampered, config, language);
    check(rejectedAnchors.status == PersistentOpenStatus::RejectedAnchorsMismatch &&
          rejectedAnchors.rejectedOld && !rejectedAnchors.textReused &&
          !rejectedAnchors.textVerified && rejectedAnchors.lines == tampered.lines &&
          rejectedAnchors.geometry.size() == tampered.boxes.size(),
          "live anchor sample mismatch rejects old cached text and geometry");
    const auto mainTextKey = miss.textKey;
    check(index.cachedGeometry(mainTextKey, GeometryKey{800, 600, 1.0, 0}) == nullptr &&
          index.cachedGeometry(mainTextKey, GeometryKey{1600, 1200, 2.0, 90}) == nullptr,
          "rejected anchor mismatch removes geometry saved for the old result");
    const SavedTextRecord* freshAfterMismatch = index.cachedText(mainTextKey);
    check(freshAfterMismatch &&
          freshAfterMismatch->lines == tampered.lines &&
          freshAfterMismatch->anchors.size() == 3 &&
          freshAfterMismatch->anchors.back().normalizedText == normalize(L"Total 99"),
          "fresh text and sampled anchors replace the rejected record");

    // Replace the file at the same path: content revision + fingerprint change.
    FileIdentityProbe replaced = probe;
    replaced.contentRevision = 8;
    replaced.fingerprint = "fp:new";
    LiveDocument liveNew;
    liveNew.liveTargetToken = 9001;
    liveNew.fileId = probe.fileId;
    liveNew.contentRevision = 8;
    liveNew.lines = {L"Updated report", L"Solar output", L"Total 99"};
    liveNew.boxes = boxesFor(1.0, 800, 600, 10, 20, 300, 20);
    auto changed = index.open(replaced, view1, liveNew, config, language);
    check(changed.status == PersistentOpenStatus::RejectedContentChanged &&
          changed.rejectedOld && !changed.textReused && changed.lines == liveNew.lines &&
          changed.textKey.contentRevision == 8,
          "replacing the file at the same path rejects old cached results");
    check(index.cachedText(mainTextKey) == nullptr &&
          index.cachedGeometry(mainTextKey, GeometryKey{1200, 900, 1.5, 0}) == nullptr,
          "old content-revision cache entries are gone after replacement");
    check(index.cachedText(changed.textKey) != nullptr &&
          index.cachedText(changed.textKey)->lines == liveNew.lines,
          "fresh replacement text is saved under the new content revision");
    auto reopenedNew = index.open(replaced, view1, liveNew, config, language);
    check(reopenedNew.status == PersistentOpenStatus::TextReusedGeometryReused &&
          reopenedNew.textReused && reopenedNew.geometryReused &&
          reopenedNew.lines == liveNew.lines,
          "reopening the replacement file reuses only its own verified records");

    // Replacing with a different file identity at the same path never reuses old results.
    FileIdentityProbe otherFile = probe;
    otherFile.fileId = "file:doc-99";
    otherFile.contentRevision = 1;
    otherFile.fingerprint = "fp:other";
    LiveDocument liveOther;
    liveOther.fileId = "file:doc-99";
    liveOther.contentRevision = 1;
    liveOther.lines = {L"Different document", L"Other body", L"End"};
    liveOther.boxes = liveNew.boxes;
    auto otherOpen = index.open(otherFile, view1, liveOther, config, language);
    check(otherOpen.status == PersistentOpenStatus::CacheMiss && !otherOpen.textReused &&
          otherOpen.lines == liveOther.lines,
          "a different file identity at the same path is a cache miss, not a reuse");

    // Saved records serialize as plain values with no transient UI Automation references.
    const SavedTextRecord* saved = index.cachedText(changed.textKey);
    check(saved != nullptr, "saved replacement text record exists");
    if (saved) {
        const std::string textBlob = serializeTextRecord(*saved);
        const SavedGeometryRecord* geometry =
            index.cachedGeometry(changed.textKey, GeometryKey{800, 600, 1.0, 0});
        const std::string geometryBlob = geometry ? serializeGeometryRecord(*geometry) : "";
        check(textBlob.find("file:doc-42") != std::string::npos &&
              textBlob.find("uia") == std::string::npos &&
              textBlob.find("4711") == std::string::npos &&
              textBlob.find("9001") == std::string::npos &&
              geometryBlob.find("800x600@1.000000#0") != std::string::npos &&
              geometryBlob.find("9001") == std::string::npos,
              "saved text/geometry records contain only plain keys, text, anchors and boxes");
    }
}

// ---------------------------------------------------------------------------------------------
// Feature 37 - search previously seen screens
// ---------------------------------------------------------------------------------------------

static ScreenObservation historyObs(std::uint64_t t, std::vector<std::wstring> lines,
                                    Id revision, const std::wstring& title = L"Display") {
    ScreenObservation observation;
    observation.timestamp = t;
    observation.appLabel = L"Settings";
    observation.sourceRevision = revision;
    observation.lines = std::move(lines);
    observation.context.appLabel = L"Settings";
    observation.context.windowTitle = title;
    observation.context.targetId = L"win:display-1";
    observation.context.viewport = Box{0, 0, 1280, 720};
    observation.context.capturedRevision = revision;
    return observation;
}

static void testScreenHistory() {
    std::cout << "-- feature 37: search previously seen screens --\n";
    ScreenHistory history;
    const std::vector<std::wstring> viewA = {L"Display", L"Adjust brightness", L"Night light"};
    const std::vector<std::wstring> viewB = {L"Display", L"Adjust contrast", L"Night light"};
    const std::uint64_t minute = 60000;
    // Keep one view unchanged for five minutes with repeated stable observations.
    for (int i = 0; i <= 5; ++i) {
        const auto outcome = history.observe(historyObs(i * minute, viewA, 1));
        if (i == 0) check(outcome == ObserveOutcome::NewIntervalNewVersion,
                          "first stable observation opens the first interval and version");
        else if (i == 5) check(outcome == ObserveOutcome::Extended,
                               "unchanged neighboring observations collapse into the open interval");
    }
    check(history.intervalCount() == 1 && history.versionCount() == 1 &&
          history.intervals()[0].firstSeen == 0 &&
          history.intervals()[0].lastSeen == 5 * minute &&
          history.intervals()[0].lastSeen - history.intervals()[0].firstSeen == 300000 &&
          history.intervals()[0].observationCount == 6,
          "five minutes unchanged is one interval with first-seen/last-seen timestamps");

    // Unstable and out-of-order observations are ignored.
    auto unstable = history.observe(historyObs(5 * minute + 100, viewB, 2), /*stable=*/false);
    check(unstable == ObserveOutcome::IgnoredUnstable && history.intervalCount() == 1 &&
          history.versionCount() == 1,
          "unstable observation does not split or extend history");

    // Modify a single line: meaningful edit creates a new interval and content version.
    auto edit = history.observe(historyObs(5 * minute + 10000, viewB, 2));
    check(edit == ObserveOutcome::NewIntervalNewVersion && history.intervalCount() == 2 &&
          history.versionCount() == 2,
          "single-line edit creates a new chronological interval and content version");
    auto editAgain = history.observe(historyObs(5 * minute + 20000, viewB, 2));
    check(editAgain == ObserveOutcome::Extended && history.intervalCount() == 2 &&
          history.intervals()[1].firstSeen == 5 * minute + 10000 &&
          history.intervals()[1].lastSeen == 5 * minute + 20000,
          "unchanged observations of the edited view extend its interval");

    // Return to the original view: third interval, no new content version.
    auto back = history.observe(historyObs(5 * minute + 30000, viewA, 3));
    check(back == ObserveOutcome::NewIntervalSameVersion && history.intervalCount() == 3 &&
          history.versionCount() == 2,
          "returning to the original view opens a third interval mapped to the first version");
    auto backAgain = history.observe(historyObs(5 * minute + 40000, viewA, 3));
    check(backAgain == ObserveOutcome::Extended && history.intervalCount() == 3 &&
          history.intervals()[2].version == history.intervals()[0].version &&
          history.intervals()[1].version != history.intervals()[0].version,
          "returned view interval extends while distinct content versions stay two");
    check(history.versionCount() == 2 && history.intervals().size() == 3 &&
          history.intervals()[0].firstSeen < history.intervals()[1].firstSeen &&
          history.intervals()[1].firstSeen < history.intervals()[2].firstSeen &&
          history.intervals()[2].lastSeen == 5 * minute + 40000,
          "three chronological intervals and two distinct content versions");

    // Whitespace-only difference is not a meaningful edit.
    auto spacing = history.observe(historyObs(5 * minute + 50000,
                                              {L"Display ", L" Adjust   brightness", L"Night light"},
                                              3));
    check(spacing == ObserveOutcome::Extended && history.intervalCount() == 3 &&
          history.versionCount() == 2,
          "whitespace-only change collapses into the open interval");
    auto outOfOrder = history.observe(historyObs(1000, viewB, 2));
    check(outOfOrder == ObserveOutcome::IgnoredOutOfOrder && history.intervalCount() == 3,
          "out-of-order timestamp is ignored");
    check(history.intervals()[0].appLabel == L"Settings" &&
          history.intervals()[0].sourceRevision == 1 &&
          history.intervals()[1].sourceRevision == 2 &&
          history.intervals()[2].sourceRevision == 3 &&
          history.versions()[0].lines == viewA && history.versions()[1].lines == viewB,
          "application label and source revision are stored alongside text");

    // History search opens recorded context; live lookup is offered separately.
    std::vector<LiveTarget> liveTargets = {
        LiveTarget{L"win:display-1", L"Settings", L"Display", viewB, 9, true}};
    auto brightness = history.search(L"brightness", liveTargets);
    check(brightness.size() == 2 &&
          brightness[0].interval == history.intervals()[0].interval &&
          brightness[1].interval == history.intervals()[2].interval &&
          brightness[0].sourceRevision == 1 && brightness[1].sourceRevision == 3 &&
          brightness[0].excerpt.find(L"[brightness]") != std::wstring::npos,
          "history search finds the original view in the first and third intervals only");
    const auto recorded = history.openRecorded(brightness[0]);
    check(recorded && recorded->archived && !recorded->liveNavigation &&
          recorded->appLabel == L"Settings" && recorded->sourceRevision == 1 &&
          recorded->context.windowTitle == L"Display" &&
          recorded->context.targetId == L"win:display-1" &&
          recorded->firstSeen == 0 && recorded->lastSeen == 5 * minute &&
          recorded->lines == viewA,
          "history result opens its recorded context snapshot without live navigation");
    check(brightness[0].live.available && brightness[0].live.targetId == L"win:display-1",
          "search offers a separate live lookup when the recorded target is still available");
    const auto liveOpen = history.openLive(brightness[0], liveTargets);
    check(liveOpen && liveOpen->liveNavigation && liveOpen->revision == 9 &&
          liveOpen->lines == viewB && !liveOpen->phraseStillPresent &&
          liveOpen->targetId == L"win:display-1",
          "live lookup reads the current live target and reports the phrase no longer present");
    liveTargets[0].lines = viewA;
    liveTargets[0].revision = 10;
    const auto liveOpenAgain = history.openLive(brightness[0], liveTargets);
    check(liveOpenAgain && liveOpenAgain->phraseStillPresent &&
          liveOpenAgain->matchedLine == L"Adjust brightness" &&
          liveOpenAgain->revision == 10,
          "live lookup reports the phrase when the live target still contains it");

    liveTargets[0].available = false;
    auto offeredGone = history.search(L"brightness", liveTargets);
    check(offeredGone.size() == 2 && !offeredGone[0].live.available &&
          !history.openLive(offeredGone[0], liveTargets).has_value(),
          "unavailable live target withdraws the live offer and live open fails");
    const auto recordedStill = history.openRecorded(offeredGone[0]);
    check(recordedStill && recordedStill->lines == viewA && !recordedStill->liveNavigation,
          "recorded context still opens after the live target disappears");

    auto contrast = history.search(L"contrast");
    check(contrast.size() == 1 &&
          contrast[0].interval == history.intervals()[1].interval &&
          contrast[0].version == history.versions()[1].version &&
          contrast[0].sourceRevision == 2 && !contrast[0].live.available,
          "search for the edited line returns the middle interval and version only");
    check(history.search(L"missing").empty(),
          "history search returns nothing for text never observed");
}

// ---------------------------------------------------------------------------------------------
// Feature 38 - search by visual example
// ---------------------------------------------------------------------------------------------

struct BgraImage {
    int width{}, height{};
    std::vector<unsigned char> pixels;
    BgraImage(int w, int h) : width(w), height(h), pixels(static_cast<std::size_t>(w) * h * 4, 0) {}
    FrameBuffer view() const { return FrameBuffer{pixels.data(), width, height, 0}; }
    void set(int x, int y, unsigned char luma) {
        if (x < 0 || y < 0 || x >= width || y >= height) return;
        const std::size_t i = (static_cast<std::size_t>(y) * width + x) * 4;
        pixels[i] = luma;
        pixels[i + 1] = luma;
        pixels[i + 2] = luma;
        pixels[i + 3] = 255;
    }
    void fill(unsigned char luma) {
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) set(x, y, luma);
    }
};

static IconTemplate makeGearIcon() {
    const int n = 16;
    IconTemplate icon;
    icon.width = n;
    icon.height = n;
    icon.luma.resize(n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double dx = x - 7.5, dy = y - 7.5;
            const double r = std::sqrt(dx * dx + dy * dy);
            unsigned char value = 235;
            if (x == 0 || y == 0 || x == n - 1 || y == n - 1) value = 25;
            else if (r < 2.6) value = 250;
            else if (r >= 3.4 && r <= 6.2) value = 45;
            icon.luma[static_cast<std::size_t>(y) * n + x] = value;
        }
    }
    return icon;
}

static IconTemplate makeDistractorIcon() {
    const int n = 16;
    IconTemplate icon;
    icon.width = n;
    icon.height = n;
    icon.luma.resize(n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            unsigned char value = 235;
            if (x == 0 || y == 0 || x == n - 1 || y == n - 1) value = 25;
            else if (x >= 3 && x <= 12 && y >= 6 && y <= 12) value = 55;
            else if (x >= 5 && x <= 10 && y >= 2 && y <= 4) value = 80;
            else if (x >= 6 && x <= 9 && y >= 8 && y <= 10) value = 200;
            icon.luma[static_cast<std::size_t>(y) * n + x] = value;
        }
    }
    return icon;
}

static void drawIcon(BgraImage& frame, const IconTemplate& icon, int ox, int oy,
                     double contrast = 1.0) {
    for (int y = 0; y < icon.height; ++y) {
        for (int x = 0; x < icon.width; ++x) {
            double value = double(icon.luma[static_cast<std::size_t>(y) * icon.width + x]);
            if (contrast != 1.0) {
                value = 235.0 + contrast * (value - 235.0);
                value = std::clamp(value, 0.0, 255.0);
            }
            frame.set(ox + x, oy + y, static_cast<unsigned char>(std::lround(value)));
        }
    }
}

static void testVisualExample() {
    std::cout << "-- feature 38: search by visual example --\n";
    const IconTemplate gear = makeGearIcon();
    const IconTemplate distractor = makeDistractorIcon();
    const IconTemplate gear125 = scaleIconTemplate(gear, 1.25);
    const IconTemplate gear150 = scaleIconTemplate(gear, 1.5);
    const IconTemplate distractor125 = scaleIconTemplate(distractor, 1.25);
    const IconTemplate distractor150 = scaleIconTemplate(distractor, 1.5);

    BgraImage visible(160, 128);
    visible.fill(235);
    for (int i = 0; i < 3; ++i) drawIcon(visible, gear, 10 + i * 30, 10);  // repeated icons
    drawIcon(visible, gear, 10, 50, /*disabled contrast=*/0.4);
    drawIcon(visible, distractor, 40, 50);

    BgraImage archived125(160, 128);
    archived125.fill(235);
    for (int i = 0; i < 3; ++i) drawIcon(archived125, gear125, 12 + i * 32, 12);
    drawIcon(archived125, gear125, 12, 52, 0.4);
    drawIcon(archived125, distractor125, 44, 52);

    BgraImage archived150(160, 128);
    archived150.fill(235);
    for (int i = 0; i < 3; ++i) drawIcon(archived150, gear150, 10 + i * 32, 10);
    drawIcon(archived150, gear150, 10, 52, 0.4);
    drawIcon(archived150, distractor150, 42, 52);

    BgraImage blankVisible(160, 128);
    blankVisible.fill(235);
    drawIcon(blankVisible, distractor, 50, 50);

    const std::vector<VisualFrame> frames = {
        VisualFrame{2, archived125.view(), false, 125},
        VisualFrame{1, visible.view(), true, 100},
        VisualFrame{3, archived150.view(), false, 150},
    };
    const CropRect crop{10, 10, 16, 16};  // user crops one gear icon from the visible pane

    // Quality rejection of near-uniform/too-small crops.
    TemplateQuality backgroundQuality;
    const auto backgroundCrop = cropIconTemplate(visible.view(), CropRect{130, 90, 16, 16},
                                                 &backgroundQuality);
    check(!backgroundCrop && backgroundQuality.uniform && !backgroundQuality.valid &&
          backgroundQuality.reason.find(L"uniform") != std::wstring::npos,
          "near-uniform crop is rejected before any template search");
    TemplateQuality tinyQuality;
    const auto tinyCrop = cropIconTemplate(visible.view(), CropRect{10, 10, 3, 3}, &tinyQuality);
    check(!tinyCrop && tinyQuality.tooSmall && !tinyQuality.valid,
          "crop too small to be an icon is rejected");
    const auto badCrop = cropIconTemplate(visible.view(), CropRect{150, 10, 32, 32}, &tinyQuality);
    check(!badCrop, "crop outside the source frame is rejected");
    const auto uniformSearch = searchVisualExample(visible.view(), CropRect{130, 90, 16, 16}, frames);
    check(!uniformSearch.templateAccepted && uniformSearch.matches.empty() &&
          uniformSearch.searchedFrames.empty(),
          "rejected uniform crop performs no frame search");

    // Visible pane first: default stops after a visible-pane match.
    const auto visibleResult = searchVisualExample(visible.view(), crop, frames);
    check(visibleResult.templateAccepted && visibleResult.searchedFrames.size() == 1 &&
          visibleResult.searchedFrames[0] == 1 && visibleResult.archivedSkipped &&
          visibleResult.archivedFramesSearched == 0 &&
          visibleResult.visibleFramesAvailable == 1 && visibleResult.archivedFramesAvailable == 2,
          "search starts on the visible pane and skips archived frames after a visible match");
    int visibleConfirmed = 0, visibleCandidates = 0;
    bool boxesMatch = true, candidateFlagged = false;
    for (const auto& match : visibleResult.matches) {
        if (match.kind == VisualMatchKind::Confirmed) {
            ++visibleConfirmed;
            const int idx = static_cast<int>(std::lround((match.box.x - 10) / 30));
            if (idx >= 0 && idx < 3 && approx(match.box.y, 10) &&
                approx(match.box.width, 16) && approx(match.box.height, 16) &&
                approx(match.scale, 1.0) && match.label() == L"match")
                continue;
            boxesMatch = false;
        } else {
            ++visibleCandidates;
            if (approx(match.box.x, 10) && approx(match.box.y, 50) &&
                approx(match.box.width, 16) && approx(match.box.height, 16) &&
                approx(match.scale, 1.0) && match.label() == L"candidate" &&
                match.score >= 0.68 && match.score < 0.88) {
                candidateFlagged = true;
            }
        }
        // Distractor must never be reported as a confirmed match.
        if (approx(match.box.x, 40) && approx(match.box.y, 50) &&
            match.kind == VisualMatchKind::Confirmed)
            boxesMatch = false;
    }
    check(visibleConfirmed == 3 && boxesMatch,
          "three repeated visible-pane icons are found at the cropped scale with correct boxes");
    check(visibleCandidates == 1 && candidateFlagged,
          "disabled icon variant produces a weak candidate, not a confirmed match");
    check(!visibleResult.scaleProbes.empty(),
          "per-scale probes are reported for the search");

    // Full multi-DPI evaluation: continue into archived frames, visible pane still first.
    VisualSearchOptions allFrames;
    allFrames.stopAfterVisibleMatch = false;
    const auto full = searchVisualExample(visible.view(), crop, frames, allFrames);
    check(full.searchedFrames.size() == 3 && full.searchedFrames[0] == 1 &&
          full.searchedFrames[1] == 2 && full.searchedFrames[2] == 3 &&
          !full.archivedSkipped && full.archivedFramesSearched == 2,
          "archived frames are searched only after the visible pane, in order");
    int fullConfirmed = 0, fullCandidates = 0;
    bool locatorsValid = true;
    for (const auto& match : full.matches) {
        if (match.kind == VisualMatchKind::Confirmed) ++fullConfirmed;
        else ++fullCandidates;
        const VisualRef* ref = std::get_if<VisualRef>(&match.locator);
        if (!ref || ref->segment != match.frameId || ref->anchor == 0 ||
            double(ref->x) != match.box.x || double(ref->y) != match.box.y ||
            double(ref->width) != match.box.width || double(ref->height) != match.box.height)
            locatorsValid = false;
    }
    check(fullConfirmed == 9 && fullCandidates == 3 && locatorsValid,
          "multi-DPI frames yield three confirmed icons per scale, three disabled candidates and valid locators");
    int adjacentKept = 0;
    for (const auto& match : full.matches) {
        if (match.frameId == 1 && match.kind == VisualMatchKind::Confirmed &&
            approx(match.box.y, 10) && approx(match.box.width, 16))
            ++adjacentKept;
    }
    check(adjacentKept == 3,
          "overlapping detections are suppressed while adjacent real icons stay distinct");

    std::vector<VisualGroundTruth> truth;
    for (int i = 0; i < 3; ++i) {
        truth.push_back({1, Box{10.0 + i * 30, 10, 16, 16}, 1.0, true, false, L"gear"});
        truth.push_back({2, Box{12.0 + i * 32, 12, 20, 20}, 1.25, true, false, L"gear"});
        truth.push_back({3, Box{10.0 + i * 32, 10, 24, 24}, 1.5, true, false, L"gear"});
    }
    truth.push_back({1, Box{10, 50, 16, 16}, 1.0, false, true, L"disabled"});
    truth.push_back({2, Box{12, 52, 20, 20}, 1.25, false, true, L"disabled"});
    truth.push_back({3, Box{10, 52, 24, 24}, 1.5, false, true, L"disabled"});
    truth.push_back({1, Box{40, 50, 16, 16}, 1.0, false, false, L"distractor"});
    truth.push_back({2, Box{44, 52, 20, 20}, 1.25, false, false, L"distractor"});
    truth.push_back({3, Box{42, 52, 24, 24}, 1.5, false, false, L"distractor"});
    const auto reports = evaluateVisualMatches(full, truth);
    auto reportFor = [&](double scale) -> const ScaleReport* {
        for (const auto& report : reports)
            if (std::abs(report.scale - scale) < 1e-9) return &report;
        return nullptr;
    };
    std::cout << "  per-scale precision/recall:\n";
    for (const auto& report : reports) {
        std::cout << "    scale=" << report.scale << " size=" << report.templateWidth << "x"
                  << report.templateHeight << " confirmed=" << report.confirmed
                  << " candidates=" << report.candidates
                  << " tp=" << report.truePositives << " fp=" << report.falsePositives
                  << " fn=" << report.falseNegatives
                  << " precision=" << report.precision << " recall=" << report.recall << '\n';
    }
    for (double scale : {1.0, 1.25, 1.5}) {
        const ScaleReport* report = reportFor(scale);
        check(report && report->groundTruth == 3 && report->truePositives == 3 &&
              report->falsePositives == 0 && report->falseNegatives == 0 &&
              approx(report->precision, 1.0) && approx(report->recall, 1.0) &&
              report->candidates == 1,
              "scale " + std::to_string(scale) + " reports precision/recall for repeated icons");
    }
    const ScaleReport* unusedScale = reportFor(0.75);
    check(unusedScale && unusedScale->confirmed == 0 && unusedScale->falsePositives == 0 &&
          unusedScale->groundTruth == 0,
          "unused 0.75 scale variant reports no confirmed detections");

    // Visible pane with no match falls through to archived frames.
    const std::vector<VisualFrame> fallbackFrames = {
        VisualFrame{2, archived125.view(), false, 125},
        VisualFrame{4, blankVisible.view(), true, 100},
        VisualFrame{3, archived150.view(), false, 150},
    };
    const auto fallback = searchVisualExample(visible.view(), crop, fallbackFrames);
    check(fallback.searchedFrames.size() == 3 && fallback.searchedFrames[0] == 4 &&
          fallback.searchedFrames[1] == 2 && fallback.searchedFrames[2] == 3 &&
          !fallback.archivedSkipped && fallback.archivedFramesSearched == 2,
          "visible pane is searched first and archived frames follow when it has no match");
    bool onlyArchivedMatches = !fallback.matches.empty();
    for (const auto& match : fallback.matches)
        if (match.frameId == 4) onlyArchivedMatches = false;
    check(onlyArchivedMatches,
          "fallback finds icons only in archived frames after the visible pane misses");
}

// ---------------------------------------------------------------------------------------------
// Feature 39 - search by meaning
// ---------------------------------------------------------------------------------------------

static void testSemanticSearch() {
    std::cout << "-- feature 39: search by meaning --\n";
    auto marked = [](Id id, Id revision, const wchar_t* text, BoundaryKind boundary) {
        return MarkedBlock{makeBlock(id, 1, revision, text), boundary};
    };
    const std::vector<MarkedBlock> source = {
        marked(1, 41, L"Power and battery", BoundaryKind::Paragraph),
        marked(2, 42, L"Battery saver", BoundaryKind::None),
        marked(3, 43, L"Battery saver lowers energy consumption by limiting background apps and extends battery life.",
               BoundaryKind::Paragraph),
        marked(4, 44, L"Electricity bills", BoundaryKind::None),
        marked(5, 45, L"Electricity bills measure how much energy a household uses each month. Lower usage reduces monthly costs.",
               BoundaryKind::Paragraph),
        marked(6, 46, L"Display brightness", BoundaryKind::None),
        marked(7, 47, L"Lower the display brightness to use less power and extend battery life.",
               BoundaryKind::Paragraph),
        marked(8, 48, L"Wireless mouse", BoundaryKind::Control),
        marked(9, 49, L"Connect a wireless mouse using Bluetooth.", BoundaryKind::Paragraph),
        marked(10, 50, L"Adjust the speaker volume in sound settings.", BoundaryKind::Paragraph),
        marked(11, 51, L"Free up disk space by removing temporary files.", BoundaryKind::Paragraph),
        marked(12, 52, L"Connect to a Wi-Fi network and manage adapter settings.", BoundaryKind::Paragraph),
        marked(13, 53, L"Check the printer queue and paper tray before printing.", BoundaryKind::Paragraph),
        marked(14, 54, L"Power mode balances performance and energy use; choose best power efficiency to reduce energy use.",
               BoundaryKind::Paragraph),
    };
    const auto passages = buildPassages(source);
    check(passages.size() == 11,
          "paragraph and control boundaries split text into separate passages");
    auto findPassageWithBlock = [&](Id blockId) -> const Passage* {
        for (const auto& passage : passages)
            for (const auto& placement : passage.blocks)
                if (placement.ref.block == blockId) return &passage;
        return nullptr;
    };
    const Passage* batteryPassage = findPassageWithBlock(2);
    const Passage* billPassage = findPassageWithBlock(4);
    const Passage* brightnessPassage = findPassageWithBlock(6);
    check(batteryPassage && batteryPassage->blocks.size() == 2 &&
          batteryPassage->blocks[0].ref.block == 2 && batteryPassage->blocks[0].ref.revision == 42 &&
          batteryPassage->blocks[1].ref.block == 3 && batteryPassage->blocks[1].ref.revision == 43 &&
          batteryPassage->text.find(L"battery saver lowers energy consumption") != std::wstring::npos,
          "paragraph passage groups contiguous blocks with exact block revisions");
    check(billPassage && billPassage->blocks.size() == 2 &&
          brightnessPassage && brightnessPassage->blocks.size() == 2,
          "bills and brightness paragraphs keep their own block associations");
    const Passage* mouseLabel = findPassageWithBlock(8);
    const Passage* mouseBody = findPassageWithBlock(9);
    check(mouseLabel && mouseBody && mouseLabel != mouseBody &&
          mouseLabel->blocks.size() == 1 && mouseLabel->blocks[0].ref.block == 8 &&
          mouseLabel->blocks[0].ref.revision == 48 && mouseLabel->text == L"wireless mouse" &&
          mouseBody->blocks.size() == 1 && mouseBody->blocks[0].ref.block == 9 &&
          mouseBody->blocks[0].ref.revision == 49 &&
          mouseBody->text.find(L"connect a wireless mouse") == 0,
          "control boundary splits a control label from following content without losing revisions");

    // Exact keyword search stays independent and is clearly compared.
    const std::wstring query = L"reduce power use";
    const auto keywordHits = exactPassageSearch(passages, query);
    check(keywordHits.empty(),
          "keyword search finds no literal passage for the paraphrased query");

    SemanticOptions semanticOptions;
    const auto result = semanticPassageSearch(passages, query, semanticOptions);
    check(result.literalAbsent() && !result.literalPresent && result.exactHits.empty() &&
          result.semanticPassApplied && !result.hits.empty(),
          "semantic search runs when the literal phrase is absent and says so");
    check(result.notice.find(L"absent") != std::wstring::npos,
          "result notice clearly identifies that the literal phrase is absent");

    int intendedRank = -1;
    for (std::size_t i = 0; i < result.hits.size(); ++i) {
        const SemanticHit& hit = result.hits[i];
        for (const auto& placement : passages[hit.index].blocks) {
            if (placement.ref.block == 2 || placement.ref.block == 3) intendedRank = int(i);
        }
    }
    std::cout << "  keyword hits for \"reduce power use\": " << keywordHits.size()
              << " (literal absent)\n";
    const std::size_t reportCount = std::min<std::size_t>(5, result.hits.size());
    for (std::size_t i = 0; i < reportCount; ++i) {
        const SemanticHit& hit = result.hits[i];
        std::string excerpt;
        for (wchar_t c : hit.excerpt)
            if (c < 128) excerpt.push_back(static_cast<char>(c));
        std::cout << "  rank " << (i + 1) << ": passage=" << hit.passage
                  << " score=" << hit.score << " concepts=" << hit.matchedConcepts
                  << "/" << hit.queryConcepts << " excerpt=" << excerpt << '\n';
    }
    check(intendedRank >= 0 && intendedRank < 5,
          "battery saver setting appears in the first five semantic results");
    check(result.hits.size() > keywordHits.size() && !result.hits.empty(),
          "semantic ranking surfaces passages that keyword search cannot find");

    const SemanticHit* batteryHit = nullptr;
    for (const auto& hit : result.hits) {
        if (&passages[hit.index] == batteryPassage) batteryHit = &hit;
    }
    check(batteryHit && batteryHit->matchedConcepts >= 2 &&
          std::find(batteryHit->concepts.begin(), batteryHit->concepts.end(), L"energy") !=
              batteryHit->concepts.end() &&
          std::find(batteryHit->concepts.begin(), batteryHit->concepts.end(), L"usage") !=
              batteryHit->concepts.end() &&
          std::find(batteryHit->concepts.begin(), batteryHit->concepts.end(), L"decrease") !=
              batteryHit->concepts.end(),
          "battery saver passage is supported by the decrease/energy/usage concepts");
    bool highlightsValid = batteryHit && !batteryHit->highlights.empty() &&
                           !batteryHit->blockHighlights.empty();
    auto blockById = [&](Id id) -> const Block* {
        for (const auto& entry : source)
            if (entry.block.id == id) return &entry.block;
        return nullptr;
    };
    if (batteryHit) {
        for (const auto& highlight : batteryHit->highlights) {
            if (highlight.end <= highlight.begin ||
                highlight.end > passages[batteryHit->index].text.size())
                highlightsValid = false;
        }
        for (const auto& blockHighlight : batteryHit->blockHighlights) {
            const Block* block = blockById(blockHighlight.block);
            const bool valid = block && block->revision == blockHighlight.revision &&
                               (blockHighlight.block == 2 || blockHighlight.block == 3) &&
                               blockHighlight.end > blockHighlight.begin &&
                               blockHighlight.end <= block->normalized.size() &&
                               !block->normalized.substr(blockHighlight.begin,
                                                         blockHighlight.end - blockHighlight.begin)
                                    .empty();
            if (!valid) highlightsValid = false;
        }
        bool supportingTermHighlighted = false;
        for (const auto& highlight : batteryHit->highlights) {
            const std::wstring text = passages[batteryHit->index].text.substr(
                highlight.begin, highlight.end - highlight.begin);
            if (text == L"battery" || text == L"saver" || text == L"lowers" ||
                text == L"energy" || text == L"consumption" || text == L"limiting")
                supportingTermHighlighted = true;
        }
        check(highlightsValid && supportingTermHighlighted,
              "semantic hit highlights supporting terms and maps them to exact block revisions");
        bool hasRevision43 = false;
        for (const auto& blockHighlight : batteryHit->blockHighlights)
            if (blockHighlight.block == 2 && blockHighlight.revision == 42) hasRevision43 = true;
        check(hasRevision43,
              "block highlight carries the exact underlying block revision");
    } else {
        check(false, "semantic hit highlights supporting terms and maps them to exact block revisions");
        check(false, "block highlight carries the exact underlying block revision");
    }
    const auto& metrics = result.metrics;
    std::cout << "  metrics: passages=" << metrics.passagesScanned
              << " tokens=" << metrics.tokensScanned
              << " lexiconTerms=" << metrics.lexiconTerms
              << " workUnits=" << metrics.deterministicWorkUnits
              << " memoryBytes=" << metrics.memoryBytes
              << " (passages=" << metrics.passageBytes
              << " lexicon=" << metrics.lexiconBytes
              << " scratch=" << metrics.scratchBytes << ")"
              << " latencyMicroseconds=" << metrics.latencyMicroseconds << '\n';
    check(metrics.passagesScanned == passages.size() && metrics.tokensScanned > 0 &&
          metrics.conceptComparisons > 0 && metrics.memoryBytes > 0 &&
          metrics.deterministicWorkUnits > 0 && metrics.latencyMicroseconds >= 0,
          "search records deterministic work, memory estimate and measured latency");

    // Literal phrase present: exact search works independently; semantic highlights it too.
    const std::wstring literalQuery = L"background apps";
    const auto exact = exactPassageSearch(passages, literalQuery);
    const Block* exactBlock = blockById(3);
    check(exact.size() == 1 && exact[0].blocks.size() == 1 &&
          exact[0].blocks[0].block == 3 && exact[0].blocks[0].revision == 43 &&
          exactBlock &&
          exactBlock->normalized.substr(exact[0].blocks[0].begin,
                                       exact[0].blocks[0].end - exact[0].blocks[0].begin) ==
              L"background apps",
          "exact passage search finds the literal phrase and maps it to block revision 43");
    const auto literalResult = semanticPassageSearch(passages, literalQuery);
    check(literalResult.literalPresent && !literalResult.literalAbsent() &&
          literalResult.exactHits.size() == 1 &&
          literalResult.notice.find(L"found") != std::wstring::npos &&
          literalResult.exactHits[0].span.begin == exact[0].span.begin &&
          literalResult.exactHits[0].span.end == exact[0].span.end,
          "literal phrase present is reported and exact hits stay independent of semantics");
    bool literalHighlighted = false;
    for (const auto& hit : literalResult.hits) {
        if (&passages[hit.index] != batteryPassage) continue;
        if (!hit.literalPhrasePresent) continue;
        for (const auto& span : hit.highlights)
            if (span.begin == exact[0].span.begin && span.end == exact[0].span.end)
                literalHighlighted = true;
    }
    check(literalHighlighted,
          "semantic hit highlights the literal phrase when it is present");
    SemanticOptions exactOnly;
    exactOnly.runSemanticPass = false;
    const auto keywordOnly = semanticPassageSearch(passages, literalQuery, exactOnly);
    check(!keywordOnly.semanticPassApplied && keywordOnly.hits.empty() &&
          keywordOnly.exactHits.size() == 1 && keywordOnly.literalPresent,
          "optional semantic pass can be skipped while exact text search stays available");
    const auto keywordOnlyAbsent = semanticPassageSearch(passages, query, exactOnly);
    check(!keywordOnlyAbsent.semanticPassApplied && keywordOnlyAbsent.hits.empty() &&
          keywordOnlyAbsent.exactHits.empty() && keywordOnlyAbsent.literalAbsent(),
          "without the semantic pass an absent literal query returns no hits");
}

int main() {
    std::cout << std::unitbuf;
    testScreenshotLibrary();
    testPersistentIndexes();
    testScreenHistory();
    testVisualExample();
    testSemanticSearch();
    std::cout << '\n' << (total - failures) << " of " << total << " checks passed\n";
    if (failures > 0) return 1;
    std::cout << "ALL PASS\n";
    return 0;
}
