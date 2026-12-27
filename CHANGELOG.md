# Changelog

All notable changes are documented here. Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added
- P2 live geometry updates: while a search is active, moving, resizing or reflowing the target window coalesces into a debounced refresh (about 160 ms idle, 800 ms maximum) so highlights follow the target instead of staying on stale pixels; bursts are coalesced and pending reveals are cancelled first.
- P2 stable selection across document changes: the selected occurrence is tracked by block identity, source span and context on every document re-read; inserting rows above keeps the row identity and updates its ordinal, an edit that cannot be matched uniquely reports removal and clears the drawn highlight instead of substituting another identical label.
- P4 optional retrieval models (archived, separate from live navigable occurrences): screenshot library import with content-addressed paths/blocks/words and viewer transforms, persistent document indexes keyed by file identity/revision/configuration/geometry, timestamped screen-history intervals, crop-based visual-example matching across scales/DPI, and offline semantic passage ranking with supporting-passage highlights. Deterministic coverage lives in `tests\p4_retrieval_tests.cpp` (115 checks); no network or new dependency is used.
- P3 typed query modes: `--advanced` parses quoted phrases, role filters and exclusions (`"save as" -pdf`, `checkbox:"automatic updates"`), `--regex` runs a bounded pattern engine with inline invalid-pattern errors (`INV-[0-9]{4}`), and `--case-sensitive`, `--whole-words` and `--ocr-variants` select the remaining matching modes. Ordinary input stays literal by default (a path such as `C:\Users\Fikry` is preserved).
- P3 result actions and context previews: `Ctrl+Shift+C` copies the selected match from original source spans (preserving case/punctuation and logical order across wrapped blocks), `Ctrl+Shift+L` copies its line and `Ctrl+Shift+K` copies surrounding context; the search status shows a short context excerpt for the selected occurrence.
- P1 visual search for pixel-only panes: `Ctrl+Enter`/`Ctrl+Shift+Enter` find the next/previous occurrence in an image-only or custom-painted document by moving the pane one verified step at a time, `F7` runs Find All, `F8` returns to the starting view and `F9` resumes. Each accepted move is verified from pixels (interior translation, still surroundings, unexpected parent motion stops the child scan); OCR runs only on the newly exposed padded band and dirty overlap regions; recognized lines are merged into a spatial index with bounded frame memory; sticky headers/form titles are separated from moving body text; and progressive status reports coverage, unread regions, completion, or "no further movement detected" honestly.
- Replayable raster fixture and deterministic tests (`tests/raster_fixture.hpp`, `tests/raster_replay_tests.cpp`): generated image-only documents, recorded movement trace with replay, and checks for overlap/repetition/uncertainty, pixel-count savings for incremental OCR, sticky vs moving labels, 100-view index stability and bounded frame bytes, Return after inserted rows, third-occurrence revisit after a changed scroll increment, lazy-loading and endless-feed stop behavior. Live pixel-only workflow in `tests/raster_workflow.cpp`.
- P0 completion: visible Stop control cancels navigation movement while keeping the last confirmed selection; F6 cycles the discovered pane/ancestor chain outward under the pointer with an outline; changing tabs/panes opens a fresh target revision and discards stale work.
- One query now merges visible OCR with structured provider occurrences for rendering and navigation, keeping exact provider spelling, current provider geometry and both provider and visual locators. Disconnected visual islands are never joined into a phrase; only explicitly contiguous/wrapped reading edges join across chunks, and normalization maps expanded/combined characters back to complete source intervals.
- Structured extraction reads TextPattern documents in bounded character-unit chunks with forward-progress checks, broadens provider discovery beyond a single Document element and control roles, verifies reveals beyond control/clip bounds, makes one corrective move for covered matches, and recovers expired handles once by local context (rejecting ambiguous ties with excerpts).
- Unconfident or partial document coverage marks unexplored gaps so a jump beyond one is labelled "Jump to known result" instead of silently skipping nearer matches.
- Off-screen navigation in non-browser desktop windows that expose UI Automation text: `TextPattern` documents such as Notepad, and named controls in scrollable panels such as long lists/settings-like panes. Enter and Shift+Enter scroll the next or previous occurrence into view, verify its text, stable control identity and fresh bounds, keep the selected control's panel scrolled without moving unrelated panes, and keep the last confirmed selection when a reveal fails. Repeated identical labels stay distinct. When full-document coverage is available, the status line reports the current position and completion (for example `2 of 3 · scan complete`).
- Exact text from the application itself (UI Automation): browsers and other apps are searchable at any zoom, including pages whose text is too small for OCR. Highlights follow the real word positions in the pixels.
- `--no-page-text` option.
- OCR runs on several horizontal strips at once (about 1.6-1.9x faster), and shows its first result before any enlarged second pass.
- Automatic refresh while scrolling: mouse-wheel scrolling over the searched monitor hides stale highlights and re-reads the screen once scrolling pauses.

### Fixed
- Table cells (such as GitHub's "1 hour ago"), list items, menu items, tabs, checkboxes and column headers are now read through accessibility too; browsers expose their text only as the element name. Containers that merely repeat the items inside them are dropped, and a browser whose query fails is retried instead of being treated as empty.
- Small text (for example zoomed-out web pages) is now read: from the application's own text where it publishes it, otherwise by recognizing an enlarged copy of the same screenshot (no second capture).

### Changed
- F5 and automatic refreshes keep a dragged search bar in place when the cursor stays on the same monitor.
- Clicking the window being searched keeps the search open with its query. Switching to an unrelated window pauses the search (highlights hide, the query remains); returning to the target window or the search bar resumes it with a fresh capture.

## [1.0.0]

- Initial release: global hotkey, Windows OCR, live search, highlight overlay, tray icon, desktop shortcut labels.
