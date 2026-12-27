# Architecture

Visual Find is a C++20 desktop process using Win32 for its message loop and controls, GDI for monitor capture, Windows OCR through generated C++/WinRT headers, and a layered Win32 window for highlights. GCC and its C++ runtime components are linked statically. Windows system DLLs provide the operating-system services.

## Session flow

```mermaid
sequenceDiagram
    participant User
    participant UI as Win32 UI thread
    participant Worker as OCR worker thread
    participant OCR as Windows OCR
    User->>UI: Global hotkey or tray search
    UI->>UI: Choose cursor monitor, release old highlights
    UI->>User: Show and focus editable search box
    UI->>Worker: Queue session token and monitor
    Worker->>Worker: DwmFlush, capture monitor to BGRA bitmap
    Worker-->>UI: Capture complete and monitor coordinates
    UI->>UI: Prepare overlay surface
    Worker->>OCR: Recognize SoftwareBitmap
    User->>UI: Type query while recognition runs
    OCR-->>Worker: Words, bounds, and line order
    Worker->>Worker: Build normalized search index
    Worker-->>UI: Completed index for current session
    UI->>UI: Search current query and render highlights
    User->>UI: Edit query or navigate results
    UI->>UI: Search cached index or change selection
```

The search box is shown and focused synchronously during hotkey handling, while Windows grants foreground activation to the hotkey recipient. The app requests `WDA_EXCLUDEFROMCAPTURE` for the search window only until screen pixels have been copied, then restores `WDA_NONE`. Highlights are hidden before refresh. This lets OCR read behind the bar while normal screenshots include both the bar and highlights. Capture, OCR, and index construction run on one persistent worker thread. Typing during recognition is accepted by the edit control; when the index arrives, the UI searches the text currently in that control. Query edits thereafter do not request more OCR.

The three-dot grip and noninteractive parts of the floating window return the native caption hit-test result, letting Windows handle mouse dragging. Edit and button rectangles retain normal client hit tests. Starting another search positions the window at the default upper-right offset on the cursor monitor; dragged positions are not remembered between sessions.

## Responsibilities

| File | Responsibility |
| --- | --- |
| `src/app.cpp` | Arguments, instance guard, global hotkey, tray menu, controls, session lifetime, worker queue, message dispatch, and diagnostic smoke mode. |
| `src/platform.hpp` | GDI buffer ownership, cursor-monitor selection, capture, physical coordinate mapping, DPI setup, and timing helpers. |
| `src/accessible.hpp` | UI Automation reader: visible text runs (text, links, buttons) of the window in front and the one under the cursor, visibility filtering, and placement of each run's words on the lines drawn in the capture. |
| `src/layout.hpp` | Pure functions: finds text lines and word gaps from pixels (`inkLines`) and spreads a run's words along them (`spreadWords`). |
| `src/desktop.hpp` | Optional local accessibility names and physical bounds for visible Explorer desktop shortcuts, merged once into the cached index. |
| `src/ocr.hpp` | Lazy creation of the Windows OCR engine, language selection, BGRA-to-SoftwareBitmap memory copy, recognition, and extraction of word boxes. |
| `src/search.hpp` | Unicode/whitespace normalization, text-to-word spans, substring and phrase matching, hit spans, and highlight regions. |
| `src/document.hpp` | Pure document model: blocks, locators, normalized hit spans, per-character source intervals, reading-flow joins/disconnected segments, and reading-order block search. |
| `src/document_reader.hpp` | Provider interface for reading searchable blocks and revealing a hit. |
| `src/reveal.hpp` | Directional selection over reading-order hits: commits only confirmed reveals, preserves selection on failure, labels jumps across unexplored gaps, wraps only with complete coverage. |
| `src/native_reader.hpp` | TextPattern provider: chunked range extraction with forward-progress checks, broader provider discovery, line blocks, character-unit locators, verified ScrollIntoView, corrective moves, expired-handle recovery, and fresh clipped rectangles. |
| `src/control_reader.hpp` | Named-control provider: reads a broader UI Automation control tree, deduplicates repeated container/Text children, recovers expired identities by local context, rejects duplicate identities, verifies visible/uncovered bounds, and reveals controls via `ScrollItemPattern` with corrective moves. |
| `src/alignment.hpp` | Pure BGRA frame alignment: moving-area insets, coarse-to-fine translation search, robust band scoring, ambiguity/uncertainty states, and offset/document/desktop mapping. |
| `src/coverage.hpp` | Per-segment coverage: observed versus verified extents, gaps/unread regions, top/bottom boundary evidence, evidence/stop evaluation and progress snapshots. |
| `src/scan_controller.hpp` | One-step raster scan state machine: Observe/Advance/Settle/Align/Index/Recover/Reveal, Find Next/Find All, manual cancellation, direction reversal, recovery and revisit. |
| `src/raster.hpp` | Pure P1 raster models: panel motion verification against stationary/parent strips, incremental padded OCR crop planning and dirty-region detection, sticky-layer classification, sorted spatial index with provenance/anchors and bounded frame working set, return-to-anchor resolution, revisit planner and pixel boundary evidence. |
| `src/scroll_control.hpp` | Live direct pane scrolling: UI Automation `ScrollPattern` where exposed, direct `WM_MOUSEWHEEL` to the window under the pane point, and a foreground/pointer-gated `SendInput` wheel fallback. |
| `src/selection.hpp` | Stable selected-occurrence key and reconciliation across reordering, edits, ambiguity, or removal; clears highlights without substituting identical text. |
| `src/progress.hpp` | Coverage intervals, unread regions, stop reasons, selection sync, and progressive-status text from the plan table. |
| `src/merge.hpp` | Multi-source merge of visible OCR occurrences with structured provider occurrences, preserving geometry, exact spelling, source-mapped text, locators and in-flow OCR text; wired into live rendering and navigation. |
| `src/targeting.hpp` | Target/pane identity and revision tracking, desktop/capture/content coordinate conversions, clipping and pointer pane-chain selection. |
| `src/pane_discovery.hpp` | Live UI Automation pane/ancestor discovery under the pointer: bounds, roles, text/scroll support, stable pane paths and target identity for F6 cycling and replacement checks. |
| `src/session.hpp` | Pure session lifetime: target identity, focus state, session/layout/frame/query revisions, navigation cancellation, and late-result acceptance. |
| `src/overlay.hpp` | Click-through, non-activating, topmost layered window and premultiplied BGRA highlight rendering. |
| `src/manual_tracking.hpp` | P2 manual-scroll alignment samples: burst debouncing keeps the last accepted anchor and newest pending frame, gaps are recorded when overlap cannot be established, and unrelated wheel events never extend the document. |
| `src/query_cache.hpp` | P2 per-block normalized text cache keyed by block revision and normalization options, prefix narrowing, cached backspace results, and a trigram candidate index for larger documents. |
| `src/change_detect.hpp` | P2 change detection beyond scrolling: provider/geometry/low-rate visual notifications coalesced into 64×64 tile diffs with localized-contrast sensitivity and search-bar/highlight exclusion. |
| `src/invalidation.hpp` | P2 minimal reliable invalidation: classify translation/local edit/reflow/replacement, expand dirty regions to complete lines and phrase boundaries, and commit replacements atomically. |
| `src/selection_sync.hpp` | P2 live selection reconciliation around `SelectionTracker` for document re-reads and row insertions/removals. |
| `src/fuzzy.hpp` | P2 OCR-aware approximate matching with bounded weighted edit distance (visual substitutions, `rn`↔`m`), exact-first ranking, ambiguity labels and source-span mapping. |
| `src/reading_order.hpp` | P2 OCR reading order and phrase boundaries: line grouping, persistent gutter column detection, headings, hard boundaries, soft wraps and hyphenation. |
| `src/scheduler.hpp` | P2 resource scheduler: reveal > visible search > scan > speculative priorities, replaceable pending frames, bounded frame/anchor memory budgets and anchor-eviction navigation downgrade. |
| `src/query.hpp` | P3 typed query representation and parser: role filters, quoted phrases, exclusions, case/whole-word/regex/OCR-variant modes, invalid-pattern reporting, bounded regex execution and Unicode source spans. |
| `src/preview.hpp` | P3 lazy context previews built from original blocks with word-boundary trimming, pane/heading/location metadata and observation currency. |
| `src/markers.hpp` | P3 scroll-range markers: reliable content-extent mapping, clustered display markers, segmented tracks and separate destination-scroll computation. |
| `src/table_scan.hpp` | P3 horizontal traversal and wide tables: two-axis offsets/drift, frozen columns and headers, serpentine strip traversal, covered rectangles and inferred row/column identity. |
| `src/nested_panels.hpp` | P3 nested pane chains with per-level anchors/transforms, child reacquisition, ancestor clip intersection and stale-handle guards. |
| `src/actions.hpp` | P3 Copy Match/Line/Context from original spans, logical multi-rectangle output, recognized/corrected spelling labels and identity-checked focus action. |
| `src/multi_window.hpp` | P3 per-target document sessions with fanned-out queries, independent revisions/progress, serialized foreground scans and cross-window publication guards. |
| `src/screenshot_library.hpp` | P4 archived screenshot import queue, content-addressed image/path/block/word records, duplicate path handling, literal substring search and viewer-transformed boxes. |
| `src/persistent_index.hpp` | P4 persistent document indexes keyed by file identity/content revision/extraction config/language and render geometry, with live reacquisition and anchor verification. |
| `src/screen_history.hpp` | P4 previously seen screens stored as timestamped intervals collapsing unchanged views while preserving edits and recorded context. |
| `src/visual_example.hpp` | P4 crop-based visual example search with scale variants, template matching, near-uniform rejection, overlap suppression and per-scale precision/recall. |
| `src/semantic_search.hpp` | P4 offline semantic passage ranking with exact block revisions, supporting-passage highlights and absence reporting alongside exact search. |
| `src/app.manifest` | Per-monitor V2 DPI awareness, x64 identity, and execution with the caller's privileges. |
| `build.ps1` | Pinned C++/WinRT build tool, projection generation, compilation, search and model tests, and portable packaging. |

## Capture, OCR, and coordinates

Each activation selects the monitor containing the cursor, falling back to the nearest monitor. Capture uses the monitor's physical desktop rectangle, including negative origins. The search box is positioned in its work area with monitor-specific UI DPI scaling.

`captureScreen` creates a top-down, 32-bit BGRA DIB. It uses `BitBlt` at native size, or `StretchBlt` with aspect-preserving reduction only when required by `OcrEngine::MaxImageDimension`. The capture records the actual integer image dimensions. OCR boxes are mapped back with separate X and Y ratios plus the monitor's desktop origin, avoiding assumptions about a single global DPI scale.

The OCR worker owns a multithreaded WinRT apartment. Engine initialization is deferred until recognition. An explicit `--language` must be installed; otherwise the app tries user-profile languages and then the first available recognizer. The GDI pixels are copied into a `SoftwareBitmap` buffer without image encoding or filesystem writes, and the original capture buffer is released before `RecognizeAsync(...).get()` returns. That wait blocks the worker thread, while the UI continues processing messages.

For sessions started with Explorer's desktop focused, the worker also reads `IAccessible` names and physical item bounds from the desktop list view. It ignores hidden/off-screen items, items outside the selected monitor, and items covered by other windows. The temporarily capture-excluded search window is allowed above an otherwise visible desktop item. Exact shortcut names replace OCR readings inside their regions before indexing, preventing duplicated or misspelled shortcut matches. This happens once per capture; typing still searches only the cached index. The highlight covers the shortcut's full icon-and-label bounds, and the name may include text that Explorer abbreviates visually. These names stay in memory alongside OCR words and are released when the session closes. Other application sessions retain the ordinary OCR path.

OCR output stores word strings, desktop boxes, and line identifiers. The implementation uses the returned axis-aligned word rectangles and does not apply an extra correction from OCR's text angle. OCR reading order and recognition accuracy constrain the resulting index.

## Search and rendering

The index applies Windows Unicode compatibility normalization (NFKC), invariant lowercase conversion, and whitespace collapsing. Recognized words are joined with single spaces; character spans map portions of this normalized text back to OCR boxes and line identifiers. Queries undergo the same normalization.

Search uses `std::wstring::find` and advances to the end of each occurrence, producing non-overlapping substring matches. A phrase may cross words and lines because the searchable text follows OCR order. Spans intersecting a hit supply the highlight boxes: boxes on the same OCR line are merged, while wrapped phrases retain separate line regions. A hit inside a word still uses that word's full box.

The overlay uses physical-resolution, four-byte-per-pixel pixels within the padded union of the matches, clipped to the selected monitor. It allocates a surface when matches exist and reuses it when its dimensions remain the same. Each render clears that surface, draws yellow match rectangles and a blue selected rectangle, then submits it with `UpdateLayeredWindow` at the corresponding desktop origin. Its transparent and non-activating styles pass input through. Refresh releases old highlights before capture. Search-bar capture exclusion lasts only until pixels are copied, including restoration on failure or dismissal; highlights are not capture-excluded. Normal screenshots can therefore show the completed search.

The selected result is an index into the visible match vector. Enter and Shift+Enter change it with wraparound and repaint; they do not move the pointer, scroll a target application, or interact with its document model. When a structured document provider is available, visible OCR words and provider occurrences are merged into one list before rendering: the provider's exact spelling and current geometry are preferred, both provider and visual locators are retained, and the selected navigator hit is matched to the drawn occurrence. The visible **Stop** control cancels a pending movement and keeps the last confirmed selection; a direction reversal cancels forward exploration immediately. Pressing **F6** cycles outward through the pane/ancestor chain discovered under the pointer (published in `src/pane_discovery.hpp`) and draws its outline on the overlay. Changing the pane path or element identity opens a fresh target revision and discards stale target work.

When the text lane finds a UI Automation `TextPattern` `Document` in a non-browser target (for example Notepad), it also extracts the document as line blocks in the background. The UI indexes those blocks and, once a query has document hits, shows `selected / total` and routes Enter/Shift+Enter through the directional navigator. The worker clones the text range, moves its endpoints in character units (a CRLF counts as one unit), compares the range text with the intended occurrence, calls `ScrollIntoView`, waits briefly, and returns fresh bounding rectangles clipped to both the target window and the searched monitor. Only a confirmed reveal commits the new selection; a failed reveal leaves the previous selection and highlights intact. A successful reveal starts an automatic refresh so the visible OCR highlights follow the scrolled view. Query edits, pausing and closing invalidate any pending reveal.

## Live query modes, copy actions and selection reconciliation

When `--advanced`, `--regex`, `--case-sensitive` or `--whole-words` (or `--ocr-variants` combined with an explicit mode) is set, `src/app.cpp` compiles the query once per edit through `vf::QueryEngine` (`src/query.hpp`) and searches document blocks as nodes (keeping exclusions local to each block/control) and visible OCR words grouped by line. With `--ocr-variants` in the default literal mode, visible OCR lines search through `vf::searchFuzzy` (`src/fuzzy.hpp`): exact hits first, then weighted visual/`rn`↔`m` approximate matches on OCR text, while provider-derived document blocks remain exact by default. A second WinEvent hook (`EVENT_OBJECT_LOCATIONCHANGE`) watches the active target window's geometry while a session is open; coalesced location changes cancel pending reveals, hide stale highlights and schedule the same debounced refresh path as scrolling (160 ms idle, 800 ms maximum). Invalid regex patterns are reported inline in the status line; ordinary input continues to use the literal `DocumentIndex`/`SearchIndex` paths untouched. `Ctrl+Shift+C` copies the selected occurrence from its original source span (through `DocumentIndex::pieces` for wrapped/multi-block hits), `Ctrl+Shift+L` copies its line and `Ctrl+Shift+K` copies surrounding context; the status line shows a short context excerpt for the selected document hit. On every document re-read `Application::applyDocumentResult` reconciles the stored `SelectionTracker` key against the new blocks and hits, follows the occurrence when rows are inserted above, remaps an edit that shifts the span inside the same block by unique one-sided context while rejecting ties, and clears the drawn highlight while reporting removal instead of substituting an identical label. Named-control reads carry UI Automation control types into `DocumentRead::controlTypes`, so live role filters (`button:save`) restrict to confirmed compatible controls. `--semantic` builds passages from document blocks or visible OCR lines and runs `semanticPassageSearch` with the offline lexicon (English plus common Indonesian/Malay and Spanish power/display/billing terms). While a session is active, `Application::onVisualSample` captures the monitor on a low-rate timer, masks the search bar and highlight boxes, runs `ChangeDetector::checkNow` over the active pane and schedules the debounced refresh when a content change is detected; `--no-live-changes` disables this sample. With `--visual-example x,y,w,h`, each accepted capture crops the monitor-relative rectangle, runs `searchVisualExample` over the visible frame, and publishes the matched boxes as overlay matches (weak hits are counted as candidates; near-uniform crops are rejected).

## Lifetime and concurrency

A named mutex in the current Windows session prevents duplicate instances. A second launch sends an activation message to the existing search window, which brings an open session's bar back with its query or opens a new session when none is active. The hidden search window receives the global hotkey and tray callbacks while idle. The worker waits on a condition variable when no capture is requested; there is no continuous desktop scan.

The worker queue retains the latest pending job. `src/session.hpp` tracks independent session, layout, frame and query revisions plus a monotonic navigation request ID. Opening a target starts a new session and clears the query; refreshing keeps the target and query and advances only the frame revision; editing the query advances its revision. Workers attach the revision they started under, and both worker and UI check it before accepting results. This prevents a delayed recognition result from replacing a refreshed index or moving a different target. It does not cancel an OCR call already executing: the worker finishes it, discards stale results, then processes the latest pending job.

A foreground WinEvent hook wakes the session when focus changes. Clicking the target (or its child controls) keeps the session, query, and highlights and simply returns input focus to the application. Clicking the search bar refocuses it. Moving to an unrelated application pauses the session: target highlights hide, scrolling is no longer observed, and late results are rejected. Returning to the target window or the search bar resumes it with a fresh geometry check and capture, preserving the query. A reused or destroyed target window ends the session.

Esc in the search bar, the close button, and display changes hide both windows and release the session index and overlay surface. An explicit close attempts to return focus to the original application when appropriate. F5 refreshes the capture while keeping the target and query. Automatic scroll refresh uses the same refresh path without stealing focus from the target. Focus-loss does not dismiss the search.

Tray exit unregisters the hotkey and removes the icon. Destruction wakes and joins the worker before destroying its message target, then releases any queued result objects and GDI resources. Normal sessions retain no screenshot or OCR text on disk; diagnostic modes write measurements and outcomes.

## Validation boundaries

Search tests cover normalization, phrase and substring behavior, line-region grouping, image scaling, and negative monitor coordinates using synthetic OCR words. They do not exercise the installed OCR engine or physical displays.

The P2–P4 model tests exercise deterministic fixtures for every checklist item without OCR or a physical display: `tests/live_update_tests.cpp` (204 checks: manual scrolling, query cache/trigram reuse, tile change detection, minimal invalidation), `tests/fuzzy_order_scheduler_tests.cpp` (176 checks: selection sync, OCR-aware fuzzy matching, reading order/phrase boundaries, resource scheduling), `tests/p3_query_tests.cpp` (167 checks: role filters, advanced query parsing/bounded regex, previews, scroll markers), `tests/p3_complex_tests.cpp` (170 checks: horizontal/wide-table traversal, nested panels, copy/focus actions, multiple windows), `tests/p4_retrieval_tests.cpp` (115 checks: screenshot library, persistent indexes, screen history, visual examples, semantic search), and `tests/app_selection_tests.cpp` (17 checks for the live selection reconciliation path, including prefix-edit remapping and tie rejection). The model, progress, merge, targeting, control-reader, alignment, scan and raster-replay tests also run without OCR or a physical display; the interactive workflows (`native-workflow.exe`, `control-workflow.exe`, `raster-workflow.exe`) exercise real providers/app focus and the live pixel-only scanner on an unlocked desktop. See [performance](performance.md) and `application-test-results.json` for recorded results, hardware context, and untested cases. Those observations are not guarantees for arbitrary fonts, languages, applications, display layouts, or protected surfaces.

## Live pixel-only scanner

When visible OCR is the only text source (no structured document provider), the user can drive a raster scan with `Ctrl+Enter` (next below), `Ctrl+Shift+Enter` (previous above), `F7` (Find All), `F8` (Return) and `F9` (Resume). A dedicated raster worker thread owns its OCR engine and a persistent per-pane session: initial full-pane OCR builds the spatial index and start anchor, each movement scrolls the selected pane through `scroll_control.hpp`, waits for a stable frame, verifies interior translation from pixels with still parent strips, aligns the overlap, recognizes only padded newly exposed/dirty crops, merges recognized lines (with sticky/fixed controls separated), and returns progressive status/highlight updates to the UI. Manual scrolling, focus loss, query edits, target/pane changes and Stop cancel the pending scan through a generation counter; stale worker updates are ignored. The bounded frame working set retains only a few recent screenshots, while compact text/anchor records remain searchable. If no provider exposes a scrollable pane, the target window's client rectangle is used as the pixel pane; without a dependable end indicator the scanner stops on repeated stationary captures and reports the searched extent instead of claiming completion. When scroll telemetry gives reliable top/bottom content boundaries, the raster worker builds a clustered marker track with `buildMarkerTrack` from each hit's document position and sends normalized ticks (`OverlayMarker`) with each update; the layered overlay draws a right-edge track with thicker ticks for clusters and leaves it absent when no reliable extent exists.

## Scroll refresh

While a session is active the app installs a `WH_MOUSE_LL` hook that only posts a message on wheel events. The UI thread hides the highlights, then debounces (200 ms idle, 1 s maximum) into a normal capture/OCR job using the same session/frame revisions, preserving the query and window position. The hook and timers are removed when the session closes. Events over the search bar or on other monitors are ignored.

## Two lanes: OCR and exact text

A session queues one job for each of two persistent threads. The **OCR lane** captures the monitor, publishes the screenshot (shared, read-only) and recognizes it on up to four horizontal strips at once, with one `OcrEngine` per strip (strips overlap by 64 px; a word belongs to the strip holding its vertical centre). Its result is posted at once; only when it found little or very small text does it recognize an enlarged copy of the same pixels (no second capture), and it skips that when the text lane has already supplied at least 20 exact words. The **text lane** queries UI Automation while the capture is being taken, waits briefly for the screenshot, and finds each run's lines and word gaps in it. Browsers build their accessibility tree on first request, so the lane retries for up to about a second when a browser reports no page yet.

The UI thread keeps the latest OCR words and exact text, and on each arrival merges them (`mergeExactText`: OCR words whose centres fall inside exact-text rectangles are dropped) and rebuilds the index, then re-applies the current query. Both lanes check the session revision, so stale results are discarded.

The text lane also owns the native document readers and processes read/reveal commands in priority order (reveal first). On each capture it tries `NativeTextReader::read` (a `TextPattern` Document queried by control-type condition) and falls back to `NativeControlReader::read` (named controls from a non-browser window). The control reader builds one cache request (Name, ControlType, IsOffscreen, BoundingRectangle) and calls `FindAllBuildCache` without setting `TreeScope` on the cache request; a `Text` child whose named container repeats the same accessible name is dropped so each row/control stays a single occurrence, and off-screen elements are never collapsed by their empty rectangles. Each retained control gets a stable block identity derived from its UI Automation RuntimeId, so repeated labels remain distinct and identities survive scrolling and re-reads. Blocks are returned to the UI as a `DocumentRead` message carrying the frame revision.

Structured extraction is chunked: `NativeTextReader` advances a cloned `TextPattern` range in bounded character-unit batches, verifies forward progress and yields between batches, and falls back from `Document` elements to other non-empty `TextPattern` providers. Reveals verify current text and uncovered/clipped bounds; a fixed toolbar covering the match triggers one small corrective scroll and recheck. Stale ranges or controls are reacquired once by local neighbor context; ties are rejected with excerpts. Unexplored coverage gaps make a jump proposed by `Navigator` carry the label "Jump to known result". Reading-flow joins are explicit: disconnected visual islands and hard boundaries never combine into a phrase, while contiguous/wrapped blocks join once and a crossing hit is owned by its starting block.

For navigation the UI sends one reveal request per pending move (`Navigation` revision checked on arrival). `NativeTextReader` clones its document range, moves endpoints in character units (CRLF counted once), verifies the occurrence text, calls `ScrollIntoView`, waits, and clips fresh bounding rectangles to the target window and monitor. `NativeControlReader` reacquires the live control from a fresh cached tree snapshot by RuntimeId, checks its type/name, and reveals it with `ScrollItemPattern` (walking ancestors when needed) before verifying fresh non-offscreen clipped bounds. A removed/changed control, stale revision or invalid span is rejected without moving the recorded selection. The UI commits the navigator selection only on a confirmed reply, then starts an automatic capture refresh so visible OCR highlights follow the scrolled view; status uses the progressive-results model (`1 of 3 · scan complete` when document coverage is complete).
