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
        // Shells of cells around p's, outwards: once shells 0 to r - 1 are
        // measured, an edge left is in a cell r or more away, so at least
        // r - 1 cells away from p, wherever p is in its own. Past a few
        // shells, every edge is measured instead.
        constexpr std::int64_t shells = 8;
        std::int64_t r = 0;
        for (; r <= shells && r <= reach + std::max({std::abs(c[0]), std::abs(c[1]), std::abs(c[2])}); ++r) {
            if (r > 0 && best <= static_cast<double>(r - 1) * cell) {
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

std::uint64_t weldSeams(const float* positions, std::size_t vertex_count, common::LargeArray<std::uint32_t>& indices,
                        double tolerance, common::Workspace& workspace) {
    if (tolerance <= 0) {
        return 0;
    }
    std::vector<std::uint32_t> border;
    {
        const common::LargeArray<std::uint8_t> on_border = borderVertices(indices.data(), indices.size(), vertex_count, workspace);
        for (std::size_t v = 0; v < vertex_count; ++v) {
            if (on_border[v] != 0) {
                border.push_back(static_cast<std::uint32_t>(v));
            }
        }
    }
    // Border vertices by grid cell of side `tolerance`.
    using Cell = std::array<std::int64_t, 3>;
    const auto cellOf = [&](std::uint32_t v) {
        const Point p = at(positions, v);
        return Cell{static_cast<std::int64_t>(std::floor(p[0] / tolerance)),
                    static_cast<std::int64_t>(std::floor(p[1] / tolerance)),
                    static_cast<std::int64_t>(std::floor(p[2] / tolerance))};
    };
    const auto keyOf = [](const Cell& c) {
        return (static_cast<std::uint64_t>(c[0]) * 73856093U) ^ (static_cast<std::uint64_t>(c[1]) * 19349663U) ^
               (static_cast<std::uint64_t>(c[2]) * 83492791U);
    };
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
    grid.reserve(border.size());
    for (std::size_t i = 0; i < border.size(); ++i) {
        grid[keyOf(cellOf(border[i]))].push_back(static_cast<std::uint32_t>(i));
    }
    std::vector<std::uint32_t> parent(border.size());
    for (std::size_t i = 0; i < parent.size(); ++i) {
        parent[i] = static_cast<std::uint32_t>(i);
    }
    const auto root = [&](std::uint32_t i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    const double tolerance2 = tolerance * tolerance;
    for (std::size_t i = 0; i < border.size(); ++i) {
        const Point p = at(positions, border[i]);
        const Cell c = cellOf(border[i]);
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const auto it = grid.find(keyOf({c[0] + dx, c[1] + dy, c[2] + dz}));
                    if (it == grid.end()) {
                        continue;
                    }
                    for (const std::uint32_t j : it->second) {
                        if (j <= i) {
                            continue;
                        }
                        const Point q = at(positions, border[j]);
                        const double d2 = (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) +
                                          (p[2] - q[2]) * (p[2] - q[2]);
                        if (d2 <= tolerance2) {
                            const std::uint32_t a = root(static_cast<std::uint32_t>(i));
                            const std::uint32_t b = root(j);
                            parent[std::max(a, b)] = std::min(a, b);
                        }
                    }
                }
            }
        }
    }
    std::unordered_map<std::uint32_t, std::uint32_t> target;
    for (std::size_t i = 0; i < border.size(); ++i) {
        const std::uint32_t r = root(static_cast<std::uint32_t>(i));
        if (r != i) {
            target[border[i]] = border[r];
        }
    }
    if (target.empty()) {
        return 0;
    }
    std::size_t kept = 0;
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
        std::array<std::uint32_t, 3> triangle{};
        for (std::size_t k = 0; k < 3; ++k) {
            const auto it = target.find(indices[t + k]);
            triangle[k] = it != target.end() ? it->second : indices[t + k];
        }
        if (triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[0] == triangle[2]) {
            continue;
        }
        for (std::size_t k = 0; k < 3; ++k) {
            indices[kept++] = triangle[k];
        }
    }
    indices.shrink(kept);
    return target.size();
}

} // namespace meshtinker::simplify
