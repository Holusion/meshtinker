#include "commands/rebake/bvh.hpp"
#include "commands/rebake/rebake.hpp"
#include "commands/rebake/soup.hpp"
#include "commands/simplify/simplify.hpp"

#include "meshtinker/gltf/document.hpp"
#include "meshtinker/gltf/geometry.hpp"
#include "meshtinker/gltf/layout.hpp"
#include "meshtinker/gltf/meshopt_memory.hpp"
#include "meshtinker/image/image.hpp"
#include "support/check.hpp"
#include "support/fixtures.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace meshtinker;
using gltf::Document;

namespace {

struct Baked {
    rebake::Report report;
    common::Diagnostics diagnostics;
    fs::path model;
    image::Image image;
};

// simplify --positions-only on fixture `name`, into `directory`.
fs::path positionsOnly(const std::string& name, double error, const fs::path& directory) {
    simplify::Options options;
    options.error = error;
    options.positions_only = true;
    common::Workspace workspace(directory, false);
    common::Outputs outputs;
    common::Diagnostics diagnostics;
    simplify::simplify(test::fixture(name.c_str()).model, directory, "low", options, workspace, outputs, diagnostics);
    outputs.commit();
    return directory / "low.gltf";
}

Baked bake(const fs::path& low, const std::string& source, const fs::path& directory, std::uint32_t size = 256,
           std::uint32_t padding = rebake::default_padding) {
    rebake::Options options;
    options.size = size;
    options.padding = padding;
    Baked result;
    common::Workspace workspace(directory, false);
    common::Outputs outputs;
    result.report = rebake::rebake(low, test::fixture(source.c_str()).model, directory, "baked", options, workspace,
                                   outputs, result.diagnostics);
    outputs.commit();
    result.model = directory / "baked.gltf";
    for (const gltf::WrittenFile& file : result.report.files) {
        if (fs::path(file.name).extension() == ".png") {
            std::ifstream in(directory / file.name, std::ios::binary);
            const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::string error;
            std::optional<image::Image> decoded = image::decode({bytes.data(), bytes.size()}, error);
            CHECK(decoded.has_value());
            if (decoded) {
                result.image = std::move(*decoded);
            }
        }
    }
    return result;
}

using Point = std::array<float, 3>;

// Calls `visit(position, normal of the face, colour)` at points spread over
// every triangle of the baked model, the colour read from the baked image at
// the point's new UV (nearest texel). Every node draws its mesh untransformed.
template <typename Visit>
void forEachPoint(const Baked& baked, Visit visit) {
    const Document document = Document::read(baked.model);
    const cgltf_data& data = document.data();
    const image::Image& image = baked.image;
    for (std::size_t m = 0; m < data.meshes_count; ++m) {
        for (std::size_t p = 0; p < data.meshes[m].primitives_count; ++p) {
            const cgltf_primitive& primitive = data.meshes[m].primitives[p];
            const cgltf_accessor* position = gltf::findAttribute(primitive, cgltf_attribute_type_position, 0);
            const cgltf_accessor* texcoord = gltf::findAttribute(primitive, cgltf_attribute_type_texcoord, 0);
            CHECK(texcoord != nullptr);
            if (texcoord == nullptr || image.width == 0) {
                return;
            }
            for (std::size_t t = 0; t + 2 < primitive.indices->count; t += 3) {
                std::array<Point, 3> corner{};
                std::array<std::array<float, 2>, 3> uv{};
                for (std::size_t k = 0; k < 3; ++k) {
                    const std::size_t v = cgltf_accessor_read_index(primitive.indices, t + k);
                    cgltf_accessor_read_float(position, v, corner[k].data(), 3);
                    cgltf_accessor_read_float(texcoord, v, uv[k].data(), 2);
                }
                const Point e1{corner[1][0] - corner[0][0], corner[1][1] - corner[0][1], corner[1][2] - corner[0][2]};
                const Point e2{corner[2][0] - corner[0][0], corner[2][1] - corner[0][1], corner[2][2] - corner[0][2]};
                const Point normal{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                   e1[0] * e2[1] - e1[1] * e2[0]};
                for (int i = 1; i < 6; ++i) {
                    for (int j = 1; i + j < 6; ++j) {
                        const float a = static_cast<float>(i) / 6;
                        const float b = static_cast<float>(j) / 6;
                        const float c = 1 - a - b;
                        Point point{};
                        for (std::size_t d = 0; d < 3; ++d) {
                            point[d] = c * corner[0][d] + a * corner[1][d] + b * corner[2][d];
                        }
                        const float u = c * uv[0][0] + a * uv[1][0] + b * uv[2][0];
                        const float v = c * uv[0][1] + a * uv[1][1] + b * uv[2][1];
                        const auto x = std::min(image.width - 1, static_cast<std::uint32_t>(u * static_cast<float>(image.width)));
                        const auto y = std::min(image.height - 1, static_cast<std::uint32_t>(v * static_cast<float>(image.height)));
                        const std::uint8_t* texel = &image.pixels[(std::size_t{y} * image.width + x) * 4];
                        visit(point, normal, std::array<int, 3>{texel[0], texel[1], texel[2]});
                    }
                }
            }
        }
    }
}

} // namespace

// Wherever xatlas puts the charts, a point of the low-poly surface gets the
// colour the source has at the same place: the terrain's colours encode
// position, across four primitives, materials and images.
TEST_CASE(baked_colour_follows_position) {
    const fs::path directory = test::workDirectory("rebake/terrain");
    const fs::path low = positionsOnly("bake-terrain", 0.003, directory);
    const Baked baked = bake(low, "bake-terrain", directory);
    CHECK_EQ(baked.report.source_primitives, std::uint64_t{4});
    CHECK_EQ(baked.report.source_images, std::uint64_t{4});
    CHECK(baked.report.target_faces < baked.report.source_faces / 4);
    CHECK_EQ(baked.report.samples_missed, std::uint64_t{0});
    CHECK(baked.report.samples_hit > baked.report.samples_total * 99 / 100);
    CHECK(baked.report.hit_max <= baked.report.max_distance);
    CHECK(std::max(baked.report.width, baked.report.height) <= 256);
    CHECK_EQ(baked.report.width % 4, std::uint32_t{0});
    std::size_t points = 0;
    std::size_t close = 0;
    forEachPoint(baked, [&](const Point& p, const Point&, const std::array<int, 3>& color) {
        const float x = p[0];
        const float z = p[2];
        // At the tiles' shared edges, a texel mixes two blues.
        const bool blue_known = std::abs(x - 1) > 0.06F && std::abs(z - 1) > 0.06F;
        const int tile = (x < 1 ? 0 : 1) + (z < 1 ? 0 : 2);
        const bool ok = std::abs(static_cast<float>(color[0]) - 255 * x / 2) <= 10 && std::abs(static_cast<float>(color[1]) - 255 * z / 2) <= 10 &&
                        (!blue_known || std::abs(color[2] - (60 + 60 * tile)) <= 10);
        ++points;
        close += ok ? 1U : 0U;
    });
    CHECK(points > 200);
    CHECK(close * 100 >= points * 98);
    if (close * 100 < points * 98) {
        std::fprintf(stderr, "  %zu of %zu points within tolerance\n", close, points);
    }
}

// Each side of a wall thinner than the ray distance bakes its own colour:
// rays cross both faces, and only the one facing the same way counts. The
// low-poly reaches past the wall's edge, where samples fall back or miss,
// and push-pull leaves no black texel.
TEST_CASE(thin_walls_keep_their_sides) {
    const fs::path directory = test::workDirectory("rebake/wall");
    const Baked baked = bake(test::fixture("bake-wall-low").model, "bake-wall", directory, 128);
    CHECK(baked.report.max_distance * baked.report.scene_size > 0.02);
    CHECK(baked.report.samples_missed > 0);
    std::size_t front = 0;
    std::size_t back = 0;
    std::size_t wrong = 0;
    forEachPoint(baked, [&](const Point& p, const Point& normal, const std::array<int, 3>& color) {
        if (p[0] < 0.05F || p[0] > 0.95F || p[1] < 0.05F || p[1] > 0.95F) {
            return;
        }
        const std::array<int, 3> expected = normal[2] > 0 ? std::array<int, 3>{200, 40, 40} : std::array<int, 3>{40, 40, 200};
        (normal[2] > 0 ? front : back) += 1;
        for (std::size_t c = 0; c < 3; ++c) {
            if (std::abs(color[c] - expected[c]) > 6) {
                ++wrong;
                break;
            }
        }
    });
    CHECK(front > 10);
    CHECK(back > 10);
    CHECK_EQ(wrong, std::size_t{0});
    std::size_t black = 0;
    for (std::size_t t = 0; t < baked.image.texels(); ++t) {
        black += baked.image.pixels[4 * t] == 0 && baked.image.pixels[4 * t + 1] == 0 && baked.image.pixels[4 * t + 2] == 0
                     ? 1U
                     : 0U;
    }
    CHECK_EQ(black, std::size_t{0});
}

// The output has one material with one base color texture on every
// primitive, and TEXCOORD_0, POSITION and NORMAL only.
TEST_CASE(output_has_one_material) {
    const fs::path directory = test::workDirectory("rebake/material");
    const Baked baked = bake(test::fixture("bake-wall-low").model, "bake-wall", directory, 64);
    const Document document = Document::read(baked.model);
    const cgltf_data& data = document.data();
    CHECK_EQ(data.materials_count, std::size_t{1});
    CHECK_EQ(data.images_count, std::size_t{1});
    CHECK(data.materials[0].pbr_metallic_roughness.base_color_texture.texture != nullptr);
    for (std::size_t p = 0; p < data.meshes[0].primitives_count; ++p) {
        const cgltf_primitive& primitive = data.meshes[0].primitives[p];
        CHECK(primitive.material == &data.materials[0]);
        CHECK_EQ(primitive.attributes_count, std::size_t{3});
    }
}

// Charts that don't fit --size with --padding around each are packed with
// less, and a warning says so, rather than failing.
TEST_CASE(padding_gives_way_to_size) {
    const fs::path directory = test::workDirectory("rebake/padding");
    const Baked baked = bake(test::fixture("bake-wall-low").model, "bake-wall", directory, 16, 8);
    CHECK(baked.report.padding < 8);
    CHECK(std::max(baked.report.width, baked.report.height) <= 16);
    CHECK(baked.diagnostics.toJson().dump().find("rebake-padding-reduced") != std::string::npos);
    const fs::path roomy = test::workDirectory("rebake/padding-roomy");
    const Baked kept = bake(test::fixture("bake-wall-low").model, "bake-wall", roomy, 64, 4);
    CHECK_EQ(kept.report.padding, std::uint32_t{4});
}

// The index made in chunks, on several threads, finds the same surface as the
// index made in one: the chunks change the clusters, never the answers.
TEST_CASE(chunked_index_answers_as_one) {
    const fs::path directory = test::workDirectory("rebake/chunks");
    common::Workspace workspace(directory, false);
    common::Diagnostics diagnostics;
    gltf::Document source = gltf::readNormalized(test::fixture("bake-terrain").model, {}, diagnostics);
    const gltf::MeshoptMemory memory(workspace);
    const rebake::Soup soup = rebake::readSoup(source, workspace, diagnostics, "left-out", false);
    const std::size_t triangles = soup.indices.size() / 3;
    const rebake::Bvh whole(soup, workspace, triangles);
    const rebake::Bvh chunked(soup, workspace, 200);
    CHECK(chunked.clusters() > 0);

    std::array<float, 3> low{1e30F, 1e30F, 1e30F};
    std::array<float, 3> high{-1e30F, -1e30F, -1e30F};
    for (std::size_t i = 0; i < soup.positions.size(); i += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            low[k] = std::min(low[k], soup.positions[i + k]);
            high[k] = std::max(high[k], soup.positions[i + k]);
        }
    }
    const float reach = 2 * std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]});
    std::size_t queries = 0;
    for (int i = 0; i <= 20; ++i) {
        for (int j = 0; j <= 20; ++j) {
            const float x = low[0] + (high[0] - low[0]) * static_cast<float>(i) / 20;
            const float z = low[2] + (high[2] - low[2]) * static_cast<float>(j) / 20;
            for (const float y : {low[1] - 0.1F * reach, 0.5F * (low[1] + high[1]), high[1] + 0.1F * reach}) {
                rebake::SurfacePoint a;
                rebake::SurfacePoint b;
                const bool found_a = whole.closest({x, y, z}, reach, {0, 0, 0}, a);
                const bool found_b = chunked.closest({x, y, z}, reach, {0, 0, 0}, b);
                CHECK_EQ(found_a, found_b);
                CHECK(std::fabs(a.distance - b.distance) <= 1e-6F * reach);
                ++queries;
            }
            const rebake::Vec3 down{0, -1, 0};
            const rebake::Vec3 up{0, 1, 0};
            rebake::SurfacePoint a;
            rebake::SurfacePoint b;
            const rebake::Vec3 above{x, high[1] + 1, z};
            const float length = high[1] - low[1] + 2;
            const bool hit_a = whole.ray(above, down, length, 0, up, a);
            const bool hit_b = chunked.ray(above, down, length, 0, up, b);
            CHECK_EQ(hit_a, hit_b);
            CHECK(std::fabs(a.distance - b.distance) <= 1e-6F * reach);
        }
    }
    CHECK(queries > 0);
}
