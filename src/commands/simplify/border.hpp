#pragma once

#include "meshtinker/common/large_array.hpp"
#include "meshtinker/common/workspace.hpp"

#include <cstddef>
#include <cstdint>

namespace meshtinker::simplify {

// The vertices on open borders: ends of edges that only one triangle of
// `indices` uses, edges compared by their vertex indices. 1 for a border
// vertex.
common::LargeArray<std::uint8_t> borderVertices(const std::uint32_t* indices, std::size_t index_count,
                                                std::size_t vertex_count, common::Workspace& workspace);

struct BorderDistance {
    // Open-border vertices of the input.
    std::uint64_t vertices = 0;
    // Their distances to the nearest open-border edge of the output, in the
    // positions' units.
    double max = 0;
    double p99 = 0;
};

// How far the open borders of `before` moved in `after`: the distance from
// each open-border vertex of `before` to the nearest open-border edge of
// `after`. Both index the same `positions` (3 floats per vertex). With no
// border in `after`, the distances stay 0 and only `vertices` is counted.
BorderDistance borderDistance(const float* positions, std::size_t vertex_count, const std::uint32_t* before,
                              std::size_t before_count, const std::uint32_t* after, std::size_t after_count,
                              common::Workspace& workspace);

} // namespace meshtinker::simplify
