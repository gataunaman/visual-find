# Visual Find

![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg) ![Platform: Windows 10/11 x64](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-lightgrey.svg)

Visual Find is a native Windows utility for finding visible text anywhere on the monitor under your mouse cursor. Press **Ctrl+Shift+F**, type a word or phrase, and see matching text highlighted over the desktop. It reads a single screen capture with the installed Windows OCR engine, then searches the recognized text as you type.

The app runs in the notification area and uses Win32 controls, a worker thread, and a transparent highlight overlay. There is no browser shell or .NET application runtime.

**Browsers and other apps are read exactly, not guessed.** Alongside OCR, Visual Find asks the application in front (and the one under the cursor) which text it is showing, through Windows UI Automation, the interface screen readers use. A page zoomed far out, with 4-6 pixel text that no OCR can read, is searchable this way, in about a tenth of a second once the browser's accessibility is on. Results appear as soon as either source finishes: exact text replaces OCR wherever the application supplied it, and OCR still covers images, video, PDFs drawn as pictures, and apps that publish nothing. Highlight positions inside a line are taken from the pixels, so they follow the real spaces between words.

When search starts from the Windows desktop, it also reads the names and physical bounds of visible desktop shortcuts through Windows accessibility. This makes names such as **MinGW Installer** searchable even when OCR misses their shadowed lettering on wallpaper. Desktop shortcut matches highlight the full icon-and-label region; their full names can be searched even when Windows abbreviates the displayed label.

## Run

Extract `VisualFind-1.0.0-win-x64.zip` and run `VisualFind\VisualFind.exe`. Keep the accompanying documentation and license notices with the executable when redistributing it.

Practical supported configuration: **64-bit Windows 10 version 2004 or later, including Windows 11**, with at least one installed Windows OCR language. The portable executable statically links its GCC/C++ runtime components; no separately installed Visual C++ redistributable or .NET runtime is required. Windows system libraries and the Windows OCR component remain required. Other architectures and older Windows releases have not been established as supported.

1. Move the mouse cursor to the monitor you want to search.
2. Press **Ctrl+Shift+F**. The search box opens on that monitor while capture and OCR run on a worker thread.
3. Type while OCR finishes. Once recognition is ready, your current query is applied automatically; further edits search the cached text without another capture or OCR pass.
4. Press **Enter** for the next match or **Shift+Enter** for the previous one. **Ctrl+Shift+C** copies the selected match from its original source text (**Ctrl+Shift+L** the whole line, **Ctrl+Shift+K** the surrounding context), and a short context preview is shown for the active document occurrence. When the underlying document re-reads, the selected occurrence keeps its block identity even if rows are inserted above it; if it was removed, the highlight clears and the status reports the removal instead of selecting another identical label. While a movement is pending, a visible **Stop** button cancels it without changing the selected match; pressing the opposite direction cancels forward exploration and moves backward instead. Press **F6** to cycle the selected pane outward through discovered containing panes (shown with an outline). The selected match is blue; other matches are yellow. When the target exposes UI Automation text — a `TextPattern` document (for example Notepad) or named controls in a scrollable panel (lists and settings-like panes) — Enter/Shift+Enter also reach occurrences outside the visible area: the application is asked to scroll that occurrence into view, and its identity, text and fresh bounds are verified before the selection moves. A failed reveal leaves the last confirmed selection intact. Navigation wraps around after complete coverage is confirmed.

   **Pixel-only panes** (images, custom-painted panels, anything without accessible text) can be searched the same way with the visual scanner: **Ctrl+Enter** finds the next occurrence below, **Ctrl+Shift+Enter** the previous occurrence above, **F7** runs Find All across the pane, **F8** returns to the starting view, and **F9** resumes after a stop or partial result. The scanner is driven by one bounded movement at a time, verifies that the selected pane interior actually translates from pixels (not just a moving scrollbar), OCRs only the newly exposed padded band plus changed overlap regions, keeps a spatial index of recognized lines, separates sticky headers from moving body text, and reports progressive coverage (`3 of 8 found · searching below`, `… · scan complete`, `… · no further movement detected`). A pixel-only pane with no dependable end indicator stops on repeated stationary captures and reports the searched extent rather than claiming the document ended.

5. **Scroll** the content under the search box with the mouse wheel. Highlights hide while you scroll, then the monitor is re-read about 0.2 seconds after you stop (or once per second during a long scroll) and the current query is re-applied. Nothing runs while you are not scrolling.
6. Press **F5** to capture the monitor under the cursor again. Refresh preserves the query.
7. Press **Esc** or the close button to dismiss the search. Clicking the window you were searching keeps the search and its query open. Switching to an unrelated application hides the highlights and pauses the session while keeping the query; return to the target window or the search bar to resume with a fresh capture.

Drag the three-dot grip or an empty part of the search window to move it. The text field and buttons remain interactive. Each new search opens at the default upper-right position on the monitor under the cursor.

The app keeps running after a search closes. Right-click its notification-area icon and choose **Exit Visual Find** to stop it. The tray menu also offers **Search screen**; double-clicking the tray icon starts a search. Launching another copy activates the existing instance.

## Options

Use command-line arguments, or put them in a Windows shortcut's target:

```powershell
.\VisualFind.exe --hotkey Ctrl+Alt+G --language en-US --quiet
```

| Option | Behavior |
| --- | --- |
| `--hotkey Ctrl+Alt+G` | Changes the global shortcut. Use one or more of `Ctrl`/`Control`, `Shift`, `Alt`, and `Win`, joined with `+`, followed by exactly one letter or digit. At least one modifier is required. |
| `--language en-US` | Selects an installed Windows OCR language by its language tag. An unavailable language produces an error. |
| `--quiet` | Suppresses the startup tray notification. The tray icon and shortcut remain active. |
| `--no-page-text` | Turns off the accessibility reader; only OCR (and desktop icon names) is used. |
| `--advanced` | Parses quoted phrases, role filters (`button:save`, `checkbox:"automatic updates"`) and `-excluded` terms; ordinary literal queries stay literal without this flag. |
| `--regex` | Treats the query as a bounded regular expression (for example `INV-[0-9]{4}`), reporting invalid patterns inline instead of hanging. |
| `--case-sensitive` | Matches case exactly. |
| `--whole-words` | Matches only whole words. |
| `--ocr-variants` | Adds OCR-aware weighted approximate matching (visual substitutions such as `O`/`0`, `rn`/`m`) over OCR-derived text; provider text stays exact unless a fuzzy mode is explicitly selected. |

Without `--language`, Visual Find first tries the user's profile languages, then the first available installed OCR recognizer. These options are read when the first instance starts. Exit the existing instance before relaunching with different options.

If the shortcut is already registered by another app, Visual Find reports the conflict at startup. Choose another combination with `--hotkey`. To resolve a missing OCR language, add a language with its OCR feature in Windows Settings, then restart Visual Find.

## Search behavior and limits

- Ordinary searches are case-insensitive literal substrings. Unicode compatibility normalization and whitespace normalization apply to both OCR words and queries. Explicit startup options add bounded regex (`--regex`), case-sensitive and whole-word matching, advanced phrase/role/exclusion parsing (`--advanced`), and OCR-variant matching (`--ocr-variants`); there is no automatic unrestricted fuzzy correction.
- Phrases can span adjacent OCR words and line breaks. Recognition order determines phrase order; columns and complex layouts can produce unexpected joins.
- Substring matches highlight the whole recognized word rectangle. Phrases use one rectangle per recognized line. Overlapping substring occurrences are not counted separately.
- Each session searches a snapshot of one monitor. Mouse-wheel scrolling refreshes automatically, and moving or resizing the foreground target window triggers a coalesced refresh (about 0.16 seconds after motion settles, at most every 0.8 seconds during a continuous drag); scrollbar dragging, keyboard scrolling, playing video, or other page changes can still leave highlights out of date, so use **F5**. Visual Find also reads off-screen text where the target exposes it through UI Automation: a plain-text editor's `TextPattern` document (documented here with Notepad) or named controls in a scrollable panel (documented with a 100-row list and a left navigation pane). Enter/Shift+Enter asks the provider to scroll the requested occurrence into view, reacquires the control by its provider RuntimeId, checks its current text and clipped screen bounds, and refreshes the highlights; repeated labels keep distinct identities, the containing panel scrolls instead of unrelated panes, and a failed reveal leaves the last confirmed selection intact. This path is limited to non-browser desktop windows that expose such UI Automation text or controls; browsers, VS Code/Cursor, custom-painted panels and image-only content remain snapshot-only, so use **F5** there. Scroll detection uses a low-level mouse hook that is installed only while a search is open and sees wheel events only as a trigger; it does not record or store input.
- Off-screen navigation in supported providers now reads documents in bounded chunks, discovers multiple TextPattern/control providers, checks visibility beyond the control's own bounds, makes one corrective move when a fixed control covers a match, and recovers an expired handle once using local context; ambiguous ties are reported with excerpts instead of moved. Partial extraction marks unexplored gaps and labels a jump beyond them "Jump to known result". Visible OCR and provider results are merged once per match with exact provider spelling, provider geometry when current, and both locators. Disconnected visual observations are never concatenated; only explicitly contiguous or wrapped reading flow joins blocks for phrase search, and normalized expanded characters map back to complete source spans.
- Text read through accessibility is exact only for applications that publish it. The first search on a browser page after the browser starts (or after it has been idle) can take a second or two while the browser builds its accessibility tree; OCR results show meanwhile. Asking a browser for accessibility makes it keep that mode on, using some extra CPU and memory in the browser until it restarts. VS Code and Cursor are left to OCR because asking them can trigger their screen-reader prompt. Text hidden from view, covered by other windows, or too small to be drawn is ignored; wrapped-line positions are exact for the line and estimated by about a letter within it when the pixels do not show the spaces.
- Very small text with no accessibility text is retried automatically at 2x enlargement (which makes that session slower); small, low-contrast, stylized, rotated, or unsupported-language text may be missed or read incorrectly. Captures larger than the OCR engine's image-size limit are reduced before recognition, which can further affect small text.
- Protected video, capture-excluded windows, the secure desktop, and some exclusive full-screen content may not be captured. Compatibility depends on what Windows screen capture can read.
- The search box occupies the upper-right work area of the selected monitor and can cover some content visually. The app excludes the bar only while taking its own OCR screenshot, allowing it to read text behind the bar. Exclusion ends as soon as pixels are copied, so ordinary screenshots include the search bar and highlights. A screenshot taken during the brief capture step can still omit the bar. Highlights pass mouse input through. Clicking the window you were searching keeps the session and query; clicking another application pauses it, hides the highlights, and keeps the query available until you return to the target or the search bar. Other actions that end the session (Esc in the search bar, the close button, display changes) release its index and highlights.
- Display configuration changes close the active session. Coordinate tests cover scaling and negative monitor origins, but do not establish testing on every physical multi-monitor or DPI configuration.

The app code makes no network requests during normal operation. Captured pixels, recognized text and text read through accessibility stay in process memory; normal use does not save screenshots or OCR text to disk. Closing a session releases its index and overlay. An OCR operation already running may finish on the worker thread before its temporary memory is released; stale results are discarded. Diagnostic tools write timings, counts, and test outcomes.

## Build from source

Install MSYS2's **MinGW-w64 x64 GCC toolchain** (`mingw-w64-x86_64-gcc` and the `windres` tool provided by MinGW binutils), then make `g++.exe` and `windres.exe` available on the Windows `PATH`, normally from `C:\msys64\mingw64\bin`. Run this from the project root in Windows PowerShell:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test -Package
```

The script downloads the pinned build dependency **Microsoft.Windows.CppWinRT 2.0.250303.1** from NuGet on first use. Its `cppwinrt.exe` generates the C++ projections from the machine's `%WINDIR%\System32\WinMetadata`. The tool and generated headers are build inputs and are not shipped as a separate runtime. An internet connection is needed for that initial download; subsequent builds use the cached tool and projections.

The build produces `dist\VisualFind\VisualFind.exe`. `-Test` runs the search, session/document model, progress/selection, merge, targeting, control-reader, raster-alignment, scan/coverage, P0 and raster-replay tests. `-Package` copies the README, project license, documentation, and third-party notices into the portable folder and writes `dist\VisualFind-1.0.0-win-x64.zip`.

## Validation and measurements

`tests\search_tests.cpp` checks case-insensitive and substring matching, phrases, Unicode normalization, empty queries, hit spans, highlight geometry, image scaling, and negative monitor coordinates. It does not test OCR accuracy. `tests\model_tests.cpp` checks session revisions, refresh versus opening, focus pause/resume, navigation cancellation, late worker results, document search over a fake 100-row reader, and Enter/Shift+Enter selection when a reveal fails or coverage is incomplete, without a desktop or OCR engine. `tests\progress_tests.cpp` checks stable selection across inserted/deleted hits and ambiguity, and the progressive-status displays, without a desktop or OCR engine. `tests\merge_tests.cpp` checks merging OCR and structured occurrences, retained image text inside parent rectangles, and duplicate labels. `tests\targeting_tests.cpp` checks target/pane identity revisions, desktop/capture/content conversions (including negative monitor origins and separate axis scaling), clipping, and pointer pane-chain selection. `tests\control_reader_tests.cpp` drives the named-control reader on a 100-row ListView fixture (three identical `Automatic` labels on rows 8/48/86 plus a left navigation pane) and checks hit identity across re-reads, reveal bounds, left-nav stability, changed/removed controls and stale/invalid spans. `tests\alignment_tests.cpp` checks the worked overlap example, confident/reverse/horizontal shifts, repetitive-row ambiguity, blank and zero-overlap rejection, tiny-patch rejection, and a local edit inside the overlap. `tests\scan_tests.cpp` checks coverage intervals, gaps, unread OCR regions, boundary evidence, one-step movement, Find Next/Find All, manual cancellation, target gates, recovery, and revisiting. `tests\p0_tests.cpp` checks normalization source intervals (ligatures, combining marks, collapsed whitespace), reading-flow joins across blocks, disconnected islands and ambiguous joins, expanded selection source spans, ambiguity excerpts, unexplored-gap navigation labels, relayout cancellation, and pane-move coordinate ownership. `tests\control_reader_tests.cpp` also exercises live pane/ancestor discovery under the pointer. `tests\raster_fixture.hpp` and `tests\raster_replay_tests.cpp` add a deterministic generated pixel-only document fixture, recorded movement replay and 88 checks for P1: panel interior vs parent motion verification, 480 px overlap reconstruction, repetitive/blank/zero-overlap uncertainty, one-pixel incremental crop equality and pixel-count savings, fixed vs moving sticky labels across ten captures, spatial index interval lookup and bounded frame working set, return with five inserted rows, third-occurrence revisit with a changed scroll increment, progressive status, and release check B (finite raster document, lazy-loading list, endless feed). `tests\app_selection_tests.cpp` checks the live document re-read reconciliation path (15 checks). The P3 suites are `tests\p3_query_tests.cpp` (167 checks: role filters, advanced parsing/exclusions, bounded regex, Unicode spans, context previews and scroll markers) and `tests\p3_complex_tests.cpp` (170 checks: horizontal/wide-table traversal, nested panels, copy/focus actions and multiple windows). The optional P4 suite is `tests\p4_retrieval_tests.cpp` (115 checks: screenshot library, persistent indexes, screen history, visual example search and offline semantic ranking).

The build also creates a benchmark tool, an application compatibility probe, and interactive workflow checks. Run these separately on an unlocked interactive desktop, from the project root:

```powershell
.\build\VisualFind.Bench.exe
.\build\native-workflow.exe
.\build\control-workflow.exe
.\build\raster-workflow.exe
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tests\app_matrix.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tests\desktop_workflow.ps1
```

The benchmark shows its own text fixture and exercises capture, OCR, cached searches, overlay rendering, and app lifecycle behavior. `tests\native_workflow.cpp` opens a generated 100-row Notepad document whose rows 8, 48 and 86 share the label `Automatic`, drives the real hotkey, query, Enter and Shift+Enter, and checks that each reveal scrolls the expected row into view with current bounds while the search bar keeps foreground and edit focus. It creates and removes `build\native-fixture.txt`, requires Notepad, and changes foreground windows. `tests\control_workflow.cpp` creates a 100-row settings-like panel (left navigation list plus a scrollable ListView with the same three `Automatic` labels), drives the real hotkey, query, Enter and Shift+Enter, and checks each target row's fresh bounds, foreground/edit focus, that the left navigation pane stays still, and that a failed jump (row removed) keeps the last confirmed selection and reports the failure. It requires an unlocked interactive desktop. `tests\raster_workflow.cpp` creates a custom-painted image-only 100-row window with no text controls or accessibility, drives the real app with `Ctrl+Enter`, `Ctrl+Shift+Enter` and `F8`, and checks that pixel-aligned movement reveals rows 48 and 86, previous returns to row 48, Return moves back toward the start, and foreground/edit focus stay on the search bar. It requires an unlocked interactive desktop. `tests\app_matrix.ps1` opens the fixtures in installed applications: Chrome, Edge, an Edge PDF viewer, Notepad, VS Code, a raster image, a paused video frame, and Windows Settings. It writes per-application outcomes to `docs\application-test-results.json`. Missing applications, unavailable windows, and focus failures are reported rather than counted as passes. The matrix changes foreground windows while it runs and requires an unlocked interactive desktop.

The desktop workflow regression test requires a visible **MinGW Installer** desktop shortcut on the cursor monitor. It temporarily minimizes windows and checks the real global hotkey, exact shortcut match and physical bounds, refresh, screenshot inclusion, and custom icon. Results are in `docs\desktop-validation.json`.

See [measured performance and test scope](docs/performance.md) for recorded results and limitations. The existence of a test or fixture does not imply that every application, language, display, or Windows version has passed it.

The implementation is described in [architecture](docs/architecture.md). Project code is under the [MIT license](LICENSE); bundled third-party notices are indexed in [licenses/README.md](licenses/README.md).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md), and the [changelog](CHANGELOG.md).
