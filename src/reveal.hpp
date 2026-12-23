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
    std::wstring error;
    std::size_t index{};  // selected index after the attempt (hits().size() == none)
    std::optional<Hit> selected;
    std::vector<Box> regions;
};

// Directional selection over a reading-order hit list. Selection only moves after the target is
// verified; a failed reveal keeps the last confirmed occurrence. Wrapping is allowed only when
// the caller established complete coverage.
class Navigator {
    std::vector<Hit> hits_;
    std::optional<std::size_t> selection_;
    bool complete_{true};
public:
    void setHits(std::vector<Hit> hits, std::optional<std::size_t> initial = std::nullopt,
                 bool complete = true) {
        hits_ = std::move(hits);
        complete_ = complete;
        if (hits_.empty()) { selection_.reset(); return; }
        selection_ = initial && *initial < hits_.size() ? *initial : 0;
    }
    void clear() { hits_.clear(); selection_.reset(); complete_ = true; }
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

    // `direction` > 0 selects the next hit in reading order; < 0 selects the previous. `reveal`
    // confirms the candidate and returns its current geometry; it is the only authority that can
    // move the selection.
    template<class Reveal>
    MoveOutcome move(int direction, Reveal&& reveal) {
        MoveOutcome outcome;
        outcome.index = selectedIndex();
        outcome.selected = selected();
        if (hits_.empty() || direction == 0) { outcome.boundary = true; return outcome; }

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
                else { outcome.boundary = true; return outcome; }
            } else {
                if (current > 0) candidate = current - 1;
                else if (complete_) { candidate = count - 1; wrap = true; }
                else { outcome.boundary = true; return outcome; }
            }
        }

        RevealResult result = reveal(hits_[candidate]);
        if (!result.confirmed) {
            outcome.failed = true;
            outcome.error = result.error;
            return outcome;  // last confirmed selection stays intact
        }
        selection_ = candidate;
        outcome.moved = true;
        outcome.wrapped = wrap;
        outcome.index = candidate;
        outcome.selected = hits_[candidate];
        outcome.regions = std::move(result.regions);
        return outcome;
    }
};

}  // namespace vf
