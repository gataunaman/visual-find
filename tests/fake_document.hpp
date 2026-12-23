#pragma once
#include "../src/document.hpp"
#include "../src/document_reader.hpp"
#include <set>
#include <string>
#include <vector>

namespace vf::test {

// A deterministic 100-row document. Rows 8, 48 and 86 carry the same label (by default
// "Automatic"); every other row has unique text. Reveal confirms the requested row identity and
// can be told to fail for selected rows, without any desktop or OCR provider.
class FakeDocumentProvider : public vf::DocumentProvider {
public:
    static constexpr int RowCount = 100;

    std::set<vf::Id> failingBlocks;  // row IDs whose reveal fails until removed
    int revealCalls{};
    int successfulReveals{};
    vf::Id lastRevealed{};
    std::set<vf::Id> revealedRows;

    explicit FakeDocumentProvider(std::wstring label = L"Automatic") : label_(std::move(label)) {}

    std::vector<vf::Block> read() override {
        std::vector<vf::Block> rows;
        rows.reserve(RowCount);
        for (int row = 1; row <= RowCount; ++row) {
            const bool repeated = row == 8 || row == 48 || row == 86;
            const std::wstring text = repeated ? label_ : (L"Setting row " + std::to_wstring(row));
            rows.push_back(vf::makeBlock(vf::Id(row), 1, 1, text,
                                         {vf::ControlRef{1, vf::Id(row), 1}}));
        }
        return rows;
    }

    vf::RevealResult reveal(const vf::Hit& hit) override {
        ++revealCalls;
        vf::RevealResult result;
        if (hit.block < 1 || hit.block > RowCount) {
            result.error = L"Unknown row";
            return result;
        }
        if (failingBlocks.count(hit.block)) {
            result.error = L"Reveal failed for row " + std::to_wstring(hit.block);
            return result;
        }
        const bool repeated = hit.block == 8 || hit.block == 48 || hit.block == 86;
        const auto expected = vf::normalize(label_);
        if (!repeated || hit.revision != 1 || hit.begin != 0 || hit.end != expected.size()) {
            result.error = L"Unexpected occurrence";
            return result;
        }
        result.confirmed = true;
        const double y = double(hit.block - 1) * 24.0 + 40.0;
        result.regions.push_back(vf::Box{20.0, y, 220.0, 20.0});
        ++successfulReveals;
        lastRevealed = hit.block;
        revealedRows.insert(hit.block);
        return result;
    }

    const std::wstring& label() const { return label_; }
private:
    std::wstring label_;
};

}  // namespace vf::test
