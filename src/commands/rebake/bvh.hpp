#pragma once

#include "soup.hpp"

#include "meshtinker/common/large_array.hpp"
#include "meshtinker/common/workspace.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace meshtinker::rebake {

using Vec3 = std::array<float, 3>;

// A point on a source triangle: its corners as soup vertices, and the
// barycentric weights of the second and third.
struct SurfacePoint {
    std::array<std::uint32_t, 3> vertices{};
    float u = 0;
    float v = 0;
    // The distance from the query: along the ray from its origin, or to the
    // point.
    float distance = 0;
};

// A bounding volume hierarchy over clusters of a soup's triangles
// (meshopt_buildMeshletsSpatial, clusters made for ray tracing), in working
// arrays (docs/rebake.md#2-rays-from-the-low-poly-surface-to-the-source).
// Queries are const, for any number of threads.
class Bvh {
public:
    // meshopt_buildMeshletsSpatial runs on one thread: clusters are made in
    // chunks of at least `chunk_triangles` neighbouring triangles, by Morton
    // order, on as many threads as there are chunks. The chunks depend on the
    // soup alone, so that the clusters are the same on any machine.
    static constexpr std::size_t default_chunk_triangles = std::size_t{1} << 18;
    Bvh(const Soup& soup, common::Workspace& workspace, std::size_t chunk_triangles = default_chunk_triangles);

    // Along the segment from `origin` in direction `direction` (unit length)
    // up to `length`, the crossing nearest to `target` (a distance along it),
    // among triangles that face the way `facing` does (their normal · facing
    // > 0). False if none.
    bool ray(const Vec3& origin, const Vec3& direction, float length, float target, const Vec3& facing,
             SurfacePoint& found) const;

    // The nearest point within `reach` of `point` on a triangle that faces
    // the way `facing` does, or on any triangle if `facing` is zero. False if
    // none.
    bool closest(const Vec3& point, float reach, const Vec3& facing, SurfacePoint& found) const;

    std::size_t clusters() const { return cluster_count_; }

private:
    struct Node {
        Vec3 low;
        Vec3 high;
        // A leaf's first cluster in order_, or an inner node's first child
        // (the second follows it).
        std::uint32_t first = 0;
        // Clusters in a leaf, 0 for an inner node.
        std::uint32_t count = 0;
    };
    struct Cluster {
        std::uint32_t vertex_offset = 0;
        std::uint32_t triangle_offset = 0;
        std::uint32_t triangle_count = 0;
    };

    std::array<std::uint32_t, 3> corners(const Cluster& cluster, std::uint32_t triangle) const;

    const Soup& soup_;
    std::size_t cluster_count_ = 0;
    common::LargeArray<Cluster> clusters_;
    common::LargeArray<std::uint32_t> cluster_vertices_;
    common::LargeArray<std::uint8_t> cluster_triangles_;
    common::LargeArray<std::uint32_t> order_;
    common::LargeArray<Node> nodes_;
    std::size_t node_count_ = 0;
};

} // namespace meshtinker::rebake
