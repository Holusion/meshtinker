#pragma once

#include "uv.hpp"

#include "meshtinker/gltf/primitive_data.hpp"
#include "meshtinker/image/image.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// Layouts of UV charts: one material group's, and pages shared by several
// (docs/uv.md#repack-dont-re-chart, docs/uv.md#merging).

namespace meshtinker::uv {

struct Primitive {
    std::size_t mesh = 0;
    std::size_t primitive = 0;
    gltf::TriangleData data;
    // TEXCOORD_<set> among data.attributes.
    std::size_t texcoord = 0;
    // The first vertex in the group's UV mesh.
    std::uint32_t offset = 0;
};

// A group of materials that share images (docs/uv.md#groups), ready to pack.
struct Unit {
    // Among the report's groups.
    std::size_t index = 0;
    std::vector<std::size_t> materials;
    // The group's images, in the order of Group::images.
    std::vector<std::size_t> images;
    std::map<std::size_t, image::Content> content;
    // Small flat images, which keep their file and stay out of the layout.
    std::vector<bool> uniform;
    std::vector<std::uint32_t> divisors;
    std::uint32_t snap = 1;
    std::uint32_t fine_width = 0;
    std::uint32_t fine_height = 0;
    bool repeats = false;
    std::string texcoord_name;
    // Groups with equal keys can share images; empty for none.
    std::string key;
    // Positions in `images` of the images in the layout, in key order: the
    // n-th of each group merged goes into the page's n-th image.
    std::vector<std::size_t> slots;
    std::vector<Primitive> primitives;
    // The UV mesh, in fine texels, and its triangles.
    std::vector<float> uv_mesh;
    std::vector<std::uint32_t> indices;
    double seconds = 0;
};

// Where the charts of one or more units go in one layout.
struct Placement {
    // Per unit, each vertex's chart (numbered over the layout), -1 for none.
    std::vector<std::vector<std::int32_t>> chart_of;
    std::vector<std::array<std::int64_t, 2>> moves;
    image::Size size;
    std::uint64_t charts = 0;
    // Whether xatlas took the UV meshes, and whether every drawn vertex
    // ended in a chart.
    bool added = false;
    bool ok = false;
};

// Packs the charts of `units` together in fine texels (docs/uv.md#repack-dont-re-chart).
// Units packed together have the same divisors, so the same snap.
Placement pack(const std::vector<Unit*>& units, const Options& options);

// A unit's charts left where they are, in a block cropped to the texels they
// read: for a page, when repacking them gains less than cropping.
Placement cropped(const Unit& unit, const Placement& alone);

// Blocks placed side by side in one page. Every block's sides are whole
// multiples of 4 snaps and carry the layout's margin, so blocks touch.
struct Arrangement {
    std::vector<std::array<std::int64_t, 2>> offsets;
    image::Size size;
    bool ok = false;
};

// The arrangement of `blocks` with the smallest area within `cap`, over page
// widths around the square that would hold them.
Arrangement arrange(const std::vector<image::Size>& blocks, std::uint32_t snap, std::uint32_t cap);

// Texels of a unit's images in `size` (fine texels): the images in the layout
// at their divisor, and the uniform ones as they are.
std::uint64_t texelsIn(const Unit& unit, const std::vector<GroupImage>& images, image::Size size);


std::uint64_t texelsOf(const std::vector<GroupImage>& images);

} // namespace meshtinker::uv
