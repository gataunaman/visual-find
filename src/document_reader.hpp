#pragma once
#include "document.hpp"

namespace vf {

// A provider that can list its searchable blocks and reveal one hit inside a live target. The
// implementation owns its provider handles; the model only exchanges IDs and normalized spans.
struct RevealResult {
    bool confirmed{};
    std::vector<Box> regions;
    std::wstring error;
};

class DocumentProvider {
public:
    virtual ~DocumentProvider() = default;
    virtual std::vector<Block> read() = 0;
    virtual RevealResult reveal(const Hit& hit) = 0;
};

}  // namespace vf
