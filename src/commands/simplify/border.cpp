#include "border.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <utility>
#include <vector>

namespace meshtinker::simplify {

namespace {

using Point = std::array<double, 3>;

Point at(const float* positions, std::uint32_t v) {
    const float* p = positions + 3 * std::size_t{v};
    return {p[0], p[1], p[2]};
}

// Distance from p to segment ab.
double segmentDistance(const Point& p, const Point& a, const Point& b) {
    const Point ab{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const Point ap{p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const double length2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    double t = length2 > 0 ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / length2 : 0;
    t = std::clamp(t, 0.0, 1.0);
    const Point d{ap[0] - t * ab[0], ap[1] - t * ab[1], ap[2] - t * ab[2]};
    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

// Edges of `indices` that one triangle only uses, as (low, high) vertex pairs.
std::vector<std::pair<std::uint32_t, std::uint32_t>> openEdges(const std::uint32_t* indices, std::size_t index_count,
                                                               common::Workspace& workspace) {
    common::LargeArray<std::uint64_t> edges(workspace, index_count);
    for (std::size_t t = 0; t + 2 < index_count; t += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t a = indices[t + k];
            const std::uint32_t b = indices[t + (k + 1) % 3];
            edges[t + k] = (std::uint64_t{std::min(a, b)} << 32U) | std::max(a, b);
        }
    }
    std::sort(edges.begin(), edges.end());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> open;
    for (std::size_t i = 0; i < edges.size();) {
        std::size_t j = i + 1;
        while (j < edges.size() && edges[j] == edges[i]) {
            ++j;
        }
        if (j - i == 1) {
            open.emplace_back(static_cast<std::uint32_t>(edges[i] >> 32U),
                              static_cast<std::uint32_t>(edges[i] & 0xFFFFFFFFU));
        }
        i = j;
    }
    return open;
}

std::uint32_t find(common::LargeArray<std::uint32_t>& parent, std::uint32_t v) {
    while (parent[v] != v) {
        parent[v] = parent[parent[v]];
        v = parent[v];
    }
    return v;
}

} // namespace

common::LargeArray<std::uint8_t> borderVertices(const std::uint32_t* indices, std::size_t index_count,
                                                std::size_t vertex_count, common::Workspace& workspace) {
    common::LargeArray<std::uint8_t> border(workspace, vertex_count);
    std::fill(border.begin(), border.end(), std::uint8_t{0});
    for (const auto& [a, b] : openEdges(indices, index_count, workspace)) {
        border[a] = 1;
        border[b] = 1;
    }
    return border;
}

BorderDistance borderDistance(const float* positions, std::size_t vertex_count, const std::uint32_t* before,
                              std::size_t before_count, const std::uint32_t* after, std::size_t after_count,
                              common::Workspace& workspace) {
    BorderDistance result;
    const common::LargeArray<std::uint8_t> border = borderVertices(before, before_count, vertex_count, workspace);
    // Parts the output removed whole, such as floating noise smaller than the
    // error, have no border left to measure against: their vertices don't
    // count. A part is kept if any of its vertices is still drawn.
    common::LargeArray<std::uint32_t> parent(workspace, vertex_count);
    for (std::size_t v = 0; v < vertex_count; ++v) {
        parent[v] = static_cast<std::uint32_t>(v);
    }
    for (std::size_t t = 0; t + 2 < before_count; t += 3) {
        const std::uint32_t a = find(parent, before[t]);
        for (std::size_t k = 1; k < 3; ++k) {
            const std::uint32_t b = find(parent, before[t + k]);
            if (a != b) {
                parent[b] = a;
            }
        }
    }
    common::LargeArray<std::uint8_t> kept(workspace, vertex_count);
    std::fill(kept.begin(), kept.end(), std::uint8_t{0});
    for (std::size_t i = 0; i < after_count; ++i) {
        kept[find(parent, after[i])] = 1;
    }
    std::vector<std::uint32_t> vertices;
    for (std::size_t v = 0; v < vertex_count; ++v) {
        if (border[v] != 0 && kept[find(parent, static_cast<std::uint32_t>(v))] != 0) {
            vertices.push_back(static_cast<std::uint32_t>(v));
        }
    }
    result.vertices = vertices.size();
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> edges = openEdges(after, after_count, workspace);
    if (vertices.empty() || edges.empty()) {
        return result;
    }
    // A uniform grid over the output's border edges, with cells of their
    // mean length: each edge is listed in every cell its bounding box covers.
    Point low{1e300, 1e300, 1e300};
    Point high{-1e300, -1e300, -1e300};
    double total = 0;
    for (const auto& [a, b] : edges) {
        const Point pa = at(positions, a);
        const Point pb = at(positions, b);
        for (std::size_t k = 0; k < 3; ++k) {
            low[k] = std::min({low[k], pa[k], pb[k]});
            high[k] = std::max({high[k], pa[k], pb[k]});
        }
        total += segmentDistance(pa, pb, pb) + segmentDistance(pb, pa, pa);
    }
    const double span = std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]});
    // At most 2^20 cells a side, and never 0.
    const double cell = std::max({total / (2.0 * static_cast<double>(edges.size())), span / 1048576.0, 1e-30});
    using Cell = std::array<std::int64_t, 3>;
    const auto cellOf = [&](const Point& p) {
        return Cell{static_cast<std::int64_t>(std::floor((p[0] - low[0]) / cell)),
                    static_cast<std::int64_t>(std::floor((p[1] - low[1]) / cell)),
                    static_cast<std::int64_t>(std::floor((p[2] - low[2]) / cell))};
    };
    const auto keyOf = [](const Cell& c) {
        return (static_cast<std::uint64_t>(c[0] & 0x1FFFFF) << 42U) |
               (static_cast<std::uint64_t>(c[1] & 0x1FFFFF) << 21U) | static_cast<std::uint64_t>(c[2] & 0x1FFFFF);
    };
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
    for (std::size_t e = 0; e < edges.size(); ++e) {
        const Cell from = cellOf(at(positions, edges[e].first));
        const Cell to = cellOf(at(positions, edges[e].second));
        for (std::int64_t x = std::min(from[0], to[0]); x <= std::max(from[0], to[0]); ++x) {
            for (std::int64_t y = std::min(from[1], to[1]); y <= std::max(from[1], to[1]); ++y) {
                for (std::int64_t z = std::min(from[2], to[2]); z <= std::max(from[2], to[2]); ++z) {
                    grid[keyOf({x, y, z})].push_back(static_cast<std::uint32_t>(e));
                }
            }
        }
    }
    const Cell last = cellOf(high);
    const std::int64_t reach = std::max({last[0], last[1], last[2]}) + 1;
    if (vertices.empty()) {
        return result;
    }
    std::vector<double> distances;
    distances.reserve(vertices.size());
    for (const std::uint32_t v : vertices) {
        const Point p = at(positions, v);
        const Cell c = cellOf(p);
        double best = 1e300;
        // Shells of cells around p's, outwards: an edge outside the cube of
        // radius r is at least r cells away. Past a few shells, every edge is
        // measured instead.
        constexpr std::int64_t shells = 8;
        std::int64_t r = 0;
        for (; r <= shells && r <= reach + std::max({std::abs(c[0]), std::abs(c[1]), std::abs(c[2])}); ++r) {
            if (best <= static_cast<double>(r) * cell) {
                break;
            }
            for (std::int64_t x = std::max<std::int64_t>(0, c[0] - r); x <= std::min(last[0], c[0] + r); ++x) {
                for (std::int64_t y = std::max<std::int64_t>(0, c[1] - r); y <= std::min(last[1], c[1] + r); ++y) {
                    for (std::int64_t z = std::max<std::int64_t>(0, c[2] - r); z <= std::min(last[2], c[2] + r);
                         ++z) {
                        if (std::max({std::abs(x - c[0]), std::abs(y - c[1]), std::abs(z - c[2])}) != r) {
                            continue;
                        }
                        const auto found = grid.find(keyOf({x, y, z}));
                        if (found == grid.end()) {
                            continue;
                        }
                        for (const std::uint32_t e : found->second) {
                            best = std::min(best, segmentDistance(p, at(positions, edges[e].first),
                                                                  at(positions, edges[e].second)));
                        }
                    }
                }
            }
        }
        if (r > shells && best > static_cast<double>(shells) * cell) {
            for (const auto& [a, b] : edges) {
                best = std::min(best, segmentDistance(p, at(positions, a), at(positions, b)));
            }
        }
        distances.push_back(best);
    }
    const auto p99 = static_cast<std::size_t>(0.99 * static_cast<double>(distances.size() - 1));
    std::nth_element(distances.begin(), distances.begin() + static_cast<std::ptrdiff_t>(p99), distances.end());
    result.p99 = distances[p99];
    result.max = *std::max_element(distances.begin(), distances.end());
    return result;
}

} // namespace meshtinker::simplify
