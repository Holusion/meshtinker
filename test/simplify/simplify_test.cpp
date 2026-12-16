#include "commands/simplify/border.hpp"
#include "commands/simplify/simplify.hpp"

#include "meshtinker/gltf/document.hpp"
#include "meshtinker/gltf/geometry.hpp"
#include "meshtinker/gltf/layout.hpp"
#include "meshtinker/gltf/writer.hpp"
#include "support/check.hpp"
#include "support/fixtures.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>

namespace fs = std::filesystem;
using namespace meshtinker;
using gltf::Document;

namespace {

struct Run {
    simplify::Report report;
    common::Diagnostics diagnostics;
    fs::path model;
};

Run run(const std::string& fixture, double error = simplify::default_error, bool lock_border = false,
        bool positions_only = false) {
    const test::Fixture& f = test::fixture(fixture.c_str());
    const fs::path directory = test::workDirectory("simplify/" + fixture + "-" + std::to_string(error) +
                                                   (lock_border ? "-lock-border" : "") +
                                                   (positions_only ? "-positions-only" : ""));
    Run result;
    simplify::Options options;
    options.error = error;
    options.lock_border = lock_border;
    options.positions_only = positions_only;
    common::Workspace workspace(directory, false);
    common::Outputs outputs;
    result.report = simplify::simplify(f.model, directory, fixture, options, workspace, outputs, result.diagnostics);
    outputs.commit();
    result.model = directory / (fixture + ".gltf");
    return result;
}

using Vertex = std::vector<float>;

// Every vertex of a primitive, as all its attribute values in attribute-name order.
std::vector<Vertex> vertices(const cgltf_primitive& primitive) {
    std::map<std::string, const cgltf_accessor*> attributes;
    for (std::size_t a = 0; a < primitive.attributes_count; ++a) {
        attributes[primitive.attributes[a].name] = primitive.attributes[a].data;
    }
    const std::size_t count = attributes.at("POSITION")->count;
    std::vector<Vertex> result(count);
    for (const auto& [name, accessor] : attributes) {
        const std::size_t n = cgltf_num_components(accessor->type);
        for (std::size_t v = 0; v < count; ++v) {
            float value[4] = {};
            cgltf_accessor_read_float(accessor, v, value, n);
            result[v].insert(result[v].end(), value, value + n);
        }
    }
    return result;
}

std::vector<std::array<float, 3>> positions(const cgltf_primitive& primitive) {
    const cgltf_accessor* accessor = gltf::findAttribute(primitive, cgltf_attribute_type_position, 0);
    std::vector<std::array<float, 3>> result(accessor->count);
    for (std::size_t v = 0; v < accessor->count; ++v) {
        cgltf_accessor_read_float(accessor, v, result[v].data(), 3);
    }
    return result;
}

std::vector<std::array<std::uint32_t, 3>> triangles(const cgltf_primitive& primitive) {
    std::vector<std::array<std::uint32_t, 3>> result(primitive.indices->count / 3);
    for (std::size_t t = 0; t < result.size(); ++t) {
        for (std::size_t k = 0; k < 3; ++k) {
            result[t][k] = static_cast<std::uint32_t>(cgltf_accessor_read_index(primitive.indices, 3 * t + k));
        }
    }
    return result;
}

using Point = std::array<double, 3>;

Point toPoint(const std::array<float, 3>& p) { return {p[0], p[1], p[2]}; }
Point sub(const Point& a, const Point& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const Point& a, const Point& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Distance from p to triangle abc (Ericson, Real-Time Collision Detection, 5.1.5).
double distance(const Point& p, const Point& a, const Point& b, const Point& c) {
    const Point ab = sub(b, a);
    const Point ac = sub(c, a);
    const Point ap = sub(p, a);
    const double d1 = dot(ab, ap);
    const double d2 = dot(ac, ap);
    const auto length = [](const Point& v) { return std::sqrt(dot(v, v)); };
    const auto at = [&](double v, double w) {
        return length(sub(p, {a[0] + ab[0] * v + ac[0] * w, a[1] + ab[1] * v + ac[1] * w, a[2] + ab[2] * v + ac[2] * w}));
    };
    if (d1 <= 0 && d2 <= 0) {
        return length(ap);
    }
    const Point bp = sub(p, b);
    const double d3 = dot(ab, bp);
    const double d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) {
        return length(bp);
    }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        return at(d1 / (d1 - d3), 0);
    }
    const Point cp = sub(p, c);
    const double d5 = dot(ab, cp);
    const double d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) {
        return length(cp);
    }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        return at(0, d2 / (d2 - d6));
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return length(sub(p, {b[0] + (c[0] - b[0]) * w, b[1] + (c[1] - b[1]) * w, b[2] + (c[2] - b[2]) * w}));
    }
    const double denominator = 1 / (va + vb + vc);
    return at(vb * denominator, vc * denominator);
}

std::map<std::string, std::string> filesIn(const fs::path& directory) {
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::directory_iterator(directory)) {
        std::ifstream in(entry.path(), std::ios::binary);
        files[entry.path().filename().u8string()] =
            std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    return files;
}

} // namespace

// Positions two primitives share in the input are in both after
// simplification: the borders between tiles stay sealed, whether the tiles
// are primitives of one mesh or meshes drawn in one space.
TEST_CASE(borders_between_primitives_stay_sealed) {
    for (const char* fixture : {"scan-tiles", "scan-meshes"}) {
        const Document input = Document::read(test::fixture(fixture).model);
        const Run result = run(fixture, 0.01);
        const Document output = Document::read(result.model);
        CHECK_EQ(result.report.simplified, std::uint64_t{4});
        CHECK(result.report.output.faces < result.report.input.faces / 2);
        // Every node has the same transform: positions compare directly.
        const auto all = [](const Document& document) {
            std::vector<const cgltf_primitive*> primitives;
            for (std::size_t m = 0; m < document.data().meshes_count; ++m) {
                for (std::size_t p = 0; p < document.data().meshes[m].primitives_count; ++p) {
                    primitives.push_back(&document.data().meshes[m].primitives[p]);
                }
            }
            return primitives;
        };
        const std::vector<const cgltf_primitive*> before = all(input);
        const std::vector<const cgltf_primitive*> after = all(output);
        std::map<std::array<float, 3>, std::set<std::size_t>> owners;
        for (std::size_t p = 0; p < before.size(); ++p) {
            for (const auto& position : positions(*before[p])) {
                owners[position].insert(p);
            }
        }
        std::vector<std::set<std::array<float, 3>>> kept(after.size());
        for (std::size_t p = 0; p < after.size(); ++p) {
            for (const auto& position : positions(*after[p])) {
                kept[p].insert(position);
            }
        }
        std::size_t shared = 0;
        for (const auto& [position, primitives] : owners) {
            if (primitives.size() < 2) {
                continue;
            }
            ++shared;
            for (const std::size_t p : primitives) {
                CHECK(kept[p].count(position) == 1);
            }
        }
        CHECK(shared > 0);
        if (test::failureCount() > 0) {
            std::fprintf(stderr, "  in fixture %s\n", fixture);
            return;
        }
    }
}

namespace {

// The positions on the scene's open borders: ends of edges, compared by
// position across primitives, that only one triangle uses.
std::set<std::array<float, 3>> openBorder(const Document& document) {
    std::map<std::pair<std::array<float, 3>, std::array<float, 3>>, int> edges;
    for (std::size_t m = 0; m < document.data().meshes_count; ++m) {
        for (std::size_t p = 0; p < document.data().meshes[m].primitives_count; ++p) {
            const cgltf_primitive& primitive = document.data().meshes[m].primitives[p];
            const auto points = positions(primitive);
            for (const auto& t : triangles(primitive)) {
                for (std::size_t k = 0; k < 3; ++k) {
                    auto a = points[t[k]];
                    auto b = points[t[(k + 1) % 3]];
                    if (b < a) {
                        std::swap(a, b);
                    }
                    ++edges[{a, b}];
                }
            }
        }
    }
    std::set<std::array<float, 3>> border;
    for (const auto& [edge, count] : edges) {
        if (count == 1) {
            border.insert(edge.first);
            border.insert(edge.second);
        }
    }
    return border;
}

std::set<std::array<float, 3>> allPositions(const Document& document) {
    std::set<std::array<float, 3>> result;
    for (std::size_t m = 0; m < document.data().meshes_count; ++m) {
        for (std::size_t p = 0; p < document.data().meshes[m].primitives_count; ++p) {
            for (const auto& position : positions(document.data().meshes[m].primitives[p])) {
                result.insert(position);
            }
        }
    }
    return result;
}

} // namespace

// --lock-border keeps every vertex of the scene's open border: the outer
// edge of scan-tiles stands for the edge a neighbouring tile, simplified on
// its own, shares with it. Without it, the border is simplified too.
TEST_CASE(lock_border_keeps_open_borders) {
    const Document input = Document::read(test::fixture("scan-tiles").model);
    const std::set<std::array<float, 3>> border = openBorder(input);
    CHECK(border.size() > 16);
    for (const bool lock : {true, false}) {
        const Run result = run("scan-tiles", 0.01, lock);
        CHECK(result.report.output.faces < result.report.input.faces / 2);
        const std::set<std::array<float, 3>> kept = allPositions(Document::read(result.model));
        std::size_t lost = 0;
        for (const auto& position : border) {
            lost += kept.count(position) == 0 ? 1U : 0U;
        }
        if (lock) {
            CHECK_EQ(lost, std::size_t{0});
        } else {
            CHECK(lost > 0);
        }
    }
}

// Simplification only removes vertices: each output vertex is an input
// vertex, with every attribute it had.
TEST_CASE(output_vertices_are_input_vertices) {
    const Document input = Document::read(test::fixture("scan-tiles").model);
    const Run result = run("scan-tiles", 0.01);
    const Document output = Document::read(result.model);
    for (std::size_t p = 0; p < output.data().meshes[0].primitives_count; ++p) {
        const std::vector<Vertex> before = vertices(input.data().meshes[0].primitives[p]);
        const std::set<Vertex> known(before.begin(), before.end());
        for (const Vertex& vertex : vertices(output.data().meshes[0].primitives[p])) {
            CHECK(known.count(vertex) == 1);
        }
    }
}

// Every input vertex lies close to the simplified surface. meshoptimizer's
// error is a quadric estimate, not a bound on the distance: on this fixture
// the farthest input vertex is 1.5 times the error away at 0.001, and 2.1
// times at 0.01 (docs/simplify.md). The slack catches scale mistakes.
TEST_CASE(input_stays_within_the_error_of_the_output) {
    for (const double error : {0.001, 0.01}) {
        const Document input = Document::read(test::fixture("scan-tiles").model);
        const Run result = run("scan-tiles", error);
        const Document output = Document::read(result.model);
        Point min{1e30, 1e30, 1e30};
        Point max{-1e30, -1e30, -1e30};
        for (std::size_t p = 0; p < input.data().meshes[0].primitives_count; ++p) {
            for (const auto& position : positions(input.data().meshes[0].primitives[p])) {
                for (std::size_t k = 0; k < 3; ++k) {
                    min[k] = std::min(min[k], static_cast<double>(position[k]));
                    max[k] = std::max(max[k], static_cast<double>(position[k]));
                }
            }
        }
        const double scale = std::max({max[0] - min[0], max[1] - min[1], max[2] - min[2]});
        double worst = 0;
        for (std::size_t p = 0; p < input.data().meshes[0].primitives_count; ++p) {
            const cgltf_primitive& simplified = output.data().meshes[0].primitives[p];
            const auto points = positions(simplified);
            const auto faces = triangles(simplified);
            for (const auto& position : positions(input.data().meshes[0].primitives[p])) {
                double nearest = 1e30;
                for (const auto& face : faces) {
                    nearest = std::min(nearest, distance(toPoint(position), toPoint(points[face[0]]),
                                                         toPoint(points[face[1]]), toPoint(points[face[2]])));
                }
                worst = std::max(worst, nearest / scale);
            }
        }
        CHECK(result.report.achieved_error <= error);
        CHECK(worst <= 2.5 * error);
        std::fprintf(stderr, "error %g: worst vertex distance %g of the mesh's size\n", error, worst);
    }
}

// A model with nothing to collapse is written as `import` writes it.
TEST_CASE(nothing_to_collapse_writes_the_import) {
    const Run result = run("triangle");
    CHECK_EQ(result.report.unchanged, std::uint64_t{1});
    CHECK_EQ(result.report.simplified, std::uint64_t{0});
    const Document source = Document::read(test::fixture("triangle").model);
    common::Diagnostics diagnostics;
    const fs::path imported = test::workDirectory("simplify/triangle-import");
    common::Outputs outputs;
    gltf::writeSeparate(source, gltf::normalizedLayout(source, gltf::selectScene(source), diagnostics), imported,
                        "triangle", outputs);
    outputs.commit();
    std::map<std::string, std::string> written = filesIn(result.model.parent_path());
    CHECK(written == filesIn(imported));
}

// A simplified Draco primitive is written plain, and the extension goes.
TEST_CASE(simplified_draco_is_written_plain) {
    const Run result = run("draco", 0.01);
    CHECK_EQ(result.report.simplified, std::uint64_t{1});
    const Document output = Document::read(result.model);
    CHECK(!output.json().contains("extensionsUsed"));
    CHECK(!output.data().meshes[0].primitives[0].has_draco_mesh_compression);
}

// Points and lines are copied, with a warning. Strips and fans are read as
// lists, with their winding.
TEST_CASE(points_and_lines_are_copied) {
    const Run result = run("modes", 0.5);
    CHECK_EQ(result.report.skipped, std::uint64_t{4});
    CHECK_EQ(result.report.simplified + result.report.unchanged + result.report.removed, std::uint64_t{3});
    CHECK_EQ(result.diagnostics.toJson()[0]["code"].get<std::string>(), std::string("points-and-lines-kept"));
}

// A primitive that loses every triangle is removed on the spot, and what only
// it used goes with it: its material, texture and image. Its node stays.
TEST_CASE(emptied_primitives_are_removed) {
    const Run result = run("textured-glb", 1.0);
    CHECK_EQ(result.report.removed, std::uint64_t{1});
    CHECK_EQ(result.report.output.primitives, std::uint64_t{0});
    CHECK_EQ(result.diagnostics.toJson()[0]["code"].get<std::string>(), std::string("primitive-removed"));
    const Document output = Document::read(result.model);
    const gltf::Json& json = output.json();
    for (const char* kind : {"meshes", "materials", "textures", "images", "samplers", "accessors", "bufferViews"}) {
        CHECK(!json.contains(kind));
    }
    CHECK_EQ(json["nodes"].size(), std::size_t{1});
    CHECK(!json["nodes"][0].contains("mesh"));
    for (const gltf::WrittenFile& file : result.report.files) {
        CHECK(file.role == gltf::FileRole::gltf);
    }
}

// The error is measured on the scene in world space, and converted to each
// mesh's units through its node's scale: the same geometry drawn twice as
// large loses the same share of its triangles.
TEST_CASE(error_is_relative_to_the_scene) {
    const Run tiles = run("scan-tiles", 0.01);
    const Run meshes = run("scan-meshes", 0.01);
    CHECK_EQ(tiles.report.output.faces, meshes.report.output.faces);
    CHECK(tiles.report.achieved_error <= 0.01);
    CHECK(tiles.report.achieved_error > 0.005);
}


// Disconnected parts smaller than the error go (meshopt_SimplifyPrune);
// larger ones stay, whatever primitive they're in.
TEST_CASE(parts_smaller_than_the_error_are_removed) {
    const auto highest = [](const fs::path& model) {
        const Document output = Document::read(model);
        std::array<float, 3> max{-1e30F, -1e30F, -1e30F};
        for (const auto& position : positions(output.data().meshes[0].primitives[0])) {
            for (std::size_t k = 0; k < 3; ++k) {
                max[k] = std::max(max[k], position[k]);
            }
        }
        return max;
    };
    // The scene is 2.525 units wide: 0.001 of it is smaller than the 0.05
    // cube at x = 1.5, larger than the 0.001 cube at y = 1.5.
    const std::array<float, 3> kept = highest(run("noise").model);
    CHECK(kept[0] > 1.5F);
    CHECK(kept[1] < 1.1F);
    // 0.03 of it is larger than both.
    const std::array<float, 3> cleared = highest(run("noise", 0.03).model);
    CHECK(cleared[0] < 1.1F);
    CHECK(cleared[1] < 1.1F);
    // A primitive that is only a small part goes whole.
    const Run floater = run("floater", 0.01);
    CHECK_EQ(floater.report.removed, std::uint64_t{1});
}

namespace {

std::array<float, 3> faceNormal(const std::vector<std::array<float, 3>>& points, const std::array<std::uint32_t, 3>& t) {
    const auto& a = points[t[0]];
    const auto& b = points[t[1]];
    const auto& c = points[t[2]];
    const std::array<float, 3> u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const std::array<float, 3> v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    return {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
}

// The output of --positions-only: one mesh, one primitive.
const cgltf_primitive& onlyPrimitive(const Document& document) {
    CHECK_EQ(document.data().meshes_count, std::size_t{1});
    CHECK_EQ(document.data().meshes[0].primitives_count, std::size_t{1});
    return document.data().meshes[0].primitives[0];
}

} // namespace

// Every primitive becomes one surface with POSITION and a smooth NORMAL, and
// nothing else: no material, textures or images. Simplified without seams or
// locks, it goes further than with them.
TEST_CASE(positions_only_merges_one_surface) {
    const Run kept_uvs = run("scan-tiles", 0.01);
    const Run result = run("scan-tiles", 0.01, false, true);
    const Document output = Document::read(result.model);
    const cgltf_data& data = output.data();
    const cgltf_primitive& primitive = onlyPrimitive(output);
    CHECK_EQ(primitive.attributes_count, std::size_t{2});
    CHECK(gltf::findAttribute(primitive, cgltf_attribute_type_normal, 0) != nullptr);
    CHECK(primitive.material == nullptr);
    CHECK_EQ(data.materials_count + data.textures_count + data.images_count, std::size_t{0});
    CHECK_EQ(result.report.simplified, std::uint64_t{4});
    CHECK(result.report.output.faces < kept_uvs.report.output.faces);
    CHECK(result.report.achieved_error <= 0.01);
    // Normals are unit length, and on the side the triangles face.
    const auto points = positions(primitive);
    std::vector<std::array<float, 3>> normals(points.size());
    const cgltf_accessor* normal = gltf::findAttribute(primitive, cgltf_attribute_type_normal, 0);
    for (std::size_t v = 0; v < normals.size(); ++v) {
        cgltf_accessor_read_float(normal, v, normals[v].data(), 3);
        const double length = std::sqrt(dot(toPoint(normals[v]), toPoint(normals[v])));
        CHECK(std::abs(length - 1) < 1e-5);
    }
    // A coarse surface can have a face that leans against its smooth
    // normals: almost all agree.
    std::size_t agree = 0;
    const auto faces = triangles(primitive);
    for (const auto& t : faces) {
        const Point face = toPoint(faceNormal(points, t));
        Point mean{};
        for (const std::uint32_t v : t) {
            for (std::size_t k = 0; k < 3; ++k) {
                mean[k] += normals[v][k];
            }
        }
        agree += dot(face, mean) > 0 ? 1U : 0U;
    }
    CHECK(agree * 100 >= faces.size() * 98);
    // The open border moved, within a few times the error.
    CHECK(result.report.border_vertices > 16);
    CHECK(result.report.border_max > 0);
    CHECK(result.report.border_p99 <= result.report.border_max);
    CHECK(result.report.border_max < 5 * 0.01);
    CHECK_EQ(result.report.scene_size > 0, true);
}

// With --lock-border, the merged surface keeps every open-border position,
// in world space: scan-tiles' node scales and translates it. Where the
// band closes on itself (phi 0 and 2 pi), its two sides are 1e-16 apart:
// that seam is welded, and is no border any more.
TEST_CASE(positions_only_locks_open_borders) {
    const Document input = Document::read(test::fixture("scan-tiles").model);
    std::set<std::array<float, 3>> border;
    const std::set<std::array<float, 3>> all_border = openBorder(input);
    for (const auto& p : all_border) {
        std::size_t near = 0;
        for (const auto& q : all_border) {
            near += std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) < 1e-6F ? 1U : 0U;
        }
        if (near == 1) {
            border.insert(p);
        }
    }
    CHECK(border.size() < all_border.size());
    const Run result = run("scan-tiles", 0.01, true, true);
    const std::set<std::array<float, 3>> kept = allPositions(Document::read(result.model));
    const cgltf_node& node = input.data().nodes[0];
    CHECK(node.has_rotation == 0 && node.has_matrix == 0);
    for (const auto& position : border) {
        std::array<float, 3> world{};
        for (std::size_t k = 0; k < 3; ++k) {
            world[k] = static_cast<float>(static_cast<double>(position[k]) * node.scale[k] + node.translation[k]);
        }
        CHECK(kept.count(world) == 1);
    }
    CHECK_EQ(result.report.border_max, 0.0);
    // The seam's two ends stay on the rims, once each.
    CHECK_EQ(result.report.border_vertices, std::uint64_t{border.size() + 2});
}

// Chunks that meet without sharing vertices are welded along their seam:
// the merged surface's only open border is its outline, where unwelded
// chunks would each move their side of the seam and open a crack.
TEST_CASE(positions_only_welds_seams) {
    const Document input = Document::read(test::fixture("scan-seams").model);
    std::size_t seam = 0;
    for (const auto& p : openBorder(input)) {
        seam += std::abs(p[0] - 1) < 0.001F && p[2] > 0.1F && p[2] < 0.9F ? 1U : 0U;
    }
    CHECK(seam > 10);
    const Run result = run("scan-seams", 0.01, false, true);
    CHECK_EQ(result.report.seams_welded, std::uint64_t{9});
    CHECK_EQ(result.report.folded_faces, std::uint64_t{0});
    for (const auto& p : openBorder(Document::read(result.model))) {
        const float outline = std::min({p[0], 2 - p[0], p[2], 1 - p[2]});
        CHECK(outline < 0.05F);
    }
}

// Meshes go into world space through every node and instance that draws
// them: the merged surface has the scene's bounds.
TEST_CASE(positions_only_is_in_world_space) {
    for (const char* fixture : {"rigid-hierarchy", "instancing", "shared"}) {
        const Run result = run(fixture, 0.001, false, true);
        const Document output = Document::read(result.model);
        const auto points = positions(onlyPrimitive(output));
        const nlohmann::json& bounds = test::fixture(fixture).expected["bounds"];
        for (std::size_t k = 0; k < 3; ++k) {
            float low = points[0][k];
            float high = points[0][k];
            for (const auto& p : points) {
                low = std::min(low, p[k]);
                high = std::max(high, p[k]);
            }
            CHECK(std::abs(low - bounds["min"][k].get<double>()) < 1e-5);
            CHECK(std::abs(high - bounds["max"][k].get<double>()) < 1e-5);
        }
        if (test::failureCount() > 0) {
            std::fprintf(stderr, "  in fixture %s\n", fixture);
            return;
        }
    }
}

// A mirroring node reverses its triangles' winding, as a viewer does: the
// mirrored square of `shared` (turned to the x = 0 plane) faces the way its
// translated copy's (at x >= 10) transformed normal says.
TEST_CASE(positions_only_keeps_mirrored_faces_outward) {
    const Document input = Document::read(test::fixture("shared").model);
    const cgltf_primitive& square = input.data().meshes[0].primitives[0];
    const auto local = positions(square);
    // The square lies in the z = 0 plane; its front faces +z or -z.
    const float side = faceNormal(local, triangles(square)[0])[2] > 0 ? 1.0F : -1.0F;
    const Run result = run("shared", 0.001, false, true);
    const Document output = Document::read(result.model);
    const cgltf_primitive& primitive = onlyPrimitive(output);
    const auto points = positions(primitive);
    std::size_t mirrored = 0;
    std::size_t translated = 0;
    for (const auto& t : triangles(primitive)) {
        const std::array<float, 3> n = faceNormal(points, t);
        if (std::abs(points[t[0]][0]) < 1e-6F && std::abs(points[t[1]][0]) < 1e-6F &&
            std::abs(points[t[2]][0]) < 1e-6F) {
            ++mirrored;
            CHECK(n[0] * side > 0);
        } else if (points[t[0]][0] >= 10) {
            ++translated;
            CHECK(n[2] * side > 0);
        }
    }
    CHECK_EQ(mirrored, std::size_t{2});
    CHECK_EQ(translated, std::size_t{2});
}

// Skinned and morphed primitives have no single surface: they stay as they
// are, with a warning.
TEST_CASE(positions_only_keeps_skinned_and_morphed) {
    for (const char* fixture : {"skinned", "morph"}) {
        const Run result = run(fixture, 0.001, false, true);
        CHECK_EQ(result.report.skipped, std::uint64_t{1});
        CHECK_EQ(result.report.simplified, std::uint64_t{0});
        CHECK_EQ(result.diagnostics.toJson()[0]["code"].get<std::string>(), std::string("skinned-or-morphed-kept"));
        const Document output = Document::read(result.model);
        CHECK_EQ(output.data().meshes_count, std::size_t{1});
        CHECK_EQ(output.data().meshes[0].primitives_count, std::size_t{1});
    }
}

// The border measure's grid search finds the same distances as measuring
// every edge, on triangles of many sizes: before, a soup of small ones,
// all edges open; after, larger ones over the same points.
TEST_CASE(border_distance_matches_brute_force) {
    common::Workspace workspace(test::workDirectory("simplify/border-distance"), false);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(0, 1);
    for (int round = 0; round < 20; ++round) {
        const std::uint32_t vertex_count = 600;
        std::vector<float> positions(3 * std::size_t{vertex_count});
        for (float& x : positions) {
            x = unit(random);
        }
        std::vector<std::uint32_t> before;
        std::vector<std::uint32_t> after;
        std::uniform_int_distribution<std::uint32_t> pick(0, vertex_count - 1);
        for (int t = 0; t < 100; ++t) {
            for (int k = 0; k < 3; ++k) {
                before.push_back(pick(random));
            }
        }
        // One part: the measure leaves out parts the output removed whole.
        for (std::uint32_t v = 1; v + 1 < vertex_count; v += 2) {
            before.insert(before.end(), {0, v, v + 1});
        }
        // After: few triangles, some long and some short edges.
        for (int t = 0; t < 4 + round; ++t) {
            const std::uint32_t a = pick(random);
            const std::uint32_t c = t % 2 == 0 ? pick(random) : (a + 1) % vertex_count;
            after.insert(after.end(), {a, pick(random), c});
        }
        const simplify::BorderDistance measured =
            simplify::borderDistance(positions.data(), vertex_count, before.data(), before.size(), after.data(), after.size(), workspace);
        // Brute force over the same open edges.
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> count;
        for (std::size_t t = 0; t < after.size(); t += 3) {
            for (std::size_t k = 0; k < 3; ++k) {
                const std::uint32_t a = after[t + k];
                const std::uint32_t b = after[t + (k + 1) % 3];
                ++count[{std::min(a, b), std::max(a, b)}];
            }
        }
        std::set<std::uint32_t> border;
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> before_count;
        for (std::size_t t = 0; t < before.size(); t += 3) {
            for (std::size_t k = 0; k < 3; ++k) {
                const std::uint32_t a = before[t + k];
                const std::uint32_t b = before[t + (k + 1) % 3];
                ++before_count[{std::min(a, b), std::max(a, b)}];
            }
        }
        for (const auto& [edge, n] : before_count) {
            if (n == 1) {
                border.insert(edge.first);
                border.insert(edge.second);
            }
        }
        const auto point = [&](std::uint32_t v) {
            const std::size_t i = 3 * std::size_t{v};
            return std::array<double, 3>{positions[i], positions[i + 1], positions[i + 2]};
        };
        double worst = 0;
        for (const std::uint32_t v : border) {
            const auto p = point(v);
            double best = 1e300;
            for (const auto& [edge, n] : count) {
                if (n != 1) {
                    continue;
                }
                const auto a = point(edge.first);
                const auto b = point(edge.second);
                std::array<double, 3> ab{};
                std::array<double, 3> ap{};
                double length2 = 0;
                double along = 0;
                for (std::size_t k = 0; k < 3; ++k) {
                    ab[k] = b[k] - a[k];
                    ap[k] = p[k] - a[k];
                    length2 += ab[k] * ab[k];
                    along += ap[k] * ab[k];
                }
                const double t = length2 > 0 ? std::clamp(along / length2, 0.0, 1.0) : 0;
                double d2 = 0;
                for (std::size_t k = 0; k < 3; ++k) {
                    d2 += (ap[k] - t * ab[k]) * (ap[k] - t * ab[k]);
                }
                best = std::min(best, std::sqrt(d2));
            }
            worst = std::max(worst, best);
        }
        CHECK(std::abs(measured.max - worst) < 1e-6);
        if (test::failureCount() > 0) {
            std::fprintf(stderr, "  round %d: measured %f, brute force %f\n", round, measured.max, worst);
            return;
        }
    }
}
