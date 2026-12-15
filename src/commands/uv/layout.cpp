#include "layout.hpp"

#include <xatlas.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <numeric>
#include <utility>

namespace meshtinker::uv {

namespace {

struct XatlasDeleter {
    void operator()(xatlas::Atlas* atlas) const { xatlas::Destroy(atlas); }
};

// Skyline bottom-left packing of `blocks` into a page `width` wide, tallest
// first: each block goes where its top is lowest, then leftmost (Jukka
// Jylänki, "A Thousand Ways to Pack the Bin", 2010). xatlas packs charts, not
// rectangles, and left 9 % more empty space on the campus scan's pages.
Arrangement skyline(const std::vector<image::Size>& blocks, const std::vector<std::size_t>& order, std::uint64_t width) {
    struct Segment {
        std::uint64_t x;
        std::uint64_t y;
        std::uint64_t width;
    };
    Arrangement arrangement;
    arrangement.offsets.resize(blocks.size());
    std::vector<Segment> line = {{0, 0, width}};
    std::uint64_t height = 0;
    for (const std::size_t b : order) {
        const std::uint64_t w = blocks[b].width;
        const std::uint64_t h = blocks[b].height;
        std::size_t best = line.size();
        std::uint64_t best_top = UINT64_MAX;
        std::uint64_t best_y = 0;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i].x + w > width) {
                break;
            }
            // The highest segment under the block.
            std::uint64_t y = 0;
            std::uint64_t covered = 0;
            for (std::size_t j = i; j < line.size() && covered < w; ++j) {
                y = std::max(y, line[j].y);
                covered += line[j].width;
            }
            if (y + h < best_top) {
                best_top = y + h;
                best_y = y;
                best = i;
            }
        }
        if (best == line.size()) {
            return arrangement; // Wider than the page.
        }
        const std::uint64_t x = line[best].x;
        arrangement.offsets[b] = {static_cast<std::int64_t>(x), static_cast<std::int64_t>(best_y)};
        height = std::max(height, best_top);
        // The block's top replaces the segments it covers.
        std::vector<Segment> next(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(best));
        next.push_back({x, best_top, w});
        for (std::size_t j = best; j < line.size(); ++j) {
            const std::uint64_t end = line[j].x + line[j].width;
            if (end <= x + w) {
                continue;
            }
            const std::uint64_t from = std::max(line[j].x, x + w);
            next.push_back({from, line[j].y, end - from});
        }
        // Neighbours at one height are one segment.
        line.clear();
        for (const Segment& segment : next) {
            if (!line.empty() && line.back().y == segment.y) {
                line.back().width += segment.width;
            } else {
                line.push_back(segment);
            }
        }
    }
    if (width > UINT32_MAX || height > UINT32_MAX) {
        return arrangement;
    }
    arrangement.size = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
    arrangement.ok = true;
    return arrangement;
}

} // namespace

// Packs the charts of `units` together in fine texels (docs/uv.md#repack-dont-re-chart).
// Units packed together have the same divisors, so the same snap.
Placement pack(const std::vector<Unit*>& units, const Options& options) {
    Placement placement;
    const std::uint32_t snap = units.front()->snap;
    std::unique_ptr<xatlas::Atlas, XatlasDeleter> atlas(xatlas::Create());
    // One UV mesh per unit: charts are found by shared UVs, and two units'
    // UVs overlap, since they map different images.
    for (Unit* unit : units) {
        xatlas::UvMeshDecl decl;
        decl.vertexUvData = unit->uv_mesh.data();
        decl.vertexCount = static_cast<std::uint32_t>(unit->uv_mesh.size() / 2);
        decl.vertexStride = sizeof(float) * 2;
        decl.indexData = unit->indices.data();
        decl.indexCount = static_cast<std::uint32_t>(unit->indices.size());
        decl.indexFormat = xatlas::IndexFormat::UInt32;
        if (xatlas::AddUvMesh(atlas.get(), decl) != xatlas::AddMeshError::Success) {
            return placement;
        }
    }
    placement.added = true;
    xatlas::ComputeCharts(atlas.get());
    xatlas::PackOptions pack;
    // In texels of the smallest image, as the rounding of moves is.
    pack.padding = options.padding * snap;
    pack.texelsPerUnit = 1.0f;
    pack.bilinear = true;
    // Block alignment would stretch charts by up to 4 texels.
    pack.blockAlign = false;
    pack.bruteForce = options.brute_force;
    // Moves only: rotating a chart would turn its normal map's tangent
    // space, and anything but whole texels would resample.
    pack.rotateCharts = false;
    pack.rotateChartsToAxis = false;
    xatlas::PackCharts(atlas.get(), pack);
    placement.charts = atlas->chartCount;

    // Each chart's move, rounded to whole base texels. xatlas stretches
    // every chart until its extents are whole texels (PackCharts, "Scale
    // the charts to use the entire texel area available"), by less than a
    // texel without block alignment. The chart is moved unstretched, by
    // the move of its minimum corner: it stays within 1.5 texels of the
    // room xatlas gave it, which the padding absorbs. Chart numbers run on
    // across the UV meshes (xatlas's output meshes).
    constexpr double far = 1e30;
    std::vector<std::array<double, 4>> corners(atlas->chartCount, {far, far, far, far});
    placement.chart_of.resize(units.size());
    for (std::size_t u = 0; u < units.size(); ++u) {
        const Unit& unit = *units[u];
        const std::size_t vertex_total = unit.uv_mesh.size() / 2;
        std::vector<std::int32_t>& chart_of = placement.chart_of[u];
        chart_of.assign(vertex_total, -1);
        const xatlas::Mesh& packed = atlas->meshes[u];
        for (std::uint32_t i = 0; i < packed.vertexCount; ++i) {
            const xatlas::Vertex& vertex = packed.vertexArray[i];
            if (vertex.chartIndex < 0 || vertex.xref >= vertex_total) {
                continue;
            }
            auto& c = corners[static_cast<std::size_t>(vertex.chartIndex)];
            const std::size_t xref = vertex.xref;
            c[0] = std::min(c[0], static_cast<double>(unit.uv_mesh[xref * 2]));
            c[1] = std::min(c[1], static_cast<double>(unit.uv_mesh[xref * 2 + 1]));
            c[2] = std::min(c[2], static_cast<double>(vertex.uv[0]));
            c[3] = std::min(c[3], static_cast<double>(vertex.uv[1]));
            chart_of[vertex.xref] = vertex.chartIndex;
        }
    }
    std::vector<std::array<std::int64_t, 2>>& moves = placement.moves;
    moves.resize(atlas->chartCount);
    for (std::size_t c = 0; c < moves.size(); ++c) {
        const auto step = static_cast<double>(snap);
        moves[c] = {std::llround((corners[c][2] - corners[c][0]) / step) * snap,
                    std::llround((corners[c][3] - corners[c][1]) / step) * snap};
    }
    for (std::size_t u = 0; u < units.size(); ++u) {
        const Unit& unit = *units[u];
        const std::vector<float>& uv_mesh = unit.uv_mesh;
        const std::vector<std::uint32_t>& indices = unit.indices;
        const std::size_t vertex_total = uv_mesh.size() / 2;
        std::vector<std::int32_t>& chart_of = placement.chart_of[u];
        // Vertices of triangles xatlas left out (zero area in UV space) move
        // with a chart that shares their UV, else with any chart of their
        // triangle.
        std::map<std::pair<float, float>, std::int32_t> chart_at;
        for (std::size_t v = 0; v < vertex_total; ++v) {
            if (chart_of[v] >= 0) {
                chart_at.emplace(std::make_pair(uv_mesh[v * 2], uv_mesh[v * 2 + 1]), chart_of[v]);
            }
        }
        for (std::size_t v = 0; v < vertex_total; ++v) {
            if (chart_of[v] < 0) {
                const auto found = chart_at.find(std::make_pair(uv_mesh[v * 2], uv_mesh[v * 2 + 1]));
                if (found != chart_at.end()) {
                    chart_of[v] = found->second;
                }
            }
        }
        for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
            std::int32_t chart = -1;
            for (std::size_t k = 0; k < 3; ++k) {
                chart = std::max(chart, chart_of[indices[t + k]]);
            }
            for (std::size_t k = 0; k < 3 && chart >= 0; ++k) {
                if (chart_of[indices[t + k]] < 0) {
                    chart_of[indices[t + k]] = chart;
                }
            }
        }
        // Triangles still out of every chart have no area in UV space and
        // share no UV with a chart: each samples one point or line of the
        // source. They move with the chart of the placed vertex nearest
        // their centroid, which keeps those texels when the point is in
        // or near that chart. A brute-force search, so only for a few.
        constexpr std::size_t max_isolated = 1000;
        std::vector<std::size_t> isolated;
        for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
            if (chart_of[indices[t]] < 0 && chart_of[indices[t + 1]] < 0 && chart_of[indices[t + 2]] < 0) {
                isolated.push_back(t);
            }
        }
        if (!isolated.empty() && isolated.size() <= max_isolated) {
            for (const std::size_t t : isolated) {
                double cx = 0;
                double cy = 0;
                for (std::size_t k = 0; k < 3; ++k) {
                    cx += static_cast<double>(uv_mesh[static_cast<std::size_t>(indices[t + k]) * 2]) / 3;
                    cy += static_cast<double>(uv_mesh[static_cast<std::size_t>(indices[t + k]) * 2 + 1]) / 3;
                }
                double best = 1e300;
                std::int32_t chart = -1;
                for (std::size_t v = 0; v < vertex_total; ++v) {
                    if (chart_of[v] < 0) {
                        continue;
                    }
                    const double dx = static_cast<double>(uv_mesh[v * 2]) - cx;
                    const double dy = static_cast<double>(uv_mesh[v * 2 + 1]) - cy;
                    if (dx * dx + dy * dy < best) {
                        best = dx * dx + dy * dy;
                        chart = chart_of[v];
                    }
                }
                for (std::size_t k = 0; k < 3; ++k) {
                    chart_of[indices[t + k]] = chart;
                }
            }
        }
        // Vertices no triangle uses aren't drawn: they keep their UVs.
        std::vector<bool> used(vertex_total, false);
        for (const std::uint32_t index : indices) {
            used[index] = true;
        }
        for (std::size_t v = 0; v < vertex_total; ++v) {
            if (chart_of[v] < 0 && used[v]) {
                return placement; // Not ok.
            }
        }
    }

    // The atlas's size: the moved charts' bounds with a margin of 2 base
    // texels on every side, so that the texels copied around a chart at
    // the edge (1.5 texels, bake.hpp) stay inside, in multiples of 4 for
    // ktx. xatlas places some charts against the edge, without padding.
    const double margin = 2.0 * snap;
    double min_x = 1e30;
    double min_y = 1e30;
    double max_x = -1e30;
    double max_y = -1e30;
    for (std::size_t u = 0; u < units.size(); ++u) {
        const std::vector<float>& uv_mesh = units[u]->uv_mesh;
        const std::vector<std::int32_t>& chart_of = placement.chart_of[u];
        for (std::size_t v = 0; v < chart_of.size(); ++v) {
            if (chart_of[v] < 0) {
                continue; // Not drawn.
            }
            const auto& m = moves[static_cast<std::size_t>(chart_of[v])];
            const double x = static_cast<double>(uv_mesh[v * 2]) + static_cast<double>(m[0]);
            const double y = static_cast<double>(uv_mesh[v * 2 + 1]) + static_cast<double>(m[1]);
            min_x = std::min(min_x, x);
            min_y = std::min(min_y, y);
            max_x = std::max(max_x, x);
            max_y = std::max(max_y, y);
        }
    }
    if (min_x > max_x) {
        min_x = max_x = min_y = max_y = 0; // Nothing drawn.
    }
    const auto shift_x = static_cast<std::int64_t>(std::ceil((margin - min_x) / snap)) * snap;
    const auto shift_y = static_cast<std::int64_t>(std::ceil((margin - min_y) / snap)) * snap;
    for (auto& m : moves) {
        m[0] += shift_x;
        m[1] += shift_y;
    }
    placement.size = image::fittedSize({static_cast<std::uint32_t>(std::ceil(max_x + static_cast<double>(shift_x) + margin)),
                                        static_cast<std::uint32_t>(std::ceil(max_y + static_cast<double>(shift_y) + margin))},
                                       0, 4 * snap);
    placement.ok = true;
    return placement;
}

// A unit's charts left where they are, in a block cropped to the texels they
// read: for a page, when repacking them gains less than cropping.
Placement cropped(const Unit& unit, const Placement& alone) {
    Placement block;
    block.added = true;
    block.ok = true;
    block.charts = alone.charts;
    const std::vector<std::int32_t>& drawn = alone.chart_of.front();
    double min_x = 1e30;
    double min_y = 1e30;
    double max_x = -1e30;
    double max_y = -1e30;
    for (std::size_t v = 0; v < drawn.size(); ++v) {
        if (drawn[v] >= 0) {
            min_x = std::min(min_x, static_cast<double>(unit.uv_mesh[v * 2]));
            min_y = std::min(min_y, static_cast<double>(unit.uv_mesh[v * 2 + 1]));
            max_x = std::max(max_x, static_cast<double>(unit.uv_mesh[v * 2]));
            max_y = std::max(max_y, static_cast<double>(unit.uv_mesh[v * 2 + 1]));
        }
    }
    if (min_x > max_x) {
        min_x = max_x = min_y = max_y = 0; // Nothing drawn.
    }
    // The margin of any layout (pack), in whole snaps.
    const double margin = 2.0 * unit.snap;
    const auto snap = static_cast<double>(unit.snap);
    const auto origin_x = static_cast<std::int64_t>(std::floor((min_x - margin) / snap)) * unit.snap;
    const auto origin_y = static_cast<std::int64_t>(std::floor((min_y - margin) / snap)) * unit.snap;
    block.chart_of.push_back(drawn);
    for (std::int32_t& chart : block.chart_of.front()) {
        chart = chart >= 0 ? 0 : -1;
    }
    block.moves = {{-origin_x, -origin_y}};
    block.size = image::fittedSize({static_cast<std::uint32_t>(std::ceil(max_x - static_cast<double>(origin_x) + margin)),
                                    static_cast<std::uint32_t>(std::ceil(max_y - static_cast<double>(origin_y) + margin))},
                                   0, 4 * unit.snap);
    return block;
}

// The arrangement of `blocks` with the smallest area within `cap`, over page
// widths around the square that would hold them.
Arrangement arrange(const std::vector<image::Size>& blocks, std::uint32_t snap, std::uint32_t cap) {
    std::vector<std::size_t> order(blocks.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return blocks[a].height != blocks[b].height ? blocks[a].height > blocks[b].height : blocks[a].width > blocks[b].width;
    });
    std::uint64_t area = 0;
    std::uint64_t widest = 0;
    for (const image::Size& block : blocks) {
        area += static_cast<std::uint64_t>(block.width) * block.height;
        widest = std::max<std::uint64_t>(widest, block.width);
    }
    const std::uint64_t step = std::uint64_t{4} * snap;
    Arrangement best;
    std::uint64_t best_area = UINT64_MAX;
    const double side = std::sqrt(static_cast<double>(area));
    for (int f = 0; f <= 12; ++f) {
        const double target = side * (0.8 + 0.05 * f);
        std::uint64_t width = std::max(widest, static_cast<std::uint64_t>(std::ceil(target / static_cast<double>(step))) * step);
        width = std::min<std::uint64_t>(width, std::max<std::uint64_t>(cap, widest));
        Arrangement arrangement = skyline(blocks, order, width);
        if (!arrangement.ok) {
            continue;
        }
        arrangement.size.height = static_cast<std::uint32_t>((arrangement.size.height + step - 1) / step * step);
        const std::uint64_t a = static_cast<std::uint64_t>(arrangement.size.width) * arrangement.size.height;
        const bool within = arrangement.size.height <= cap;
        const bool best_within = best.ok && best.size.height <= cap;
        if (!best.ok || (within && !best_within) || (within == best_within && a < best_area)) {
            best = std::move(arrangement);
            best_area = a;
        }
    }
    return best;
}

// Texels of a unit's images in `size` (fine texels): the images in the layout
// at their divisor, and the uniform ones as they are.
std::uint64_t texelsIn(const Unit& unit, const std::vector<GroupImage>& images, image::Size size) {
    std::uint64_t texels = 0;
    for (std::size_t k = 0; k < images.size(); ++k) {
        texels += unit.uniform[k] ? static_cast<std::uint64_t>(images[k].width) * images[k].height
                                  : static_cast<std::uint64_t>(size.width / unit.divisors[k]) * (size.height / unit.divisors[k]);
    }
    return texels;
}

std::uint64_t texelsOf(const std::vector<GroupImage>& images) {
    std::uint64_t texels = 0;
    for (const GroupImage& image : images) {
        texels += static_cast<std::uint64_t>(image.width) * image.height;
    }
    return texels;
}


} // namespace meshtinker::uv
