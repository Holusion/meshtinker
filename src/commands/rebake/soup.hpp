#pragma once

#include "meshtinker/common/diagnostics.hpp"
#include "meshtinker/common/large_array.hpp"
#include "meshtinker/common/workspace.hpp"
#include "meshtinker/gltf/document.hpp"
#include "meshtinker/gltf/primitive_data.hpp"
#include "meshtinker/gltf/transform.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace meshtinker::rebake {

// One triangle primitive as a node (or instance) places it.
struct Placement {
    // Among Soup::primitives.
    std::size_t primitive = 0;
    gltf::Matrix matrix = gltf::identity;
    // A mirroring transform: the triangles' winding is reversed in the soup.
    bool mirrored = false;
    std::uint32_t first_vertex = 0;
    std::uint64_t first_corner = 0;
};

// A model's triangles in world space, every placement of every primitive
// concatenated: positions and indices into them.
struct Soup {
    struct Primitive {
        std::size_t mesh = 0;
        std::size_t index = 0;
        gltf::TriangleData data;
    };
    std::deque<Primitive> primitives;
    std::vector<Placement> placements;
    common::LargeArray<float> positions;
    common::LargeArray<std::uint32_t> indices;
    std::size_t vertexCount() const { return positions.size() / 3; }
    // The placement that soup vertex `vertex` belongs to.
    std::size_t placementOf(std::uint32_t vertex) const;
    // The longest side of the bounding box.
    double extent() const;
};

// Reads the triangle primitives of `document` and places them in world
// space. Skinned and morphed primitives have no single surface: they are left
// out, counted with `left_out_code`. With `first_placement_only`, a primitive
// drawn several times is placed once, as its first node draws it, with a
// warning (`rebake-instances-share-uvs`): the low-poly model's placements
// would share one set of new UVs.
Soup readSoup(gltf::Document& document, common::Workspace& workspace, common::Diagnostics& diagnostics,
              const std::string& left_out_code, bool first_placement_only);

} // namespace meshtinker::rebake
