#include "../src/merge.hpp"
#include "../src/document.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

void check(bool condition, const char* name) {
    if (!condition) throw std::runtime_error(name);
    std::cout << "PASS " << name << '\n';
}

namespace {

using namespace vf;

const ControlRef* controlLocator(const Occurrence& occurrence) {
    for (const auto& locator : occurrence.locators)
        if (const auto* control = std::get_if<ControlRef>(&locator)) return control;
    return nullptr;
}

const VisualRef* visualLocator(const Occurrence& occurrence) {
    for (const auto& locator : occurrence.locators)
        if (const auto* visual = std::get_if<VisualRef>(&locator)) return visual;
    return nullptr;
}

int visualLocatorCount(const Occurrence& occurrence) {
    int count = 0;
    for (const auto& locator : occurrence.locators)
        if (std::holds_alternative<VisualRef>(locator)) ++count;
    return count;
}

bool inside(const Box& inner, const Box& outer) {
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.width <= outer.x + outer.width &&
           inner.y + inner.height <= outer.y + outer.height;
}

}  // namespace

int main() {
    try {
        using namespace vf;

        // Layout: one pane with a Save button, Save inside an embedded image, and Save in a
        // paragraph. Accessibility supplies the button control and a large parent label that
        // covers the button, image and paragraph children.
        const Box buttonRect{40, 20, 96, 32};
        const Box imageRect{40, 76, 240, 64};
        const Box parentRect{20, 8, 420, 210};
        const Box buttonOcr{60, 26, 52, 20};
        const Box imageOcr{110, 98, 44, 18};
        const Box paragraphOcr{86, 170, 38, 18};

        const VisualSource visual{7, 1, 2, {
            {L"SAVE", buttonOcr, 0},
            {L"Save", imageOcr, 1},
            {L"Click", {40, 170, 38, 18}, 2},
            {L"Save", paragraphOcr, 2},
            {L"to", {132, 170, 18, 18}, 2},
            {L"apply", {158, 170, 38, 18}, 2},
        }};

        const Block buttonBlock = makeBlock(10, 7, 3, L"Save", {ControlRef{1, 100, 3}});
        const Block parentBlock = makeBlock(11, 7, 3, L"Save", {ControlRef{1, 1, 3}});
        const DocumentIndex document({buttonBlock, parentBlock});
        const auto documentHits = document.find(L"save");
        check(documentHits.size() == 2 &&
              documentHits[0].block == 10 && documentHits[1].block == 11,
              "structured blocks provide two normalized Save hits");

        const auto buttonStructured = structuredOccurrence(buttonBlock, documentHits[0], {buttonRect});
        const auto parentStructured = structuredOccurrence(parentBlock, documentHits[1], {parentRect});
        check(buttonStructured.text == L"Save" && buttonStructured.context == L"save" &&
              buttonStructured.begin == 0 && buttonStructured.end == 4 &&
              parentStructured.text == L"Save" && parentStructured.context == L"save",
              "structured occurrences keep exact provider spelling and separate normalized context");
        check(inside(buttonOcr, buttonRect) && inside(imageOcr, imageRect) &&
              inside(buttonRect, parentRect) && inside(imageRect, parentRect) &&
              inside(paragraphOcr, parentRect),
              "fixture geometry places all three children inside the large parent label");

        // --- feature 5 test: button merged, image OCR only, paragraph, large parent label ---
        {
            const auto merged = mergeOccurrences(L"save", {visual},
                                                 {buttonStructured, parentStructured});
            check(merged.size() == 3, "three Save occurrences after merging");

            const auto& button = merged[0];
            check(button.fromVisual && button.fromStructured && button.text == L"Save" &&
                  button.normalized == L"save" && button.bounds == buttonRect &&
                  button.regions == std::vector<Box>{buttonRect},
                  "button occurrence is merged once with provider spelling and geometry");
            check(button.locators.size() == 2 && button.locators[0].index() == 1 &&
                  button.locators[1].index() == 2 &&
                  controlLocator(button) && controlLocator(button)->provider == 1 &&
                  controlLocator(button)->element == 100 &&
                  controlLocator(button)->revision == 3 &&
                  visualLocator(button) && visualLocator(button)->segment == 1 &&
                  visualLocator(button)->anchor == 2 && visualLocator(button)->x == 60 &&
                  visualLocator(button)->y == 26 && visualLocator(button)->width == 52 &&
                  visualLocator(button)->height == 20,
                  "button occurrence carries both provider and visual locators");
            check(button.hit && button.hit->block == 10 && button.hit->revision == 3 &&
                  button.hit->begin == 0 && button.hit->end == 4,
                  "merged occurrence retains the structured document hit");

            const auto& image = merged[1];
            check(image.fromVisual && !image.fromStructured && image.text == L"Save" &&
                  image.normalized == L"save" && image.bounds == imageOcr &&
                  image.regions == std::vector<Box>{imageOcr} &&
                  image.locators.size() == 1 && visualLocator(image) &&
                  visualLocator(image)->x == 110 && visualLocator(image)->y == 98 &&
                  visualLocator(image)->width == 44 && visualLocator(image)->height == 18,
                  "image Save remains an OCR-only occurrence inside the parent rectangle");
            check(inside(merged[1].bounds, parentRect) && !image.fromStructured,
                  "OCR text inside the large parent rectangle is retained, not swallowed");

            const auto& paragraph = merged[2];
            check(paragraph.fromVisual && !paragraph.fromStructured &&
                  paragraph.text == L"Save" && paragraph.normalized == L"save" &&
                  paragraph.bounds == paragraphOcr &&
                  paragraph.locators.size() == 1 && visualLocator(paragraph) &&
                  visualLocator(paragraph)->x == 86 && visualLocator(paragraph)->y == 170,
                  "paragraph Save stays its own OCR occurrence inside the parent rectangle");
            check(inside(paragraph.bounds, parentRect),
                  "paragraph OCR inside the large parent rectangle is retained");
        }

        // --- a large parent label with no contained duplicate still resolves by line/neighbors ---
        {
            const VisualSource visualWithImageWord{7, 1, 2, {
                {L"SAVE", buttonOcr, 0},
                {L"Save", imageOcr, 1},
                {L"Diagram", {160, 98, 60, 18}, 1},
                {L"Click", {40, 170, 38, 18}, 2},
                {L"Save", paragraphOcr, 2},
                {L"to", {132, 170, 18, 18}, 2},
                {L"apply", {158, 170, 38, 18}, 2},
            }};
            const auto merged = mergeOccurrences(L"save", {visualWithImageWord}, {parentStructured});
            check(merged.size() == 3, "large parent label pairs with one child and keeps the other two");
            int structuredCount = 0;
            const Occurrence* paired = nullptr;
            const Occurrence* image = nullptr;
            const Occurrence* paragraph = nullptr;
            for (const auto& occurrence : merged) {
                if (occurrence.fromStructured) { ++structuredCount; paired = &occurrence; }
                else if (visualLocator(occurrence) &&
                         visualLocator(occurrence)->y == imageOcr.y) image = &occurrence;
                else if (visualLocator(occurrence) &&
                         visualLocator(occurrence)->y == paragraphOcr.y) paragraph = &occurrence;
            }
            check(structuredCount == 1 && paired && paired->fromVisual &&
                  paired->text == L"Save" && paired->hit && paired->hit->block == 11 &&
                  controlLocator(*paired) && controlLocator(*paired)->element == 1 &&
                  visualLocator(*paired) && visualLocator(*paired)->x == buttonOcr.x &&
                  visualLocator(*paired)->y == buttonOcr.y,
                  "parent label merges with the matching button using line and neighbor evidence");
            check(image && !image->fromStructured && image->bounds == imageOcr &&
                  paragraph && !paragraph->fromStructured && paragraph->bounds == paragraphOcr &&
                  inside(image->bounds, parentRect) && inside(paragraph->bounds, parentRect),
                  "OCR occurrences inside the large parent rectangle remain after matching");
        }

        // --- identical text at two distinct rows stays distinct and matches the right row ---
        {
            const VisualSource rows{9, 4, 5, {
                {L"Save", {20, 20, 44, 18}, 0},
                {L"Save", {20, 120, 44, 18}, 1},
            }};
            const Block row0 = makeBlock(20, 9, 2, L"Save", {ControlRef{1, 200, 2}});
            const Block row1 = makeBlock(21, 9, 2, L"Save", {ControlRef{1, 201, 2}});
            const DocumentIndex rowsDocument({row0, row1});
            const auto rowHits = rowsDocument.find(L"Save");
            const Box row0Rect{10, 14, 64, 30};
            const Box row1Rect{10, 114, 64, 30};
            const auto merged = mergeOccurrences(L"Save", {rows}, {
                structuredOccurrence(row0, rowHits[0], {row0Rect}),
                structuredOccurrence(row1, rowHits[1], {row1Rect}),
            });
            check(merged.size() == 2 && merged[0].bounds == row0Rect &&
                  merged[1].bounds == row1Rect,
                  "two identical Save labels at distinct rows remain two occurrences");
            check(merged[0].fromVisual && merged[0].fromStructured &&
                  merged[1].fromVisual && merged[1].fromStructured &&
                  controlLocator(merged[0]) && controlLocator(merged[0])->element == 200 &&
                  controlLocator(merged[1]) && controlLocator(merged[1])->element == 201 &&
                  visualLocator(merged[0]) && visualLocator(merged[0])->y == 20 &&
                  visualLocator(merged[1]) && visualLocator(merged[1])->y == 120,
                  "each identical row merges with its own control locator and visual box");
        }

        // --- no structured data: OCR results are unchanged ---
        {
            const SearchIndex index(visual.words);
            const auto expected = index.find(L"save");
            const auto merged = mergeOccurrences(L"save", {visual}, {});
            check(expected.size() == 3 && merged.size() == expected.size(),
                  "without structured data the OCR occurrence count is unchanged");
            bool same = true;
            const std::vector<std::wstring> expectedSpelling{L"SAVE", L"Save", L"Save"};
            for (std::size_t i = 0; i < merged.size() && same; ++i) {
                const auto& occurrence = merged[i];
                same = occurrence.fromVisual && !occurrence.fromStructured &&
                       occurrence.normalized == L"save" &&
                       occurrence.text == expectedSpelling[i] &&
                       occurrence.bounds == expected[i].bounds &&
                       occurrence.regions == expected[i].regions &&
                       occurrence.locators.size() == 1 &&
                       visualLocatorCount(occurrence) == 1 &&
                       visualLocator(occurrence) &&
                       visualLocator(occurrence)->x == std::llround(expected[i].bounds.x) &&
                       visualLocator(occurrence)->y == std::llround(expected[i].bounds.y) &&
                       visualLocator(occurrence)->width == std::llround(expected[i].bounds.width) &&
                       visualLocator(occurrence)->height == std::llround(expected[i].bounds.height);
            }
            check(same, "OCR spelling, geometry and order match SearchIndex anywhere without structured data");
        }

        // --- unmatched structured occurrences remain, and unrelated queries produce nothing ---
        {
            const auto onlyStructured = mergeOccurrences(L"Save", {}, {buttonStructured});
            check(onlyStructured.size() == 1 && onlyStructured[0].fromStructured &&
                  !onlyStructured[0].fromVisual && onlyStructured[0].text == L"Save" &&
                  onlyStructured[0].normalized == L"save" &&
                  onlyStructured[0].bounds == buttonRect &&
                  onlyStructured[0].locators.size() == 1 &&
                  controlLocator(onlyStructured[0]) &&
                  controlLocator(onlyStructured[0])->element == 100 &&
                  onlyStructured[0].hit && onlyStructured[0].hit->block == 10,
                  "unmatched structured occurrence remains on its own");
            check(mergeOccurrences(L" \t ", {visual}, {buttonStructured}).empty() &&
                  mergeOccurrences(L"cancel", {visual}, {buttonStructured}).empty(),
                  "empty or unrelated query yields no occurrences");
        }

        std::cout << "All merge tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
