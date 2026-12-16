#include "bvh.hpp"

#include "parallel.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace meshtinker::rebake {

namespace {

// Cluster sizes for ray tracing, as meshoptimizer's demo uses them.
constexpr std::size_t max_vertices = 64;
constexpr std::size_t min_triangles = 16;
constexpr std::size_t max_triangles = 64;
constexpr float fill_weight = 0.5F;

// Chunks are runs of cells in Morton order, in a grid of 2^grid_bits cells
// along the soup's longest side, so that each holds neighbouring triangles.
constexpr std::uint32_t grid_bits = 7;
constexpr std::uint32_t grid_cells = 1U << grid_bits;

// Each of a cell coordinate's grid_bits bits at every third bit, for Morton
// codes.
std::array<std::uint32_t, grid_cells> mortonSpread() {
    std::array<std::uint32_t, grid_cells> spread{};
    for (std::uint32_t x = 0; x < grid_cells; ++x) {
        for (std::uint32_t b = 0; b < grid_bits; ++b) {
            spread[x] |= ((x >> b) & 1U) << (3 * b);
        }
    }
    return spread;
}

Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 add(const Vec3& a, const Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 scale(const Vec3& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

Vec3 vertexAt(const Soup& soup, std::uint32_t v) {
    const float* p = &soup.positions[3 * std::size_t{v}];
    return {p[0], p[1], p[2]};
}

// The slab test: the part of [0, length] where the ray is inside the box.
bool slab(const Vec3& origin, const Vec3& inverse, float length, const Vec3& low, const Vec3& high, float& near,
          float& far) {
    near = 0;
    far = length;
    for (std::size_t k = 0; k < 3; ++k) {
        float a = (low[k] - origin[k]) * inverse[k];
        float b = (high[k] - origin[k]) * inverse[k];
        if (a > b) {
            std::swap(a, b);
        }
        // NaN (0 × inf, on a box face) keeps the bound.
        near = a > near ? a : near;
        far = b < far ? b : far;
        if (near > far) {
            return false;
        }
    }
    return true;
}

float boxDistance2(const Vec3& p, const Vec3& low, const Vec3& high) {
    float d2 = 0;
    for (std::size_t k = 0; k < 3; ++k) {
        const float d = std::max({low[k] - p[k], 0.0F, p[k] - high[k]});
        d2 += d * d;
    }
    return d2;
}

// The point of triangle abc nearest p, as barycentric weights of b and c
// (Ericson, Real-Time Collision Detection, 5.1.5).
std::pair<float, float> closestOnTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 ab = sub(b, a);
    const Vec3 ac = sub(c, a);
    const Vec3 ap = sub(p, a);
    const float d1 = dot(ab, ap);
    const float d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) {
        return {0, 0};
    }
    const Vec3 bp = sub(p, b);
    const float d3 = dot(ab, bp);
    const float d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) {
        return {1, 0};
    }
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        return {d1 / (d1 - d3), 0};
    }
    const Vec3 cp = sub(p, c);
    const float d5 = dot(ab, cp);
    const float d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) {
        return {0, 1};
    }
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        return {0, d2 / (d2 - d6)};
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {1 - w, w};
    }
    const float denominator = 1 / (va + vb + vc);
    return {vb * denominator, vc * denominator};
}

} // namespace

Bvh::Bvh(const Soup& soup, common::Workspace& workspace, std::size_t chunk_triangles) : soup_(soup) {
    const std::size_t index_count = soup.indices.size();
    if (index_count == 0) {
        return;
    }
    const std::size_t triangle_count = index_count / 3;
    // Chunks of the soup's triangles, by their first triangle in
    // `chunk_indices`, and the end.
    std::vector<std::size_t> chunk_starts{0};
    const std::uint32_t* chunk_indices = soup.indices.data();
    common::LargeArray<std::uint32_t> sorted;
    if (triangle_count > chunk_triangles) {
        Vec3 low{1e30F, 1e30F, 1e30F};
        Vec3 high{-1e30F, -1e30F, -1e30F};
        for (std::size_t i = 0; i + 2 < soup.positions.size(); i += 3) {
            for (std::size_t k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], soup.positions[i + k]);
                high[k] = std::max(high[k], soup.positions[i + k]);
            }
        }
        const float side = std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]});
        // Thirds of the centroid's offset from `low`, in cells.
        const float scale = side > 0 ? static_cast<float>(grid_cells) / (3 * side) : 0;
        const std::array<std::uint32_t, grid_cells> spread = mortonSpread();
        const auto cellOf = [&](std::size_t t) {
            std::uint32_t code = 0;
            for (std::size_t k = 0; k < 3; ++k) {
                float sum = -3 * low[k];
                for (std::size_t c = 0; c < 3; ++c) {
                    sum += soup.positions[3 * static_cast<std::size_t>(soup.indices[3 * t + c]) + k];
                }
                const float cell = std::clamp(sum * scale, 0.0F, static_cast<float>(grid_cells - 1));
                code |= spread[static_cast<std::size_t>(cell)] << k;
            }
            return code;
        };
        // A counting sort of the triangles by cell, cut into runs of at least
        // chunk_triangles (the last one excepted).
        std::vector<std::uint64_t> starts(std::size_t{1} << (3 * grid_bits), 0);
        for (std::size_t t = 0; t < triangle_count; ++t) {
            ++starts[cellOf(t)];
        }
        std::uint64_t total = 0;
        std::uint64_t run = 0;
        for (std::uint64_t& start : starts) {
            const std::uint64_t count = start;
            start = total;
            total += count;
            run += count;
            if (run >= chunk_triangles && total < triangle_count) {
                chunk_starts.push_back(static_cast<std::size_t>(total));
                run = 0;
            }
        }
        sorted = common::LargeArray<std::uint32_t>(workspace, index_count);
        for (std::size_t t = 0; t < triangle_count; ++t) {
            const auto to = static_cast<std::size_t>(starts[cellOf(t)]++);
            for (std::size_t c = 0; c < 3; ++c) {
                sorted[3 * to + c] = soup.indices[3 * t + c];
            }
        }
        chunk_indices = sorted.data();
    }
    chunk_starts.push_back(triangle_count);

    // Each chunk's clusters, in its own range of the output arrays: a
    // chunk's clusters hold at most as many vertices and triangle corners as
    // the chunk has corners.
    const std::size_t chunks = chunk_starts.size() - 1;
    std::vector<std::size_t> meshlet_starts(chunks + 1, 0);
    for (std::size_t c = 0; c < chunks; ++c) {
        meshlet_starts[c + 1] =
            meshlet_starts[c] + meshopt_buildMeshletsBound(3 * (chunk_starts[c + 1] - chunk_starts[c]), max_vertices,
                                                           min_triangles);
    }
    common::LargeArray<meshopt_Meshlet> meshlets(workspace, meshlet_starts[chunks]);
    cluster_vertices_ = common::LargeArray<std::uint32_t>(workspace, index_count);
    cluster_triangles_ = common::LargeArray<std::uint8_t>(workspace, index_count);
    std::vector<std::size_t> made(chunks, 0);
    parallelEach(chunks, [&](std::size_t c) {
        const std::size_t first = 3 * chunk_starts[c];
        made[c] = meshopt_buildMeshletsSpatial(
            meshlets.data() + meshlet_starts[c], cluster_vertices_.data() + first, cluster_triangles_.data() + first,
            chunk_indices + first, 3 * chunk_starts[c + 1] - first, soup.positions.data(), soup.vertexCount(),
            3 * sizeof(float), max_vertices, min_triangles, max_triangles, fill_weight);
    });
    sorted = common::LargeArray<std::uint32_t>();
    for (const std::size_t count : made) {
        cluster_count_ += count;
    }
    clusters_ = common::LargeArray<Cluster>(workspace, cluster_count_);
    std::size_t next_cluster = 0;
    for (std::size_t c = 0; c < chunks; ++c) {
        // Offsets fit: soup.indices has fewer than 2^32 corners (readSoup).
        const auto first = static_cast<std::uint32_t>(3 * chunk_starts[c]);
        for (std::size_t m = meshlet_starts[c]; m < meshlet_starts[c] + made[c]; ++m) {
            clusters_[next_cluster++] = {first + meshlets[m].vertex_offset, first + meshlets[m].triangle_offset,
                                    meshlets[m].triangle_count};
        }
    }
    meshlets = common::LargeArray<meshopt_Meshlet>();
    // Each cluster's box and centre.
    common::LargeArray<Node> boxes(workspace, cluster_count_);
    for (std::size_t c = 0; c < cluster_count_; ++c) {
        Node& box = boxes[c];
        box.low = {1e30F, 1e30F, 1e30F};
        box.high = {-1e30F, -1e30F, -1e30F};
        const Cluster& cluster = clusters_[c];
        for (std::uint32_t t = 0; t < cluster.triangle_count; ++t) {
            for (const std::uint32_t v : corners(cluster, t)) {
                const Vec3 p = vertexAt(soup, v);
                for (std::size_t k = 0; k < 3; ++k) {
                    box.low[k] = std::min(box.low[k], p[k]);
                    box.high[k] = std::max(box.high[k], p[k]);
                }
            }
        }
    }
    order_ = common::LargeArray<std::uint32_t>(workspace, cluster_count_);
    for (std::size_t c = 0; c < cluster_count_; ++c) {
        order_[c] = static_cast<std::uint32_t>(c);
    }
    // Top down, halving each range at the median of the centres along its
    // longest axis, down to leaves of at most two clusters.
    nodes_ = common::LargeArray<Node>(workspace, 2 * cluster_count_);
    struct Task {
        std::uint32_t node;
        std::uint32_t first;
        std::uint32_t count;
    };
    std::vector<Task> tasks{{0, 0, static_cast<std::uint32_t>(cluster_count_)}};
    node_count_ = 1;
    while (!tasks.empty()) {
        const Task task = tasks.back();
        tasks.pop_back();
        Node& node = nodes_[task.node];
        node.low = {1e30F, 1e30F, 1e30F};
        node.high = {-1e30F, -1e30F, -1e30F};
        Vec3 centre_low{1e30F, 1e30F, 1e30F};
        Vec3 centre_high{-1e30F, -1e30F, -1e30F};
        for (std::uint32_t i = task.first; i < task.first + task.count; ++i) {
            const Node& box = boxes[order_[i]];
            for (std::size_t k = 0; k < 3; ++k) {
                node.low[k] = std::min(node.low[k], box.low[k]);
                node.high[k] = std::max(node.high[k], box.high[k]);
                const float centre = 0.5F * (box.low[k] + box.high[k]);
                centre_low[k] = std::min(centre_low[k], centre);
                centre_high[k] = std::max(centre_high[k], centre);
            }
        }
        if (task.count <= 2) {
            node.first = task.first;
            node.count = task.count;
            continue;
        }
        std::size_t axis = 0;
        for (std::size_t k = 1; k < 3; ++k) {
            if (centre_high[k] - centre_low[k] > centre_high[axis] - centre_low[axis]) {
                axis = k;
            }
        }
        const std::uint32_t half = task.count / 2;
        std::nth_element(order_.begin() + task.first, order_.begin() + task.first + half,
                         order_.begin() + task.first + task.count, [&](std::uint32_t a, std::uint32_t b) {
                             return boxes[a].low[axis] + boxes[a].high[axis] < boxes[b].low[axis] + boxes[b].high[axis];
                         });
        const auto left = static_cast<std::uint32_t>(node_count_);
        node_count_ += 2;
        node.first = left;
        node.count = 0;
        tasks.push_back({left, task.first, half});
        tasks.push_back({left + 1, task.first + half, task.count - half});
    }
}

std::array<std::uint32_t, 3> Bvh::corners(const Cluster& cluster, std::uint32_t triangle) const {
    const std::uint8_t* local = &cluster_triangles_[cluster.triangle_offset + 3 * std::size_t{triangle}];
    const std::uint32_t* vertices = &cluster_vertices_[cluster.vertex_offset];
    return {vertices[local[0]], vertices[local[1]], vertices[local[2]]};
}

bool Bvh::ray(const Vec3& origin, const Vec3& direction, float length, float target, const Vec3& facing,
              SurfacePoint& found) const {
    if (node_count_ == 0) {
        return false;
    }
    const Vec3 inverse{1 / direction[0], 1 / direction[1], 1 / direction[2]};
    float best = 1e30F;
    bool any = false;
    std::uint32_t stack[64];
    std::size_t top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = nodes_[stack[--top]];
        float near = 0;
        float far = 0;
        if (!slab(origin, inverse, length, node.low, node.high, near, far)) {
            continue;
        }
        // The nearest the node can come to the target distance.
        const float gap = target < near ? near - target : (target > far ? target - far : 0);
        if (gap >= best) {
            continue;
        }
        if (node.count == 0) {
            stack[top++] = node.first;
            stack[top++] = node.first + 1;
            continue;
        }
        for (std::uint32_t i = node.first; i < node.first + node.count; ++i) {
            const Cluster& cluster = clusters_[order_[i]];
            for (std::uint32_t t = 0; t < cluster.triangle_count; ++t) {
                const std::array<std::uint32_t, 3> v = corners(cluster, t);
                const Vec3 a = vertexAt(soup_, v[0]);
                const Vec3 e1 = sub(vertexAt(soup_, v[1]), a);
                const Vec3 e2 = sub(vertexAt(soup_, v[2]), a);
                if (dot(cross(e1, e2), facing) <= 0) {
                    continue;
                }
                // Möller and Trumbore, both sides.
                const Vec3 p = cross(direction, e2);
                const float determinant = dot(e1, p);
                if (determinant == 0) {
                    continue;
                }
                const float inverse_determinant = 1 / determinant;
                const Vec3 s = sub(origin, a);
                const float u = dot(s, p) * inverse_determinant;
                if (u < 0 || u > 1) {
                    continue;
                }
                const Vec3 q = cross(s, e1);
                const float w = dot(direction, q) * inverse_determinant;
                if (w < 0 || u + w > 1) {
                    continue;
                }
                const float distance = dot(e2, q) * inverse_determinant;
                if (distance < 0 || distance > length || std::abs(distance - target) >= best) {
                    continue;
                }
                best = std::abs(distance - target);
                found = {v, u, w, distance};
                any = true;
            }
        }
    }
    return any;
}

bool Bvh::closest(const Vec3& point, float reach, const Vec3& facing, SurfacePoint& found) const {
    if (node_count_ == 0) {
        return false;
    }
    const bool any_facing = facing[0] == 0 && facing[1] == 0 && facing[2] == 0;
    float best2 = reach * reach;
    bool any = false;
    std::uint32_t stack[64];
    std::size_t top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& node = nodes_[stack[--top]];
        if (boxDistance2(point, node.low, node.high) > best2) {
            continue;
        }
        if (node.count == 0) {
            // The nearer child last, so that it is searched first.
            const Node& left = nodes_[node.first];
            const Node& right = nodes_[node.first + 1];
            const bool left_first =
                boxDistance2(point, left.low, left.high) <= boxDistance2(point, right.low, right.high);
            stack[top++] = left_first ? node.first + 1 : node.first;
            stack[top++] = left_first ? node.first : node.first + 1;
            continue;
        }
        for (std::uint32_t i = node.first; i < node.first + node.count; ++i) {
            const Cluster& cluster = clusters_[order_[i]];
            for (std::uint32_t t = 0; t < cluster.triangle_count; ++t) {
                const std::array<std::uint32_t, 3> v = corners(cluster, t);
                const Vec3 a = vertexAt(soup_, v[0]);
                const Vec3 b = vertexAt(soup_, v[1]);
                const Vec3 c = vertexAt(soup_, v[2]);
                if (!any_facing && dot(cross(sub(b, a), sub(c, a)), facing) <= 0) {
                    continue;
                }
                const auto [u, w] = closestOnTriangle(point, a, b, c);
                const Vec3 on = add(a, add(scale(sub(b, a), u), scale(sub(c, a), w)));
                const Vec3 d = sub(on, point);
                const float d2 = dot(d, d);
                if (d2 < best2 || (!any && d2 <= best2)) {
                    best2 = d2;
                    found = {v, u, w, std::sqrt(d2)};
                    any = true;
                }
            }
        }
    }
    return any;
}

} // namespace meshtinker::rebake
