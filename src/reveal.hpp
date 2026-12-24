#pragma once
#include "document_reader.hpp"
#include <optional>
#include <string>
#include <vector>

namespace vf {

struct MoveOutcome {
    bool moved{};     // a new occurrence was revealed and committed
    bool failed{};    // reveal was attempted but not confirmed; selection stayed unchanged
    bool wrapped{};   // the move crossed a confirmed boundary because coverage is complete
    bool boundary{};  // no further candidate exists and coverage is not confirmed complete
    bool unexploredGap{};  // candidate lies beyond an interval not yet inspected
    bool jumpToKnown{};    // action is labelled "Jump to known result" rather than silent skip
    std::wstring actionLabel;
    std::wstring error;
    std::size_t index{};  // selected index after the attempt (hits().size() == none)
    std::optional<Hit> selected;
    std::vector<Box> regions;
};

// A candidate occurrence for a directional move, before its reveal is confirmed.
struct Proposal {
    std::optional<Hit> hit;
    std::size_t index{};  // current selected index when boundary; candidate index otherwise
    bool wrapped{};
    bool boundary{};
    bool unexploredGap{};
    bool jumpToKnown{};
    std::wstring actionLabel;
};

// Directional selection over a reading-order hit list. Selection only moves after the target is
// verified; a failed reveal keeps the last confirmed occurrence. Wrapping is allowed only when
// the caller established complete coverage.
class Navigator {
    std::vector<Hit> hits_;
    std::optional<std::size_t> selection_;
    bool complete_{true};
    // Boundary i means an unexplored interval lies between hit i and hit i+1. Passing one is
    // never silent: the proposal is labelled "Jump to known result" until the gap is inspected.
    std::vector<std::size_t> gaps_;
    bool gapBetween(std::size_t from, std::size_t to) const {
        if (to <= from) return false;
        for (std::size_t boundary : gaps_)
            if (boundary >= from && boundary < to) return true;
        return false;
    }
public:
    void setHits(std::vector<Hit> hits, std::optional<std::size_t> initial = std::nullopt,
                 bool complete = true) {
        hits_ = std::move(hits);
        complete_ = complete;
        gaps_.clear();
        if (hits_.empty()) { selection_.reset(); return; }
        selection_ = initial && *initial < hits_.size() ? *initial : 0;
    }
    void clear() { hits_.clear(); selection_.reset(); complete_ = true; gaps_.clear(); }
    void setGaps(std::vector<std::size_t> gaps) {
        gaps_.clear();
        for (std::size_t boundary : gaps)
            if (boundary + 1 < hits_.size()) gaps_.push_back(boundary);
        std::sort(gaps_.begin(), gaps_.end());
        gaps_.erase(std::unique(gaps_.begin(), gaps_.end()), gaps_.end());
    }
    void markGap(std::size_t boundary) {
        if (boundary + 1 >= hits_.size()) return;
        if (std::find(gaps_.begin(), gaps_.end(), boundary) == gaps_.end())
            gaps_.push_back(boundary);
        std::sort(gaps_.begin(), gaps_.end());
    }
    // Marks the interval between `boundary` and `boundary + 1` as inspected; returns true when a
    // gap was actually present.
    bool inspectGap(std::size_t boundary) {
        const auto found = std::find(gaps_.begin(), gaps_.end(), boundary);
        if (found == gaps_.end()) return false;
        gaps_.erase(found);
        return true;
    }
    const std::vector<std::size_t>& gaps() const { return gaps_; }
    const std::vector<Hit>& hits() const { return hits_; }
    bool complete() const { return complete_; }
    bool hasSelection() const { return selection_.has_value(); }
    std::size_t selectedIndex() const { return selection_.value_or(hits_.size()); }
    std::optional<Hit> selected() const {
        return selection_ ? std::optional<Hit>(hits_[*selection_]) : std::nullopt;
    }
    bool selectIndex(std::size_t index) {
        if (index >= hits_.size()) return false;
        selection_ = index;
        return true;
    }

    // Picks the candidate for a directional move without revealing it. The selection only changes
    // through commit() after the candidate has been verified.
    Proposal propose(int direction) const {
        Proposal proposal;
        proposal.index = selectedIndex();
        if (hits_.empty() || direction == 0) { proposal.boundary = true; return proposal; }
        const std::size_t count = hits_.size();
        std::size_t candidate = 0;
        bool wrap = false;
        if (!selection_) {
            candidate = direction > 0 ? 0 : count - 1;
        } else {
            const std::size_t current = *selection_;
            if (direction > 0) {
                if (current + 1 < count) candidate = current + 1;
                else if (complete_) { candidate = 0; wrap = true; }
                else { proposal.boundary = true; return proposal; }
            } else {
                if (current > 0) candidate = current - 1;
                else if (complete_) { candidate = count - 1; wrap = true; }
                else { proposal.boundary = true; return proposal; }
            }
        }
        proposal.hit = hits_[candidate];
        proposal.index = candidate;
        proposal.wrapped = wrap;
        if (!wrap && selection_) {
            const std::size_t current = *selection_;
            if (direction > 0 && gapBetween(current, candidate)) {
                proposal.unexploredGap = true;
                proposal.jumpToKnown = true;
                proposal.actionLabel = L"Jump to known result";
            } else if (direction < 0 && gapBetween(candidate, current)) {
                proposal.unexploredGap = true;
                proposal.jumpToKnown = true;
                proposal.actionLabel = L"Jump to known result";
            }
        }
        return proposal;
    }

    // Commits a verified candidate. Returns false for an unknown index.
    bool commit(std::size_t index) {
        if (index >= hits_.size()) return false;
        selection_ = index;
        return true;
    }

    // `direction` > 0 selects the next hit in reading order; < 0 selects the previous. `reveal`
    // confirms the candidate and returns its current geometry; it is the only authority that can
    // move the selection.
    template<class Reveal>
    MoveOutcome move(int direction, Reveal&& reveal) {
        MoveOutcome outcome;
        outcome.index = selectedIndex();
        outcome.selected = selected();
        if (hits_.empty() || direction == 0) { outcome.boundary = true; return outcome; }

        const Proposal proposal = propose(direction);
        if (proposal.boundary) { outcome.boundary = true; return outcome; }
        outcome.unexploredGap = proposal.unexploredGap;
        outcome.jumpToKnown = proposal.jumpToKnown;
        outcome.actionLabel = proposal.actionLabel;
        RevealResult result = reveal(*proposal.hit);
        if (!result.confirmed) {
            outcome.failed = true;
            outcome.error = result.error;
            return outcome;  // last confirmed selection stays intact
        }
        commit(proposal.index);
        outcome.moved = true;
        outcome.wrapped = proposal.wrapped;
        outcome.index = proposal.index;
        outcome.selected = proposal.hit;
        outcome.regions = std::move(result.regions);
        return outcome;
    }
};

}  // namespace vf
