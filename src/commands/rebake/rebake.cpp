#include "rebake.hpp"

#include "bvh.hpp"
#include "parallel.hpp"
#include "soup.hpp"

#include "meshtinker/common/failure.hpp"
#include "meshtinker/common/large_array.hpp"
#include "meshtinker/common/format.hpp"
#include "meshtinker/common/log.hpp"
#include "meshtinker/gltf/edit.hpp"
#include "meshtinker/gltf/geometry.hpp"
#include "meshtinker/gltf/layout.hpp"
#include "meshtinker/gltf/meshopt_memory.hpp"
#include "meshtinker/gltf/primitive_data.hpp"
#include "meshtinker/image/image.hpp"
#include "meshtinker/mesh/normals.hpp"

#include <xatlas.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace meshtinker::rebake {

namespace fs = std::filesystem;
using Json = gltf::Json;

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();
constexpr int repeat = 10497;
constexpr int mirrored_repeat = 33648;

double secondsSince(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float length(const Vec3& a) { return std::sqrt(dot(a, a)); }

Vec3 at(const common::LargeArray<float>& values, std::uint32_t v) {
    const float* p = &values[3 * std::size_t{v}];
    return {p[0], p[1], p[2]};
}

// sRGB transfer, both ways.
float toLinear(float c) { return c <= 0.04045F ? c / 12.92F : std::pow((c + 0.055F) / 1.055F, 2.4F); }
float toSrgb(float c) {
    c = std::clamp(c, 0.0F, 1.0F);
    return c <= 0.0031308F ? c * 12.92F : 1.055F * std::pow(c, 1 / 2.4F) - 0.055F;
}

// lround(toSrgb(c) * 255) without std::pow, which made building a source
// image's mips four times slower than decoding it. `starts` holds the least
// value of each byte above 0, found once by bisection over the floats in
// [0, 1], where toSrgb increases; `buckets` the byte at each multiple of
// 1/4096. Two starts are at least 1 / (255 * 12.92) = 3.0e-4 apart, more
// than a bucket, so a value is at most one start past its bucket's byte.
// Every float gives the same byte both ways.
std::uint8_t srgbByte(float c) {
    constexpr std::size_t bucket_count = 4096;
    struct Tables {
        std::array<float, 256> starts{};
        std::array<std::uint8_t, bucket_count + 1> buckets{};
    };
    static const Tables tables = [] {
        const auto byteOf = [](std::uint32_t bits) {
            float value = 0;
            std::memcpy(&value, &bits, sizeof value);
            return std::lround(toSrgb(value) * 255.0F);
        };
        Tables result;
        for (std::size_t k = 1; k < 256; ++k) {
            std::uint32_t low = 0;
            std::uint32_t high = 0x3f800000; // 1.0F, whose byte is 255
            while (low < high) {
                const std::uint32_t middle = low + (high - low) / 2;
                if (byteOf(middle) >= static_cast<long>(k)) {
                    high = middle;
                } else {
                    low = middle + 1;
                }
            }
            std::memcpy(&result.starts[k - 1], &low, sizeof low);
        }
        result.starts[255] = 2; // past 1, for byte 255
        for (std::size_t b = 0; b <= bucket_count; ++b) {
            result.buckets[b] = static_cast<std::uint8_t>(
                std::lround(toSrgb(static_cast<float>(b) / static_cast<float>(bucket_count)) * 255.0F));
        }
        return result;
    }();
    c = std::clamp(c, 0.0F, 1.0F);
    // Exact: scaling by a power of two only changes the exponent.
    const std::uint8_t byte = tables.buckets[static_cast<std::size_t>(c * static_cast<float>(bucket_count))];
    return static_cast<std::uint8_t>(byte + (c >= tables.starts[byte] ? 1 : 0));
}

const std::array<float, 256>& linearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> result{};
        for (std::size_t i = 0; i < 256; ++i) {
            result[i] = toLinear(static_cast<float>(i) / 255.0F);
        }
        return result;
    }();
    return table;
}

// How a source primitive's base color is found.
struct Shade {
    // Among the source document's images, or none.
    std::uint32_t image = none;
    // The TEXCOORD set, among the primitive's attributes, or -1.
    int texcoord = -1;
    int wrap_s = repeat;
    int wrap_t = repeat;
    std::array<float, 4> factor{1, 1, 1, 1};
    // COLOR_0 among the primitive's attributes, or -1.
    int color = -1;
    // The material, or -1 for the default one.
    int material = -1;
};

int attributeIndex(const gltf::TriangleData& data, const std::string& name) {
    for (std::size_t a = 0; a < data.attributes.size(); ++a) {
        if (data.attributes[a].name == name) {
            return static_cast<int>(a);
        }
    }
    return -1;
}

// A decoded image and its mips, 8-bit sRGB RGBA, for trilinear reads in
// linear light.
struct Pyramid {
    std::vector<image::Image> levels;

    explicit Pyramid(image::Image base) {
        levels.push_back(std::move(base));
        const std::array<float, 256>& linear = linearTable();
        while (levels.back().width > 1 || levels.back().height > 1) {
            const image::Image& fine = levels.back();
            image::Image coarse;
            coarse.width = std::max(1U, fine.width / 2);
            coarse.height = std::max(1U, fine.height / 2);
            coarse.pixels.resize(coarse.texels() * 4);
            parallelFor(coarse.height, [&](std::size_t first_row, std::size_t end_row) {
                for (auto y = static_cast<std::uint32_t>(first_row); y < end_row; ++y) {
                    for (std::uint32_t x = 0; x < coarse.width; ++x) {
                        float sum[4] = {0, 0, 0, 0};
                        for (std::uint32_t j = 0; j < 2; ++j) {
                            for (std::uint32_t i = 0; i < 2; ++i) {
                                const std::uint32_t fx = std::min(fine.width - 1, 2 * x + i);
                                const std::uint32_t fy = std::min(fine.height - 1, 2 * y + j);
                                const std::uint8_t* p = &fine.pixels[(std::size_t{fy} * fine.width + fx) * 4];
                                for (std::size_t c = 0; c < 3; ++c) {
                                    sum[c] += linear[p[c]];
                                }
                                sum[3] += static_cast<float>(p[3]) / 255.0F;
                            }
                        }
                        std::uint8_t* out = &coarse.pixels[(std::size_t{y} * coarse.width + x) * 4];
                        for (std::size_t c = 0; c < 3; ++c) {
                            out[c] = srgbByte(sum[c] / 4);
                        }
                        out[3] = static_cast<std::uint8_t>(std::lround(sum[3] / 4 * 255.0F));
                    }
                }
            });
            levels.push_back(std::move(coarse));
        }
    }

    static float wrap(float t, int mode) {
        if (mode == repeat) {
            return t - std::floor(t);
        }
        if (mode == mirrored_repeat) {
            const float period = t - 2 * std::floor(t / 2);
            return period > 1 ? 2 - period : period;
        }
        return std::clamp(t, 0.0F, 1.0F);
    }

    std::array<float, 4> bilinear(std::size_t level, float u, float v, int wrap_s, int wrap_t) const {
        const image::Image& image = levels[level];
        const float x = wrap(u, wrap_s) * static_cast<float>(image.width) - 0.5F;
        const float y = wrap(v, wrap_t) * static_cast<float>(image.height) - 0.5F;
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const float ax = x - fx;
        const float ay = y - fy;
        const auto texel = [&](float px, float py) {
            const auto w = static_cast<std::int64_t>(image.width);
            const auto h = static_cast<std::int64_t>(image.height);
            auto ix = static_cast<std::int64_t>(px);
            auto iy = static_cast<std::int64_t>(py);
            ix = wrap_s == repeat ? ((ix % w) + w) % w : std::clamp<std::int64_t>(ix, 0, w - 1);
            iy = wrap_t == repeat ? ((iy % h) + h) % h : std::clamp<std::int64_t>(iy, 0, h - 1);
            return &image.pixels[static_cast<std::size_t>(iy * w + ix) * 4];
        };
        const std::uint8_t* p[4] = {texel(fx, fy), texel(fx + 1, fy), texel(fx, fy + 1), texel(fx + 1, fy + 1)};
        const float weight[4] = {(1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay};
        const std::array<float, 256>& linear = linearTable();
        std::array<float, 4> result{0, 0, 0, 0};
        for (std::size_t k = 0; k < 4; ++k) {
            for (std::size_t c = 0; c < 3; ++c) {
                result[c] += weight[k] * linear[p[k][c]];
            }
            result[3] += weight[k] * static_cast<float>(p[k][3]) / 255.0F;
        }
        return result;
    }

    // `footprint`: the sample's spacing in the image's UV units.
    std::array<float, 4> sample(float u, float v, float footprint, int wrap_s, int wrap_t) const {
        const image::Image& base = levels.front();
        const float texels = footprint * static_cast<float>(std::max(base.width, base.height));
        const float lod = std::clamp(std::log2(std::max(texels, 1.0F)), 0.0F, static_cast<float>(levels.size() - 1));
        const auto low = static_cast<std::size_t>(lod);
        const std::size_t high = std::min(low + 1, levels.size() - 1);
        const float t = lod - static_cast<float>(low);
        std::array<float, 4> a = bilinear(low, u, v, wrap_s, wrap_t);
        if (t > 0 && high != low) {
            const std::array<float, 4> b = bilinear(high, u, v, wrap_s, wrap_t);
            for (std::size_t c = 0; c < 4; ++c) {
                a[c] += t * (b[c] - a[c]);
            }
        }
        return a;
    }
};

// What a sample found on the source: the triangle's corners and barycentric
// weights, and the sample's spacing on the low-poly surface, from which the
// colour pass picks a mip level. corners[0] is `none` for a miss.
struct SampleHit {
    std::array<std::uint32_t, 3> corners{none, none, none};
    float u = 0;
    float v = 0;
    float spacing = 0;
};

struct XatlasDeleter {
    void operator()(xatlas::Atlas* atlas) const { xatlas::Destroy(atlas); }
};

std::uint32_t roundUp4(std::uint32_t value) { return (value + 3U) / 4U * 4U; }

} // namespace

Report rebake(const fs::path& input, const fs::path& source_path, const fs::path& directory, const std::string& stem,
              const Options& options, common::Workspace& workspace, common::Outputs& outputs,
              common::Diagnostics& diagnostics) {
    const Clock::time_point start = Clock::now();
    Report report;
    gltf::Document document = gltf::readNormalized(input, options.read, diagnostics);
    gltf::Layout layout = gltf::normalizedLayout(document, gltf::selectScene(document), diagnostics);
    gltf::Document source = gltf::readNormalized(source_path, options.read, diagnostics);
    const gltf::MeshoptMemory meshopt_memory(workspace);

    Soup target = readSoup(document, workspace, diagnostics, "rebake-target-left-out", true);
    if (target.placements.empty()) {
        throw common::rejected("no-surface", "the input has no triangles to bake onto");
    }
    const Soup origin = readSoup(source, workspace, diagnostics, "rebake-source-left-out", false);
    if (origin.placements.empty()) {
        throw common::rejected("no-source-surface", "the source has no triangles to bake from");
    }
    report.source_primitives = origin.primitives.size();
    report.source_faces = origin.indices.size() / 3;
    report.target_primitives = target.placements.size();
    report.target_faces = target.indices.size() / 3;
    for (const Placement& placement : target.placements) {
        report.vertices_before += target.primitives[placement.primitive].data.vertex_count;
    }

    // How each source primitive is coloured.
    const cgltf_data& source_data = source.data();
    std::vector<Shade> shades(origin.primitives.size());
    std::vector<double> material_area(source_data.materials_count + 1, 0);
    bool alpha = false;
    for (std::size_t p = 0; p < origin.primitives.size(); ++p) {
        const Soup::Primitive& primitive = origin.primitives[p];
        const cgltf_primitive& gltf_primitive = source_data.meshes[primitive.mesh].primitives[primitive.index];
        Shade& shade = shades[p];
        shade.color = attributeIndex(primitive.data, "COLOR_0");
        const cgltf_material* material = gltf_primitive.material;
        if (material == nullptr) {
            continue;
        }
        shade.material = static_cast<int>(material - source_data.materials);
        alpha = alpha || material->alpha_mode != cgltf_alpha_mode_opaque;
        if (material->has_pbr_metallic_roughness == 0) {
            continue;
        }
        const cgltf_pbr_metallic_roughness& pbr = material->pbr_metallic_roughness;
        for (std::size_t c = 0; c < 4; ++c) {
            shade.factor[c] = pbr.base_color_factor[c];
        }
        const cgltf_texture* texture = pbr.base_color_texture.texture;
        if (texture == nullptr) {
            continue;
        }
        if (texture->image == nullptr) {
            diagnostics.warn("rebake-texture-unreadable", "Base color textures without a core image were left out",
                             "material " + std::to_string(shade.material));
            continue;
        }
        if (pbr.base_color_texture.has_transform != 0) {
            diagnostics.warn("rebake-texture-transform-ignored",
                             "KHR_texture_transform on base color textures was ignored",
                             "material " + std::to_string(shade.material));
        }
        shade.texcoord = attributeIndex(primitive.data, "TEXCOORD_" + std::to_string(pbr.base_color_texture.texcoord));
        if (shade.texcoord < 0) {
            continue;
        }
        shade.image = static_cast<std::uint32_t>(texture->image - source_data.images);
        if (texture->sampler != nullptr) {
            shade.wrap_s = texture->sampler->wrap_s;
            shade.wrap_t = texture->sampler->wrap_t;
        }
        const auto slots = {&material->normal_texture, &material->occlusion_texture, &material->emissive_texture,
                            &pbr.metallic_roughness_texture};
        for (const cgltf_texture_view* view : slots) {
            if (view->texture != nullptr) {
                diagnostics.warn("rebake-slot-dropped",
                                 "Normal, occlusion, emissive and metallic-roughness textures aren't baked",
                                 "material " + std::to_string(shade.material));
                break;
            }
        }
    }
    {
        std::vector<bool> counted(source_data.images_count, false);
        for (const Shade& shade : shades) {
            if (shade.image != none && !counted[shade.image]) {
                counted[shade.image] = true;
                ++report.source_images;
            }
        }
    }
    // Each material's share of the source's area, to pick the output's.
    for (const Placement& placement : origin.placements) {
        const gltf::TriangleData& data = origin.primitives[placement.primitive].data;
        const int material = shades[placement.primitive].material;
        double area = 0;
        const auto first = static_cast<std::size_t>(placement.first_corner);
        for (std::size_t t = 0; t < data.indices.size(); t += 3) {
            const Vec3 a = at(origin.positions, origin.indices[first + t]);
            area += length(cross(sub(at(origin.positions, origin.indices[first + t + 1]), a),
                                 sub(at(origin.positions, origin.indices[first + t + 2]), a)));
        }
        material_area[material < 0 ? 0 : static_cast<std::size_t>(material) + 1] += area;
    }

    const Bvh bvh(origin, workspace);
    const double extent = std::max(origin.extent(), target.extent());
    report.scene_size = extent;
    common::logger().info("Indexed " + std::to_string(report.source_faces) + " source faces in " +
                          std::to_string(bvh.clusters()) + " clusters, " +
                          common::formatDuration(secondsSince(start)));

    // Ray directions: smooth normals without creases, in world space.
    const common::LargeArray<float> normals = mesh::smoothNormals(
        target.positions.data(), target.vertexCount(), target.indices.data(), target.indices.size(), workspace);

    // D: twice the 99th percentile of the distance from points spread over
    // the low-poly surface to the source (docs/rebake.md).
    float reach = 0;
    {
        const std::size_t triangles = target.indices.size() / 3;
        const std::size_t step = std::max<std::size_t>(1, triangles / 20000);
        std::vector<std::size_t> picked;
        for (std::size_t t = 0; t < triangles; t += step) {
            picked.push_back(t);
        }
        std::vector<float> distances(picked.size(), 0);
        const auto search = static_cast<float>(extent);
        parallelFor(picked.size(), [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                const std::size_t t = picked[i];
                Vec3 centre{0, 0, 0};
                for (std::size_t k = 0; k < 3; ++k) {
                    const Vec3 p = at(target.positions, target.indices[3 * t + k]);
                    for (std::size_t c = 0; c < 3; ++c) {
                        centre[c] += p[c] / 3;
                    }
                }
                SurfacePoint point;
                distances[i] = bvh.closest(centre, search, {0, 0, 0}, point) ? point.distance : search;
            }
        });
        const std::size_t p99 = (distances.size() - 1) * 99 / 100;
        std::nth_element(distances.begin(), distances.begin() + static_cast<std::ptrdiff_t>(p99), distances.end());
        reach = std::max(2 * distances[p99], static_cast<float>(1e-5 * extent));
    }
    report.max_distance = extent > 0 ? reach / extent : 0;

    // The atlas: xatlas's charts on the low-poly surface, one mesh per
    // placement, packed to fit `size` (docs/rebake.md#1-the-new-atlas).
    std::unique_ptr<xatlas::Atlas, XatlasDeleter> atlas(xatlas::Create());
    for (const Placement& placement : target.placements) {
        const gltf::TriangleData& data = target.primitives[placement.primitive].data;
        xatlas::MeshDecl decl;
        decl.vertexPositionData = &target.positions[3 * std::size_t{placement.first_vertex}];
        decl.vertexCount = static_cast<std::uint32_t>(data.vertex_count);
        decl.vertexPositionStride = 3 * sizeof(float);
        decl.indexData = data.indices.data();
        decl.indexCount = static_cast<std::uint32_t>(data.indices.size());
        decl.indexFormat = xatlas::IndexFormat::UInt32;
        if (xatlas::AddMesh(atlas.get(), decl, static_cast<std::uint32_t>(target.placements.size())) !=
            xatlas::AddMeshError::Success) {
            throw common::rejected("atlas-failed", "xatlas couldn't read the input's triangles");
        }
    }
    xatlas::ChartOptions chart_options;
    xatlas::PackOptions pack_options;
    pack_options.padding = options.padding;
    pack_options.bilinear = true;
    xatlas::Generate(atlas.get(), chart_options, pack_options);
    // Packs at the scale that makes the atlas's longest side `size`, or just
    // under: xatlas estimates the scale from the charts' area, so it's
    // corrected from the side it gets.
    const auto fit = [&]() {
        for (int attempt = 0; attempt < 8 && atlas->width > 0; ++attempt) {
            const std::uint32_t side = std::max(atlas->width, atlas->height);
            if (attempt > 0 && side <= options.size && side * 100 >= options.size * 97) {
                break;
            }
            pack_options.texelsPerUnit = atlas->texelsPerUnit * static_cast<float>(options.size) /
                                         static_cast<float>(side) * (attempt == 0 ? 1.0F : 0.99F);
            xatlas::PackCharts(atlas.get(), pack_options);
        }
        return atlas->width > 0 && std::max(atlas->width, atlas->height) <= options.size;
    };
    // Each chart takes at least a texel and its padding whatever the scale:
    // too many charts for `size` don't fit with it. The padding then
    // halves, down to none.
    bool fits = fit();
    while (!fits && pack_options.padding > 0) {
        pack_options.padding /= 2;
        pack_options.texelsPerUnit = 0;
        xatlas::PackCharts(atlas.get(), pack_options);
        fits = fit();
    }
    if (!fits) {
        throw common::rejected("atlas-failed", "xatlas couldn't pack the input's " + std::to_string(atlas->chartCount) +
                                                   " charts into " + std::to_string(options.size) +
                                                   " texels, even without padding");
    }
    report.padding = pack_options.padding;
    if (pack_options.padding < options.padding) {
        diagnostics.warn("rebake-padding-reduced",
                         "The charts fit the atlas only with less padding than --padding: its mipmaps mix neighbouring charts sooner",
                         std::to_string(atlas->chartCount) + " charts, padding " + std::to_string(pack_options.padding));
    }
    const std::uint32_t width = roundUp4(atlas->width);
    const std::uint32_t height = roundUp4(atlas->height);
    report.width = width;
    report.height = height;
    report.charts = atlas->chartCount;
    const std::size_t texel_count = std::size_t{width} * height;
    report.texels_total = texel_count;

    // Every output triangle by a global number, through the meshes' offsets.
    std::vector<std::uint32_t> first_triangle(atlas->meshCount + 1, 0);
    for (std::uint32_t m = 0; m < atlas->meshCount; ++m) {
        first_triangle[m + 1] = first_triangle[m] + atlas->meshes[m].indexCount / 3;
    }
    const auto uvOf = [&](std::uint32_t m, std::uint32_t corner) {
        const xatlas::Vertex& vertex = atlas->meshes[m].vertexArray[atlas->meshes[m].indexArray[corner]];
        return std::array<float, 2>{vertex.uv[0], vertex.uv[1]};
    };
    // Each texel's triangle: the one whose interior holds its centre, else
    // the nearest within the texel's half diagonal, so that a chart's edge
    // texels hold its colour (bilinear filtering reads them).
    common::LargeArray<std::uint32_t> owner(workspace, texel_count);
    std::fill(owner.begin(), owner.end(), none);
    common::LargeArray<float> owner_distance(workspace, texel_count);
    std::fill(owner_distance.begin(), owner_distance.end(), 1e30F);
    for (int pass = 0; pass < 2; ++pass) {
        for (std::uint32_t m = 0; m < atlas->meshCount; ++m) {
            for (std::uint32_t t = 0; t < atlas->meshes[m].indexCount / 3; ++t) {
                const std::array<float, 2> a = uvOf(m, 3 * t);
                const std::array<float, 2> b = uvOf(m, 3 * t + 1);
                const std::array<float, 2> c = uvOf(m, 3 * t + 2);
                const float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
                if (area == 0) {
                    continue;
                }
                const float grow = pass == 0 ? 0.0F : 1.0F;
                const auto x0 = static_cast<std::int64_t>(std::floor(std::min({a[0], b[0], c[0]}) - grow));
                const auto x1 = static_cast<std::int64_t>(std::ceil(std::max({a[0], b[0], c[0]}) + grow));
                const auto y0 = static_cast<std::int64_t>(std::floor(std::min({a[1], b[1], c[1]}) - grow));
                const auto y1 = static_cast<std::int64_t>(std::ceil(std::max({a[1], b[1], c[1]}) + grow));
                for (std::int64_t y = std::max<std::int64_t>(0, y0); y <= std::min<std::int64_t>(height - 1, y1); ++y) {
                    for (std::int64_t x = std::max<std::int64_t>(0, x0); x <= std::min<std::int64_t>(width - 1, x1);
                         ++x) {
                        const auto texel = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                        const float px = static_cast<float>(x) + 0.5F;
                        const float py = static_cast<float>(y) + 0.5F;
                        const float w0 = ((b[0] - px) * (c[1] - py) - (b[1] - py) * (c[0] - px)) / area;
                        const float w1 = ((c[0] - px) * (a[1] - py) - (c[1] - py) * (a[0] - px)) / area;
                        const float w2 = 1 - w0 - w1;
                        if (pass == 0) {
                            if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
                                owner[texel] = first_triangle[m] + t;
                                owner_distance[texel] = 0;
                            }
                            continue;
                        }
                        if (owner_distance[texel] == 0) {
                            continue;
                        }
                        // Distance from the centre to the triangle's edges.
                        float best = 1e30F;
                        const std::array<std::array<float, 2>, 3> corner{a, b, c};
                        for (std::size_t e = 0; e < 3; ++e) {
                            const std::array<float, 2>& p = corner[e];
                            const std::array<float, 2>& q = corner[(e + 1) % 3];
                            const float dx = q[0] - p[0];
                            const float dy = q[1] - p[1];
                            const float l2 = dx * dx + dy * dy;
                            const float s = l2 > 0 ? std::clamp(((px - p[0]) * dx + (py - p[1]) * dy) / l2, 0.0F, 1.0F) : 0;
                            const float ex = p[0] + s * dx - px;
                            const float ey = p[1] + s * dy - py;
                            best = std::min(best, std::sqrt(ex * ex + ey * ey));
                        }
                        if (best <= 0.75F && best < owner_distance[texel]) {
                            owner[texel] = first_triangle[m] + t;
                            owner_distance[texel] = best;
                        }
                    }
                }
            }
        }
    }
    owner_distance = common::LargeArray<float>();
    std::vector<std::uint32_t> mesh_of(first_triangle.back());
    for (std::uint32_t m = 0; m < atlas->meshCount; ++m) {
        std::fill(mesh_of.begin() + first_triangle[m], mesh_of.begin() + first_triangle[m + 1], m);
    }
    std::size_t covered_count = 0;
    std::size_t interior = 0;
    for (std::size_t texel = 0; texel < texel_count; ++texel) {
        covered_count += owner[texel] != none ? 1U : 0U;
    }
    common::LargeArray<std::uint32_t> covered(workspace, covered_count);
    for (std::size_t texel = 0; texel < texel_count; ++texel) {
        if (owner[texel] != none) {
            covered[interior++] = static_cast<std::uint32_t>(texel);
        }
    }
    report.texels_covered = covered_count;
    report.occupancy = texel_count > 0 ? static_cast<double>(covered_count) / static_cast<double>(texel_count) : 0;

    // 1. Hits: every sample's point on the source, with no image decoded.
    const std::uint32_t s = std::max<std::uint32_t>(1, options.samples);
    const std::size_t per_texel = std::size_t{s} * s;
    const std::size_t sample_count = covered_count * per_texel;
    report.samples_total = sample_count;
    common::LargeArray<SampleHit> hits(workspace, sample_count);
    common::LargeArray<float> distances(workspace, sample_count);
    std::atomic<std::uint64_t> hit_count{0};
    std::atomic<std::uint64_t> fallback_count{0};
    parallelFor(covered_count, [&](std::size_t begin, std::size_t end) {
        std::uint64_t hit_local = 0;
        std::uint64_t fallback_local = 0;
        for (std::size_t i = begin; i < end; ++i) {
            const std::uint32_t texel = covered[i];
            const std::uint32_t triangle = owner[texel];
            const std::uint32_t m = mesh_of[triangle];
            const std::uint32_t t = triangle - first_triangle[m];
            const xatlas::Mesh& output = atlas->meshes[m];
            const Placement& placement = target.placements[m];
            std::array<std::array<float, 2>, 3> uv{};
            std::array<std::uint32_t, 3> vertex{};
            for (std::size_t k = 0; k < 3; ++k) {
                const xatlas::Vertex& v = output.vertexArray[output.indexArray[3 * std::size_t{t} + k]];
                uv[k] = {v.uv[0], v.uv[1]};
                vertex[k] = placement.first_vertex + v.xref;
            }
            const std::array<Vec3, 3> p{at(target.positions, vertex[0]), at(target.positions, vertex[1]),
                                        at(target.positions, vertex[2])};
            const std::array<Vec3, 3> n{at(normals, vertex[0]), at(normals, vertex[1]), at(normals, vertex[2])};
            const float area = (uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[1][1] - uv[0][1]) * (uv[2][0] - uv[0][0]);
            const float world_area = length(cross(sub(p[1], p[0]), sub(p[2], p[0])));
            // The world size of one sample's share of a texel.
            const float spacing = std::sqrt(world_area / std::max(std::abs(area), 1e-12F)) / static_cast<float>(s);
            const float x = static_cast<float>(texel % width);
            const float y = static_cast<float>(texel / width); // NOLINT(bugprone-integer-division): the row
            for (std::uint32_t j = 0; j < s; ++j) {
                for (std::uint32_t k = 0; k < s; ++k) {
                    const float px = x + (static_cast<float>(k) + 0.5F) / static_cast<float>(s);
                    const float py = y + (static_cast<float>(j) + 0.5F) / static_cast<float>(s);
                    std::array<float, 3> w{};
                    w[0] = ((uv[1][0] - px) * (uv[2][1] - py) - (uv[1][1] - py) * (uv[2][0] - px)) / area;
                    w[1] = ((uv[2][0] - px) * (uv[0][1] - py) - (uv[2][1] - py) * (uv[0][0] - px)) / area;
                    w[2] = 1 - w[0] - w[1];
                    // Points outside the triangle, at a chart's edge, are
                    // brought onto it.
                    float sum = 0;
                    for (float& value : w) {
                        value = std::max(value, 0.0F);
                        sum += value;
                    }
                    for (float& value : w) {
                        value /= sum;
                    }
                    Vec3 point{0, 0, 0};
                    Vec3 normal{0, 0, 0};
                    for (std::size_t c = 0; c < 3; ++c) {
                        for (std::size_t d = 0; d < 3; ++d) {
                            point[d] += w[c] * p[c][d];
                            normal[d] += w[c] * n[c][d];
                        }
                    }
                    const float l = length(normal);
                    if (l > 0) {
                        for (float& value : normal) {
                            value /= l;
                        }
                    }
                    const std::size_t index = i * per_texel + std::size_t{j} * s + k;
                    SampleHit& hit = hits[index];
                    hit = SampleHit();
                    hit.spacing = spacing;
                    distances[index] = -1;
                    SurfacePoint found;
                    const Vec3 from{point[0] + reach * normal[0], point[1] + reach * normal[1],
                                    point[2] + reach * normal[2]};
                    if (l > 0 && bvh.ray(from, {-normal[0], -normal[1], -normal[2]}, 2 * reach, reach, normal, found)) {
                        ++hit_local;
                        distances[index] = std::abs(found.distance - reach);
                    } else if (bvh.closest(point, reach, l > 0 ? normal : Vec3{0, 0, 0}, found)) {
                        ++fallback_local;
                        distances[index] = found.distance;
                    } else {
                        continue;
                    }
                    hit.corners = found.vertices;
                    hit.u = found.u;
                    hit.v = found.v;
                }
            }
        }
        hit_count += hit_local;
        fallback_count += fallback_local;
    });
    report.samples_hit = hit_count;
    report.samples_fallback = fallback_count;
    report.samples_missed = sample_count - report.samples_hit - report.samples_fallback;
    {
        std::vector<float> found;
        double sum = 0;
        for (std::size_t i = 0; i < sample_count; ++i) {
            if (distances[i] >= 0) {
                found.push_back(distances[i]);
                sum += distances[i];
            }
        }
        if (!found.empty() && extent > 0) {
            report.hit_mean = sum / static_cast<double>(found.size()) / extent;
            const std::size_t p95 = (found.size() - 1) * 95 / 100;
            std::nth_element(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(p95), found.end());
            report.hit_p95 = found[p95] / extent;
            report.hit_max = *std::max_element(found.begin(), found.end()) / extent;
        }
    }
    distances = common::LargeArray<float>();
    common::logger().info("Cast " + std::to_string(sample_count) + " samples: " + std::to_string(report.samples_hit) +
                          " hit, " + std::to_string(report.samples_fallback) + " fell back, " +
                          std::to_string(report.samples_missed) + " missed, " +
                          common::formatDuration(secondsSince(start)));

    // 2. Colours: each source image decoded once, for the samples that need
    // it, in linear light.
    common::LargeArray<std::array<float, 4>> colors(workspace, sample_count);
    {
        // Samples by image: the last bucket holds those without one.
        const std::size_t buckets = source_data.images_count + 1;
        std::vector<std::uint64_t> starts(buckets + 1, 0);
        const auto bucketOf = [&](const SampleHit& hit) {
            const Shade& shade = shades[origin.placements[origin.placementOf(hit.corners[0])].primitive];
            return shade.image == none ? buckets - 1 : std::size_t{shade.image};
        };
        for (std::size_t i = 0; i < sample_count; ++i) {
            if (hits[i].corners[0] != none) {
                ++starts[bucketOf(hits[i]) + 1];
            }
        }
        for (std::size_t b = 0; b < buckets; ++b) {
            starts[b + 1] += starts[b];
        }
        common::LargeArray<std::uint32_t> order(workspace, static_cast<std::size_t>(starts[buckets]));
        {
            std::vector<std::uint64_t> next(starts.begin(), starts.end() - 1);
            for (std::size_t i = 0; i < sample_count; ++i) {
                if (hits[i].corners[0] != none) {
                    order[static_cast<std::size_t>(next[bucketOf(hits[i])]++)] = static_cast<std::uint32_t>(i);
                }
            }
        }
        // Decoding an image runs on one thread, and sampling it, which takes
        // much less time, on all: two images are decoded at once, each with
        // its mips, and the next one starts when the samples of one have been
        // read, so that two are held at most (docs/rebake.md#3-sampling-the-sources-images-two-at-a-time).
        constexpr std::size_t decoded_at_once = 2;
        struct Loaded {
            std::unique_ptr<Pyramid> pyramid;
            std::string error;
            double seconds = 0;
        };
        const auto load = [&source](std::size_t b) {
            Loaded loaded;
            const Clock::time_point image_start = Clock::now();
            std::optional<image::Image> decoded = image::decode(source.image(b).bytes, loaded.error);
            if (decoded) {
                loaded.pyramid = std::make_unique<Pyramid>(std::move(*decoded));
            }
            loaded.seconds = secondsSince(image_start);
            return loaded;
        };
        std::vector<std::size_t> sampled_images;
        for (std::size_t b = 0; b + 1 < buckets; ++b) {
            if (starts[b + 1] > starts[b]) {
                sampled_images.push_back(b);
            }
        }
        std::deque<std::future<Loaded>> decoding;
        std::size_t next_decoded = 0;
        while (next_decoded < sampled_images.size() && decoding.size() < decoded_at_once) {
            decoding.push_back(std::async(std::launch::async, load, sampled_images[next_decoded++]));
        }
        for (std::size_t b = 0; b < buckets; ++b) {
            const auto first = static_cast<std::size_t>(starts[b]);
            const auto count = static_cast<std::size_t>(starts[b + 1] - starts[b]);
            if (count == 0) {
                continue;
            }
            std::unique_ptr<Pyramid> pyramid;
            if (b + 1 < buckets) {
                Loaded loaded = decoding.front().get();
                decoding.pop_front();
                pyramid = std::move(loaded.pyramid);
                if (pyramid) {
                    common::logger().info("Decoded image " + std::to_string(b) + " (" +
                                          std::to_string(pyramid->levels.front().width) + "x" +
                                          std::to_string(pyramid->levels.front().height) + ") in " +
                                          common::formatDuration(loaded.seconds) + ", for " + std::to_string(count) +
                                          " samples");
                } else {
                    diagnostics.warn("rebake-image-unreadable",
                                     "Source images that can't be decoded were baked as their material's factor",
                                     "image " + std::to_string(b) + ": " + loaded.error);
                }
            }
            parallelFor(count, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) {
                    const std::uint32_t index = order[first + i];
                    const SampleHit& hit = hits[index];
                    const Placement& placement = origin.placements[origin.placementOf(hit.corners[0])];
                    const gltf::TriangleData& data = origin.primitives[placement.primitive].data;
                    const Shade& shade = shades[placement.primitive];
                    const std::array<float, 3> w{1 - hit.u - hit.v, hit.u, hit.v};
                    std::array<std::uint32_t, 3> local{};
                    for (std::size_t k = 0; k < 3; ++k) {
                        local[k] = hit.corners[k] - placement.first_vertex;
                    }
                    std::array<float, 4> color = shade.factor;
                    if (pyramid && shade.texcoord >= 0) {
                        const common::LargeArray<float>& uv =
                            data.attributes[static_cast<std::size_t>(shade.texcoord)].values;
                        float u = 0;
                        float v = 0;
                        for (std::size_t k = 0; k < 3; ++k) {
                            u += w[k] * uv[2 * std::size_t{local[k]}];
                            v += w[k] * uv[2 * std::size_t{local[k]} + 1];
                        }
                        // The sample's spacing in the image's UV units, from
                        // the source triangle's UV and world areas.
                        const float uv_area = std::abs(
                            (uv[2 * std::size_t{local[1]}] - uv[2 * std::size_t{local[0]}]) *
                                (uv[2 * std::size_t{local[2]} + 1] - uv[2 * std::size_t{local[0]} + 1]) -
                            (uv[2 * std::size_t{local[1]} + 1] - uv[2 * std::size_t{local[0]} + 1]) *
                                (uv[2 * std::size_t{local[2]}] - uv[2 * std::size_t{local[0]}]));
                        const Vec3 a = at(origin.positions, hit.corners[0]);
                        const float world_area = length(cross(sub(at(origin.positions, hit.corners[1]), a),
                                                              sub(at(origin.positions, hit.corners[2]), a)));
                        const float footprint =
                            world_area > 0 ? hit.spacing * std::sqrt(uv_area / world_area) : 0.0F;
                        const std::array<float, 4> texel = pyramid->sample(u, v, footprint, shade.wrap_s, shade.wrap_t);
                        for (std::size_t c = 0; c < 4; ++c) {
                            color[c] *= texel[c];
                        }
                    }
                    if (shade.color >= 0) {
                        const gltf::AttributeData& attribute = data.attributes[static_cast<std::size_t>(shade.color)];
                        for (std::size_t c = 0; c < attribute.components && c < 4; ++c) {
                            float value = 0;
                            for (std::size_t k = 0; k < 3; ++k) {
                                value += w[k] * attribute.values[attribute.components * local[k] + c];
                            }
                            color[c] *= value;
                        }
                    }
                    colors[index] = color;
                }
            });
            if (b + 1 < buckets) {
                pyramid.reset();
                if (next_decoded < sampled_images.size()) {
                    decoding.push_back(std::async(std::launch::async, load, sampled_images[next_decoded++]));
                }
            }
        }
    }

    // Each texel: the mean of its samples in linear light, written as sRGB.
    image::Image baked;
    baked.width = width;
    baked.height = height;
    baked.source_channels = alpha ? 4 : 3;
    baked.pixels.assign(texel_count * 4, 0);
    std::vector<std::uint8_t> mask(texel_count, 0);
    for (std::size_t i = 0; i < covered_count; ++i) {
        std::array<float, 4> sum{0, 0, 0, 0};
        std::uint32_t count = 0;
        for (std::size_t k = 0; k < per_texel; ++k) {
            const std::size_t index = i * per_texel + k;
            if (hits[index].corners[0] == none) {
                continue;
            }
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += colors[index][c];
            }
            ++count;
        }
        if (count == 0) {
            continue;
        }
        ++report.texels_sampled;
        const std::size_t texel = covered[i];
        mask[texel] = 1;
        for (std::size_t c = 0; c < 3; ++c) {
            baked.pixels[texel * 4 + c] = srgbByte(sum[c] / static_cast<float>(count));
        }
        baked.pixels[texel * 4 + 3] =
            static_cast<std::uint8_t>(std::lround(std::clamp(sum[3] / static_cast<float>(count), 0.0F, 1.0F) * 255.0F));
    }
    report.texels_filled = texel_count - report.texels_sampled;
    hits = common::LargeArray<SampleHit>();
    colors = common::LargeArray<std::array<float, 4>>();
    image::fill(baked, mask);

    // The output: new texture coordinates, one material, one image.
    const std::vector<std::uint8_t> png = image::encodePng(baked, alpha ? 4 : 3);
    gltf::ImageNames names(document, stem);
    const std::string name = names.reserve(source_path.stem().u8string() + ".png");
    {
        common::OutputFile file = outputs.create(directory / fs::u8path(name));
        file.write({png.data(), png.size()});
        file.close();
    }
    Json& json = layout.json;
    const std::size_t image_index = gltf::addImage(layout, Json{{"mimeType", "image/png"}}, name, png.size());
    if (!json.contains("textures")) {
        json["textures"] = Json::array();
    }
    json["textures"].push_back({{"source", image_index}});
    const std::size_t texture_index = json["textures"].size() - 1;
    // The material covering most of the source's area gives the rest.
    const auto widest = static_cast<std::size_t>(
        std::max_element(material_area.begin(), material_area.end()) - material_area.begin());
    Json material = {{"name", "rebake"},
                     {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", texture_index}}}}}};
    if (widest > 0) {
        const cgltf_material& from = source_data.materials[widest - 1];
        if (from.has_pbr_metallic_roughness != 0) {
            material["pbrMetallicRoughness"]["metallicFactor"] = from.pbr_metallic_roughness.metallic_factor;
            material["pbrMetallicRoughness"]["roughnessFactor"] = from.pbr_metallic_roughness.roughness_factor;
        }
        if (from.alpha_mode == cgltf_alpha_mode_blend) {
            material["alphaMode"] = "BLEND";
        } else if (from.alpha_mode == cgltf_alpha_mode_mask) {
            material["alphaMode"] = "MASK";
            material["alphaCutoff"] = from.alpha_cutoff;
        }
        if (from.double_sided != 0) {
            material["doubleSided"] = true;
        }
        for (std::size_t m = 0; m < source_data.materials_count; ++m) {
            const cgltf_material& other = source_data.materials[m];
            if (material_area[m + 1] > 0 &&
                (other.alpha_mode != from.alpha_mode || other.double_sided != from.double_sided)) {
                diagnostics.warn("rebake-materials-differ",
                                 "Source materials differ in alpha mode or sides: the widest one's were kept",
                                 "material " + std::to_string(m));
            }
        }
    } else {
        material["pbrMetallicRoughness"]["metallicFactor"] = 0;
    }
    if (!json.contains("materials")) {
        json["materials"] = Json::array();
    }
    json["materials"].push_back(material);
    const std::size_t material_index = json["materials"].size() - 1;

    std::deque<gltf::TriangleData> written;
    for (std::uint32_t m = 0; m < atlas->meshCount; ++m) {
        const xatlas::Mesh& output = atlas->meshes[m];
        const Soup::Primitive& primitive = target.primitives[target.placements[m].primitive];
        const gltf::TriangleData& data = primitive.data;
        gltf::TriangleData result;
        result.vertex_count = output.vertexCount;
        result.indices = common::LargeArray<std::uint32_t>(workspace, output.indexCount);
        std::copy(output.indexArray, output.indexArray + output.indexCount, result.indices.begin());
        // POSITION and NORMAL follow each vertex's source; NORMAL is smooth,
        // without creases, where the input had none.
        const int normal_attribute = attributeIndex(data, "NORMAL");
        common::LargeArray<float> smooth;
        if (normal_attribute < 0) {
            smooth = mesh::smoothNormals(data.position().values.data(), data.vertex_count, data.indices.data(),
                                         data.indices.size(), workspace);
        }
        const common::LargeArray<float>& from_normals =
            normal_attribute < 0 ? smooth : data.attributes[static_cast<std::size_t>(normal_attribute)].values;
        gltf::AttributeData position;
        position.name = "POSITION";
        position.components = 3;
        position.source_accessor = data.position().source_accessor;
        position.values = common::LargeArray<float>(workspace, 3 * std::size_t{output.vertexCount});
        gltf::AttributeData normal;
        normal.name = "NORMAL";
        normal.components = 3;
        normal.values = common::LargeArray<float>(workspace, 3 * std::size_t{output.vertexCount});
        gltf::AttributeData texcoord;
        texcoord.name = "TEXCOORD_0";
        texcoord.components = 2;
        texcoord.values = common::LargeArray<float>(workspace, 2 * std::size_t{output.vertexCount});
        for (std::uint32_t v = 0; v < output.vertexCount; ++v) {
            const xatlas::Vertex& vertex = output.vertexArray[v];
            for (std::size_t k = 0; k < 3; ++k) {
                position.values[3 * std::size_t{v} + k] = data.position().values[3 * std::size_t{vertex.xref} + k];
                normal.values[3 * std::size_t{v} + k] = from_normals[3 * std::size_t{vertex.xref} + k];
            }
            texcoord.values[2 * std::size_t{v}] = vertex.uv[0] / static_cast<float>(width);
            texcoord.values[2 * std::size_t{v} + 1] = vertex.uv[1] / static_cast<float>(height);
        }
        result.attributes.push_back(std::move(position));
        result.attributes.push_back(std::move(normal));
        result.attributes.push_back(std::move(texcoord));
        report.vertices_after += output.vertexCount;
        written.push_back(std::move(result));
        gltf::replaceGeometry(layout, primitive.mesh, primitive.index, gltf::addPlainGeometry(layout, written.back()));
        json["meshes"][primitive.mesh]["primitives"][primitive.index]["material"] = material_index;
    }
    gltf::prune(layout);
    report.files = gltf::writeSeparate(document, layout, directory, stem, outputs);
    report.seconds = secondsSince(start);
    return report;
}

} // namespace meshtinker::rebake
