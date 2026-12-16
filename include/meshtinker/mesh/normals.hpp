#pragma once

#include "meshtinker/common/large_array.hpp"
#include "meshtinker/common/workspace.hpp"

#include <cstddef>
#include <cstdint>

namespace meshtinker::mesh {

// One smooth normal per vertex, without creases: around each position, the
// sum of the unit normals of the triangles that use it, each weighted by its
// corner's angle (as Blender's smooth normals are, and as `normals` weighs
// them), normalized. Vertices are grouped by position, compared bit for bit,
// so that vertices duplicated at UV seams get the same normal. A position
// whose triangles all have zero area, or that no triangle uses, gets +Y, the
// glTF up axis. `positions` holds 3 floats per vertex; the result does too.
common::LargeArray<float> smoothNormals(const float* positions, std::size_t vertex_count, const std::uint32_t* indices,
                                        std::size_t index_count, common::Workspace& workspace);

} // namespace meshtinker::mesh
