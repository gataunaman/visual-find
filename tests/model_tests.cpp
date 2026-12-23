#include "../src/session.hpp"
#include "../src/document.hpp"
#include "../src/reveal.hpp"
#include "fake_document.hpp"
#include <iostream>
#include <stdexcept>

void check(bool condition, const char* name) {
    if (!condition) throw std::runtime_error(name);
    std::cout << "PASS " << name << '\n';
}

int main() {
    try {
        using namespace vf;
        const TargetId target{1234, 0x100};
        const TargetId other{5678, 0x200};

        SessionState session;
        check(!session.active() && session.phase() == SessionPhase::Closed, "a new session is closed");
        check(!session.acceptsSession(0), "closed session rejects all work");

        // --- open / query revisions ---
        session.open(target);
        const auto opened = session.revision();
        check(session.active() && session.phase() == SessionPhase::Running &&
              session.focus() == FocusOwner::SearchBar && session.target() == target &&
              session.query().empty(), "open starts a running session on the target");
        check(opened.session > 0 && session.acceptsSession(opened.session) &&
              session.acceptsFrame(opened), "fresh open accepts its own work");

        const auto sampled = session.refresh();
        check(sampled.frame == opened.frame + 1 && sampled.session == opened.session &&
              sampled.query == opened.query, "refresh advances only the frame revision");
        check(session.acceptsFrame(sampled) && !session.acceptsFrame(opened),
              "refresh rejects the older frame");
        check(session.acceptsQuery(sampled) && !session.acceptsQuery(opened),
              "refresh rejects results tied to the older frame");

        const auto q1 = session.editQuery(L"automatic");
        check(session.query() == L"automatic" && q1.query == sampled.query + 1 &&
              q1.frame == sampled.frame && q1.session == sampled.session,
              "query edit advances only the query revision");
        check(session.acceptsQuery(q1) && !session.acceptsQuery(sampled),
              "query edit rejects old result lists");
        check(session.acceptsFrame(sampled) && session.acceptsFrame(session.current()),
              "query edit keeps the current pixel frame");
        check(session.editQuery(L"automatic").query == q1.query,
              "re-applying the same query does not bump its revision");

        // --- focus: click target keeps session; unrelated pauses; return resumes ---
        auto change = session.focus(FocusOwner::Target);
        check(!change.paused && !change.resumed && session.active() &&
              session.phase() == SessionPhase::Running && session.query() == L"automatic" &&
              session.revision().layout == q1.layout && session.revision().session == q1.session,
              "clicking the target keeps the query and session running");
        check(session.acceptsFrame(q1), "target activation keeps the current frame acceptable");

        const auto nav = session.requestNavigation();
        check(nav > 0 && session.navigationCurrent(nav), "navigation request is current while running");
        change = session.focus(FocusOwner::Other);
        check(change.paused && session.phase() == SessionPhase::Paused &&
              session.focus() == FocusOwner::Other && session.query() == L"automatic" &&
              session.revision().session == q1.session,
              "an unrelated window pauses and keeps the query");
        check(!session.navigationCurrent(nav), "pausing invalidates pending navigation");
        check(!session.acceptsFrame(q1), "paused session rejects worker results");
        check(session.requestNavigation() == 0, "no navigation may start while paused");

        const auto pausedRevision = session.revision();
        change = session.focus(FocusOwner::Target);
        check(change.resumed && !change.paused && session.phase() == SessionPhase::Running &&
              session.revision().layout == pausedRevision.layout + 1 &&
              session.revision().session == pausedRevision.session &&
              session.query() == L"automatic",
              "returning to the target asks for a fresh geometry check and keeps the query");
        check(!session.acceptsFrame(q1) && !session.acceptsQuery(q1),
              "work from before the pause is rejected after resuming");
        const auto resumed = session.refresh();
        check(session.acceptsFrame(resumed), "a fresh sample is accepted after resuming");

        // Returning to the bar from pause also resumes; moving bar<->target does not.
        session.focus(FocusOwner::Other);
        change = session.focus(FocusOwner::SearchBar);
        check(change.resumed && session.phase() == SessionPhase::Running &&
              session.focus() == FocusOwner::SearchBar && session.query() == L"automatic",
              "returning to the search bar resumes and preserves the query");
        change = session.focus(FocusOwner::Target);
        check(!change.resumed && !change.paused && session.focus() == FocusOwner::Target,
              "moving between bar and target needs no geometry refresh");
        change = session.focus(FocusOwner::SearchBar);
        check(!change.resumed && session.focus() == FocusOwner::SearchBar,
              "moving back to the bar does not reset anything");

        // --- late worker messages (frame 4 arrives after frame 5; query changes; window switch) ---
        {
            SessionState late;
            late.open(target);
            const auto frame4 = late.refresh();
            const auto query1 = late.editQuery(L"automatic");
            check(query1.query == frame4.query + 1, "query edit has its own revision within the session");
            const auto frame5 = late.refresh();
            late.editQuery(L"momentum");  // second query while frame 4 is pending
            check(!late.acceptsFrame(frame4) && !late.acceptsQuery(frame4),
                  "frame 4 OCR is discarded once frame 5 is current");
            check(late.acceptsFrame(frame5) && !late.acceptsQuery(frame5),
                  "frame 5 is accepted but the superseded query result is not");
            const auto currentQuery = late.editQuery(L"velocity");
            check(late.acceptsQuery({frame5.session, frame5.layout, frame5.frame, currentQuery.query}),
                  "current frame and current query are both accepted");

            late.focus(FocusOwner::Target);
            late.changeTarget(other);
            check(late.revision().session != frame5.session,
                  "switching windows starts a new session revision");
            check(late.query() == L"velocity", "target change keeps the typed query for editing");
            check(!late.acceptsFrame({frame5.session, frame5.layout, frame5.frame, currentQuery.query}) &&
                  !late.acceptsQuery({frame5.session, frame5.layout, frame5.frame, currentQuery.query}),
                  "no result from the old window is accepted in the new one");
        }

        // --- refresh vs opening: late frames and close invalidate old work ---
        {
            SessionState late;
            late.open(target);
            const auto old = late.revision();
            late.editQuery(L"automatic");
            const auto beforeRefresh = late.refresh();
            const auto afterRefresh = late.refresh();
            check(afterRefresh.session == beforeRefresh.session &&
                  afterRefresh.session == old.session &&
                  afterRefresh.query == beforeRefresh.query,
                  "refresh keeps target, session, and query");
            check(!late.acceptsFrame(beforeRefresh) && late.acceptsFrame(afterRefresh),
                  "a delayed frame from before refresh is rejected");
            const auto navigated = late.requestNavigation();
            late.editQuery(L"other");
            check(!late.navigationCurrent(navigated), "editing the query cancels pending movement");

            const auto staying = late.requestNavigation();
            check(late.navigationCurrent(staying), "navigation can be requested again");
            late.cancelNavigation();
            check(!late.navigationCurrent(staying), "manual interference invalidates navigation");
            const auto next = late.requestNavigation();
            check(next > staying && late.navigationCurrent(next) && !late.navigationCurrent(staying),
                  "navigation IDs increase monotonically");

            const auto sessionBeforeClose = late.revision().session;
            const auto frameBeforeClose = late.revision();
            late.close();
            check(!late.active() && late.phase() == SessionPhase::Closed && late.query().empty() &&
                  late.revision().session != sessionBeforeClose,
                  "closing invalidates the session revision and clears the query");
            check(!late.acceptsFrame(frameBeforeClose) && !late.acceptsSession(sessionBeforeClose) &&
                  !late.navigationCurrent(next), "closed session rejects late results and navigation");

            late.open(target);
            const auto reopened = late.revision();
            check(reopened.session != sessionBeforeClose && late.query().empty() &&
                  late.focus() == FocusOwner::SearchBar && !late.acceptsFrame(frameBeforeClose),
                  "a new session does not accept the previous session's work");
        }
        // --- closed/focus edge cases ---
        {
            SessionState s;
            check(s.refresh().session == 0 && s.editQuery(L"x").session == 0 &&
                  s.requestNavigation() == 0 && !s.navigationCurrent(0) &&
                  s.query().empty(), "closed session ignores refresh, edits, and navigation");
            s.focus(FocusOwner::Other);
            check(!s.active() && s.focus() == FocusOwner::None,
                  "focus changes are ignored while closed");
            s.open(target);
            const auto first = s.revision();
            const auto nav = s.requestNavigation();
            s.focus(FocusOwner::SearchBar);  // same owner: no-op
            check(s.navigationCurrent(nav) && s.revision() == first,
                  "re-focusing the current owner changes nothing");
            s.open(other);
            const auto second = s.revision();
            check(second.session > first.session && s.target() == other && s.query().empty() &&
                  s.focus() == FocusOwner::SearchBar && !s.acceptsFrame(first) &&
                  !s.navigationCurrent(nav), "opening a new session replaces the active one");
            s.changeTarget(other);
            check(s.revision() == second, "re-setting the same target changes nothing");
            s.focus(FocusOwner::Target);
            s.changeTarget(TargetId{});
            check(s.phase() == SessionPhase::Paused && !s.target().valid() &&
                  s.requestNavigation() == 0, "an invalid target pauses the session");
            s.changeTarget(target);
            check(s.phase() == SessionPhase::Running && s.target() == target &&
                  s.revision().session > second.session, "a new valid target resumes on a new session");
            const auto targetRevision = s.revision();
            s.focus(FocusOwner::Other);
            check(!s.navigationCurrent(0) && !s.acceptsSession(targetRevision.session + 1),
                  "zero and foreign navigation IDs are never current");
        }
        // --- document search and fake 100-row reader navigation ---
        {
            test::FakeDocumentProvider provider;
            DocumentIndex document(provider.read());
            check(document.blocks().size() == 100, "fake reader exposes 100 rows");
            check(document.blocks().front().originalOffsets.size() ==
                      document.blocks().front().normalized.size() + 1 &&
                  document.blocks().front().originalOffsets.front() == 0,
                  "blocks carry a normalized-to-source boundary map");
            const auto hits = document.find(L"automatic");
            check(hits.size() == 3 && hits[0].block == 8 && hits[1].block == 48 &&
                  hits[2].block == 86 && hits[0].begin == 0 && hits[0].end == 9,
                  "document search finds three identical labels in reading order");
            check(document.find(L"setting row 17").size() == 1 &&
                  document.find(L"automatic setting").empty(),
                  "document search stays inside each block");
            check(document.find(L"").empty() && document.find(L" \t\n").empty(),
                  "empty document query has no hits");

            Navigator nav;
            nav.setHits(hits, 1);  // row 48 is the visible occurrence when the query is typed
            check(nav.hasSelection() && nav.selectedIndex() == 1 && nav.selected()->block == 48,
                  "visible hit is the initial selection");
            auto reveal = [&](const Hit& hit) { return provider.reveal(hit); };

            auto out = nav.move(+1, reveal);
            check(out.moved && !out.failed && !out.wrapped && out.selected &&
                  out.selected->block == 86 && nav.selected()->block == 86 && out.index == 2 &&
                  !out.regions.empty(),
                  "Enter reveals the next off-screen occurrence");
            out = nav.move(-1, reveal);
            check(out.moved && !out.wrapped && out.selected->block == 48 &&
                  nav.selected()->block == 48, "Shift+Enter returns to the previous occurrence");
            out = nav.move(-1, reveal);
            check(out.moved && out.selected->block == 8 && nav.selected()->block == 8 &&
                  out.index == 0, "Shift+Enter continues to the earlier occurrence");

            // A failed reveal leaves the last confirmed occurrence selected.
            provider.failingBlocks.insert(48);
            const int callsBefore = provider.revealCalls;
            const int successesBefore = provider.successfulReveals;
            out = nav.move(+1, reveal);
            check(!out.moved && out.failed && out.error == L"Reveal failed for row 48" &&
                  provider.revealCalls == callsBefore + 1 &&
                  provider.successfulReveals == successesBefore && nav.selected()->block == 8 &&
                  out.selected && out.selected->block == 8 && out.index == 0,
                  "failed reveal keeps the last confirmed selection intact");
            provider.failingBlocks.clear();

            // With complete coverage a boundary move wraps only after a confirmed reveal.
            const auto wrapped = nav.move(-1, reveal);
            check(wrapped.moved && wrapped.wrapped && !wrapped.failed &&
                  wrapped.selected->block == 86 && nav.selected()->block == 86 &&
                  provider.lastRevealed == 86,
                  "previous from the first hit wraps to the last hit when coverage is complete");
            out = nav.move(+1, reveal);
            check(out.moved && out.wrapped && out.selected->block == 8 &&
                  nav.selected()->block == 8, "next from the last hit wraps to the first hit");
            out = nav.move(+1, reveal);
            check(out.moved && !out.wrapped && out.selected->block == 48 &&
                  nav.selected()->block == 48, "next after wrapping continues in reading order");
            check(provider.revealCalls == 7 && provider.successfulReveals == 6,
                  "navigation attempted reveal for every move and committed only confirmed ones");

            // Without confirmed coverage, the edges report a boundary instead of wrapping.
            Navigator partial;
            partial.setHits(hits, 2, false);
            const int partialCallsBefore = provider.revealCalls;
            out = partial.move(+1, reveal);
            check(out.boundary && !out.moved && !out.failed && !out.wrapped &&
                  partial.selected()->block == 86 && provider.revealCalls == partialCallsBefore,
                  "incomplete coverage reports the boundary without wrapping or revealing");
            partial.setHits(hits, 0, false);
            out = partial.move(-1, reveal);
            check(out.boundary && !out.moved && partial.selected()->block == 8 &&
                  provider.revealCalls == partialCallsBefore,
                  "backward boundary with incomplete coverage also does not wrap");
            out = partial.move(+1, reveal);
            check(out.moved && out.selected->block == 48, "moves within known coverage still work");

            // An empty hit list reports a boundary and keeps no selection.
            Navigator empty;
            empty.setHits({});
            out = empty.move(+1, reveal);
            check(out.boundary && !out.moved && !out.failed && !empty.hasSelection(),
                  "empty hit list reports a boundary");
        }
        std::cout << "All session tests passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
