#include "uv.hpp"

#include "bake.hpp"
#include "layout.hpp"

#include "meshtinker/common/format.hpp"
#include "meshtinker/common/log.hpp"
#include "meshtinker/gltf/edit.hpp"
#include "meshtinker/gltf/geometry.hpp"
#include "meshtinker/gltf/graph.hpp"
#include "meshtinker/gltf/layout.hpp"
#include "meshtinker/gltf/material_slots.hpp"
#include "meshtinker/gltf/primitive_data.hpp"
#include "meshtinker/gltf/selection.hpp"
#include "meshtinker/image/image.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>

namespace meshtinker::uv {

namespace fs = std::filesystem;
using Json = gltf::Json;

const char* statusName(Status status) {
    switch (status) {
    case Status::repacked:
        return "repacked";
    case Status::no_gain:
        return "no-gain";
    case Status::skipped:
        return "skipped";
    case Status::merged:
        return "merged";
    }
    return "";
}

namespace {

// Formats image::decode reads in this build.
bool decodable(gltf::ImageFormat format) {
    return format == gltf::ImageFormat::png || format == gltf::ImageFormat::jpeg ||
           (format == gltf::ImageFormat::webp && image::decodesWebp()) ||
           (format == gltf::ImageFormat::avif && image::decodesAvif());
}

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

constexpr int repeat = 10497;
constexpr int mirrored_repeat = 33648;

std::size_t find(std::vector<std::size_t>& parent, std::size_t i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

// One texture a group's materials sample.
struct TextureUse {
    std::size_t texture = 0;
    std::optional<std::size_t> image;
    int texcoord = 0;
    bool transform = false;
    bool repeats = false;
    image::Content content = image::Content::linear;
    // The slot (`baseColorTexture`), whether it samples alpha, and the
    // sampler's filters and wraps: what images merged into one must share.
    std::string slot;
    bool alpha = false;
    std::string sampler;
};

// Whether a primitive's geometry is Draco- or meshopt-compressed.
bool compressed_geometry(const cgltf_primitive& primitive) {
    if (primitive.has_draco_mesh_compression != 0) {
        return true;
    }
    const auto meshopt = [](const cgltf_accessor* accessor) {
        return accessor != nullptr && accessor->buffer_view != nullptr && accessor->buffer_view->has_meshopt_compression != 0;
    };
    if (meshopt(primitive.indices)) {
        return true;
    }
    for (std::size_t a = 0; a < primitive.attributes_count; ++a) {
        if (meshopt(primitive.attributes[a].data)) {
            return true;
        }
    }
    for (std::size_t t = 0; t < primitive.targets_count; ++t) {
        for (std::size_t a = 0; a < primitive.targets[t].attributes_count; ++a) {
            if (meshopt(primitive.targets[t].attributes[a].data)) {
                return true;
            }
        }
    }
    return false;
}

std::string materialName(const Json& json, std::size_t material) {
    const Json& m = json["materials"][material];
    if (m.contains("name") && m["name"].is_string()) {
        return m["name"].get<std::string>();
    }
    return "material " + std::to_string(material);
}

image::Content contentOf(const std::string& path) {
    const std::optional<gltf::KnownSlot> known = gltf::knownSlot(path);
    if (!known) {
        return image::Content::linear;
    }
    switch (known->kind) {
    case gltf::SlotKind::color:
        return image::Content::srgb;
    case gltf::SlotKind::normal:
        return image::Content::normal;
    case gltf::SlotKind::data:
        return image::Content::linear;
    }
    return image::Content::linear;
}


// Without --max-size, pages stay within this side: phones often go no further
// (docs/experiments/many-textures.md, question 4).
constexpr std::uint32_t default_page_cap = 4096;
// Pages may hold this much more than the groups' images apart, for the
// packing's rounding (docs/uv.md#merging).
constexpr double merge_tolerance = 0.05;

// The sampler properties that change how an image reads, with glTF's
// defaults: wraps repeat, filters are the viewer's choice.
std::string samplerKey(const Json& json, const Json& texture) {
    if (!texture.contains("sampler") || !json.contains("samplers")) {
        return "-,-,10497,10497";
    }
    const Json& sampler = json["samplers"][texture["sampler"].get<std::size_t>()];
    const auto field = [&](const char* name, const std::string& fallback) {
        return sampler.contains(name) ? sampler[name].dump() : fallback;
    };
    return field("magFilter", "-") + "," + field("minFilter", "-") + "," + field("wrapS", "10497") + "," +
           field("wrapT", "10497");
}

} // namespace

Report uv(const fs::path& input, const fs::path& directory, const std::string& stem, const Options& options,
          common::Workspace& workspace, common::Outputs& outputs, common::Diagnostics& diagnostics) {
    const Clock::time_point start = Clock::now();
    Report report;
    gltf::Document document = gltf::readNormalized(input, options.read, diagnostics);
    gltf::Layout layout = gltf::normalizedLayout(document, gltf::selectScene(document), diagnostics);
    gltf::GeometryReader reader(document, workspace);
    Json& json = layout.json;
    const cgltf_data& data = document.data();
    const std::vector<std::string> source_names = gltf::imageFileNames(document, stem);
    gltf::ImageNames names(document, stem);
    const std::size_t material_count = json.contains("materials") ? json["materials"].size() : 0;

    // What each material samples, and the groups of materials that share images.
    std::vector<std::vector<TextureUse>> uses(material_count);
    std::vector<std::size_t> parent(material_count);
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    std::map<std::size_t, std::size_t> image_owner;
    for (std::size_t m = 0; m < material_count; ++m) {
        const bool opaque = gltf::isOpaque(json["materials"][m]);
        for (const gltf::TextureSlot& slot : gltf::textureSlots(json["materials"][m])) {
            const std::size_t texture = (*slot.info)["index"].get<std::size_t>();
            if (!json.contains("textures") || texture >= json["textures"].size()) {
                continue;
            }
            const Json& texture_json = json["textures"][texture];
            TextureUse use;
            use.texture = texture;
            use.texcoord = slot.info->value("texCoord", 0);
            use.transform = slot.info->contains("extensions") && (*slot.info)["extensions"].contains("KHR_texture_transform");
            use.content = contentOf(slot.path);
            use.slot = slot.path;
            const std::optional<gltf::KnownSlot> known = gltf::knownSlot(slot.path);
            // A slot of an unknown extension may sample alpha.
            use.alpha = !known || known->alpha || (known->alpha_unless_opaque && !opaque);
            use.sampler = samplerKey(json, texture_json);
            if (texture_json.contains("source") && texture_json["source"].is_number_unsigned() &&
                !(texture_json.contains("extensions") && texture_json["extensions"].contains("KHR_texture_basisu"))) {
                use.image = texture_json["source"].get<std::size_t>();
            }
            int wrap_s = repeat;
            int wrap_t = repeat;
            if (texture_json.contains("sampler") && json.contains("samplers")) {
                const Json& sampler = json["samplers"][texture_json["sampler"].get<std::size_t>()];
                wrap_s = sampler.value("wrapS", repeat);
                wrap_t = sampler.value("wrapT", repeat);
            }
            use.repeats = wrap_s == repeat || wrap_s == mirrored_repeat || wrap_t == repeat || wrap_t == mirrored_repeat;
            if (use.image) {
                const auto [owner, inserted] = image_owner.emplace(*use.image, m);
                if (!inserted) {
                    parent[find(parent, m)] = find(parent, owner->second);
                }
            }
            uses[m].push_back(use);
        }
    }
    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t m = 0; m < material_count; ++m) {
        if (!uses[m].empty()) {
            groups[find(parent, m)].push_back(m);
        }
    }
    std::map<std::size_t, std::vector<std::pair<std::size_t, std::size_t>>> primitives_of;
    for (std::size_t mesh = 0; mesh < data.meshes_count; ++mesh) {
        for (std::size_t p = 0; p < data.meshes[mesh].primitives_count; ++p) {
            const cgltf_material* material = data.meshes[mesh].primitives[p].material;
            if (material != nullptr) {
                primitives_of[static_cast<std::size_t>(material - data.materials)].emplace_back(mesh, p);
            }
        }
    }

    std::vector<Group>& out = report.groups;
    out.resize(groups.size());
    const auto skip = [&](Group& group, const char* code, const std::string& message) {
        group.status = Status::skipped;
        group.reason = code;
        diagnostics.warn(code, message, group.materials.front());
    };

    // 1. Each group's images, and what is left as it is before reading geometry.
    std::vector<Unit> units;
    std::size_t index = 0;
    for (const auto& [root, materials] : groups) {
        const Clock::time_point group_start = Clock::now();
        Group& group = out[index];
        Unit unit;
        unit.index = index++;
        unit.materials = materials;
        for (const std::size_t m : materials) {
            group.materials.push_back(materialName(json, m));
        }

        std::set<std::size_t> images;
        std::set<int> sets;
        bool transform = false;
        bool undecodable = false;
        bool compressed = false;
        for (const std::size_t m : materials) {
            for (const TextureUse& use : uses[m]) {
                sets.insert(use.texcoord);
                transform = transform || use.transform;
                unit.repeats = unit.repeats || use.repeats;
                if (!use.image) {
                    const Json& texture = json["textures"][use.texture];
                    compressed = compressed || (texture.contains("extensions") && texture["extensions"].contains("KHR_texture_basisu"));
                    undecodable = true;
                    continue;
                }
                images.insert(*use.image);
                auto [entry, inserted] = unit.content.emplace(*use.image, use.content);
                if (!inserted && use.content == image::Content::normal) {
                    entry->second = image::Content::normal;
                }
            }
        }
        for (const std::size_t i : images) {
            const gltf::ImageData& image = document.image(layout.image_sources[i]);
            if (image.header && image.header->format == gltf::ImageFormat::ktx2) {
                compressed = true;
            } else if (!image.header || !decodable(image.header->format)) {
                undecodable = true;
            }
            group.images.push_back({source_names[layout.image_sources[i]], image.header ? image.header->width : 0,
                                    image.header ? image.header->height : 0, {}, 0, 0});
            unit.images.push_back(i);
        }
        const auto finish = [&] { group.seconds = secondsSince(group_start); };
        if (compressed) {
            skip(group, "image-already-compressed", "materials with KTX2 images are left as they are: run uv before ktx");
            finish();
            continue;
        }
        if (undecodable) {
            skip(group, "image-format-unsupported",
                 "materials with images other than PNG, JPEG, and WebP or AVIF where the build decodes them, are left "
                 "as they are");
            finish();
            continue;
        }
        if (sets.size() != 1) {
            skip(group, "uv-mixed-texcoords",
                 "materials whose textures use different texture coordinate sets are left as they are");
            finish();
            continue;
        }
        if (transform) {
            skip(group, "uv-texture-transform", "materials with KHR_texture_transform are left as they are");
            finish();
            continue;
        }
        const int set = *sets.begin();
        unit.texcoord_name = "TEXCOORD_" + std::to_string(set);

        // Small images whose texels are all within 4 levels of each other read
        // the same at any UV: they keep their file and stay out of the layout.
        unit.uniform.assign(group.images.size(), false);
        for (std::size_t k = 0; k < group.images.size(); ++k) {
            constexpr std::uint64_t small = std::uint64_t{256} * 256;
            const GroupImage& image = group.images[k];
            if (static_cast<std::uint64_t>(image.width) * image.height <= small) {
                std::string error;
                if (const std::optional<image::Image> decoded =
                        image::decode(document.image(layout.image_sources[unit.images[k]]).bytes, error)) {
                    std::array<int, 4> low = {255, 255, 255, 255};
                    std::array<int, 4> high = {0, 0, 0, 0};
                    for (std::size_t t = 0; t < decoded->pixels.size(); ++t) {
                        low[t % 4] = std::min<int>(low[t % 4], decoded->pixels[t]);
                        high[t % 4] = std::max<int>(high[t % 4], decoded->pixels[t]);
                    }
                    constexpr int noise = 4; // JPEG noise on a flat image: 0 to 3 on the local scans
                    unit.uniform[k] = high[0] - low[0] <= noise && high[1] - low[1] <= noise &&
                                      high[2] - low[2] <= noise && high[3] - low[3] <= noise;
                }
            }
        }
        // The layout is in texels of the largest image ("fine" texels). Every
        // other image is a whole fraction of it in both directions, at most 4
        // times smaller, and moves are whole multiples of every fraction, so
        // that each image moves by whole texels of its own.
        for (std::size_t k = 0; k < group.images.size(); ++k) {
            const GroupImage& image = group.images[k];
            if (!unit.uniform[k] && static_cast<std::uint64_t>(image.width) * image.height >
                                        static_cast<std::uint64_t>(unit.fine_width) * unit.fine_height) {
                unit.fine_width = image.width;
                unit.fine_height = image.height;
            }
        }
        if (unit.fine_width == 0) {
            group.status = Status::no_gain; // Only uniform images.
            finish();
            continue;
        }
        unit.divisors.assign(group.images.size(), 1);
        bool sizes_ok = true;
        for (std::size_t k = 0; k < group.images.size(); ++k) {
            const GroupImage& image = group.images[k];
            if (unit.uniform[k]) {
                continue;
            }
            const std::uint32_t divisor = image.width == 0 ? 0 : unit.fine_width / image.width;
            sizes_ok = sizes_ok && divisor != 0 && image.width * divisor == unit.fine_width &&
                       image.height * divisor == unit.fine_height;
            unit.divisors[k] = divisor;
            unit.snap = divisor == 0 ? unit.snap : std::lcm(unit.snap, divisor);
        }
        if (!sizes_ok || unit.snap > 4) {
            skip(group, "uv-image-sizes",
                 "materials whose images aren't whole fractions of the largest, or more than 4 times smaller, are left as "
                 "they are");
            finish();
            continue;
        }

        // The key of each image in the layout: what images merged into one
        // must share (docs/uv.md#merging). Groups merge when their keys match
        // one for one.
        std::vector<std::pair<std::string, std::size_t>> keyed;
        bool keyable = true;
        for (std::size_t k = 0; k < group.images.size(); ++k) {
            if (unit.uniform[k]) {
                continue;
            }
            std::set<std::string> slots;
            std::set<std::string> samplers;
            bool alpha = false;
            for (const std::size_t m : materials) {
                for (const TextureUse& use : uses[m]) {
                    if (use.image && *use.image == unit.images[k]) {
                        slots.insert(use.slot);
                        samplers.insert(use.sampler);
                        alpha = alpha || use.alpha;
                    }
                }
            }
            keyable = keyable && samplers.size() == 1;
            std::string key = std::to_string(unit.divisors[k]) + (alpha ? " alpha" : " opaque") + " " +
                              (samplers.empty() ? std::string() : *samplers.begin());
            for (const std::string& slot : slots) {
                key += " " + slot;
            }
            keyed.emplace_back(std::move(key), k);
        }
        std::sort(keyed.begin(), keyed.end());
        unit.key = unit.texcoord_name;
        for (std::size_t n = 0; n < keyed.size(); ++n) {
            keyable = keyable && (n == 0 || keyed[n].first != keyed[n - 1].first);
            unit.key += "; " + keyed[n].first;
            unit.slots.push_back(keyed[n].second);
        }
        if (!keyable) {
            unit.key.clear();
        }
        unit.seconds = secondsSince(group_start);
        units.push_back(std::move(unit));
    }

    // 2. A unit's primitives and its UV mesh, in fine texels.
    const auto readGeometry = [&](Unit& unit) {
        const Clock::time_point read_start = Clock::now();
        Group& group = out[unit.index];
        bool readable = true;
        bool morphed = false;
        bool outside = false;
        std::uint64_t vertex_total = 0;
        for (const std::size_t m : unit.materials) {
            for (const auto& [mesh, p] : primitives_of[m]) {
                Primitive primitive;
                primitive.mesh = mesh;
                primitive.primitive = p;
                if (gltf::readTriangles(document, reader, workspace, mesh, p, primitive.data) != gltf::TriangleReadStatus::ok) {
                    readable = false;
                    break;
                }
                const auto& attributes = primitive.data.attributes;
                const auto found = std::find_if(attributes.begin(), attributes.end(),
                                                [&](const gltf::AttributeData& a) { return a.name == unit.texcoord_name; });
                if (found == attributes.end()) {
                    readable = false;
                    break;
                }
                primitive.texcoord = static_cast<std::size_t>(found - attributes.begin());
                for (const auto& target : primitive.data.targets) {
                    for (const gltf::AttributeData& a : target) {
                        morphed = morphed || a.name == unit.texcoord_name;
                    }
                }
                const auto& uvs = found->values;
                for (std::size_t i = 0; i < uvs.size(); ++i) {
                    outside = outside || uvs[i] < -1e-4f || uvs[i] > 1.0f + 1e-4f;
                }
                primitive.offset = static_cast<std::uint32_t>(vertex_total);
                vertex_total += primitive.data.vertex_count;
                unit.primitives.push_back(std::move(primitive));
            }
            if (!readable) {
                break;
            }
        }
        group.primitives = unit.primitives.size();
        const auto fail = [&](const char* code, const std::string& message) {
            skip(group, code, message);
            unit.primitives.clear();
            unit.seconds += secondsSince(read_start);
            group.seconds = unit.seconds;
            return false;
        };
        if (!readable || vertex_total > UINT32_MAX) {
            return fail("uv-unreadable-geometry",
                        "materials drawn by points, lines, or primitives without their texture coordinates are left as "
                        "they are");
        }
        if (morphed) {
            return fail("uv-morphed-texcoords", "materials whose morph targets move texture coordinates are left as they are");
        }
        if (outside && unit.repeats) {
            return fail("uv-texture-repeats", "materials that tile a repeating texture are left as they are");
        }
        unit.uv_mesh.assign(vertex_total * 2, 0.0f);
        for (const Primitive& primitive : unit.primitives) {
            const auto& uvs = primitive.data.attributes[primitive.texcoord].values;
            for (std::size_t v = 0; v < primitive.data.vertex_count; ++v) {
                unit.uv_mesh[(primitive.offset + v) * 2] = uvs[v * 2] * static_cast<float>(unit.fine_width);
                unit.uv_mesh[(primitive.offset + v) * 2 + 1] = uvs[v * 2 + 1] * static_cast<float>(unit.fine_height);
            }
            for (const std::uint32_t index_value : primitive.data.indices) {
                unit.indices.push_back(primitive.offset + index_value);
            }
        }
        unit.seconds += secondsSince(read_start);
        return true;
    };
    const auto release = [](Unit& unit) {
        unit.primitives.clear();
        unit.primitives.shrink_to_fit();
        unit.uv_mesh = {};
        unit.indices = {};
    };

    // 3. Baking a layout's images, and pointing its units at them. Every unit
    // of a layout has its images in the same order (Unit::slots).
    struct Baking {
        bool ok = true;
        std::uint64_t covered = 0;
        std::uint64_t texels = 0;
        std::vector<PageImage> images;
    };
    std::deque<Primitive> written;
    const auto bakeLayout = [&](const std::vector<Unit*>& sheet, const Placement& placement, const std::string& label) {
        Baking baking;
        const Unit& first = *sheet.front();
        std::vector<std::vector<BakeTriangle>> triangles(sheet.size());
        for (std::size_t u = 0; u < sheet.size(); ++u) {
            const Unit& unit = *sheet[u];
            const std::vector<std::int32_t>& chart_of = placement.chart_of[u];
            triangles[u].reserve(unit.indices.size() / 3);
            for (std::size_t t = 0; t + 2 < unit.indices.size(); t += 3) {
                const std::uint32_t a = unit.indices[t];
                const auto& m = placement.moves[static_cast<std::size_t>(chart_of[a])];
                BakeTriangle triangle;
                bool same = true;
                for (std::size_t k = 0; k < 3; ++k) {
                    const std::size_t v = unit.indices[t + k];
                    triangle.x[k] = unit.uv_mesh[v * 2];
                    triangle.y[k] = unit.uv_mesh[v * 2 + 1];
                    same = same && chart_of[v] == chart_of[a];
                }
                if (!same) {
                    continue; // Zero area in UV space, across charts: it covers no texel.
                }
                triangle.dx = m[0];
                triangle.dy = m[1];
                triangles[u].push_back(triangle);
            }
        }
        // Uniform images keep their file.
        for (const Unit* unit : sheet) {
            const Group& group = out[unit->index];
            for (std::size_t k = 0; k < group.images.size(); ++k) {
                if (unit->uniform[k]) {
                    common::logger().info("Kept image " + std::to_string(k + 1) + " of " +
                                          std::to_string(group.images.size()) + " for " + group.materials.front() +
                                          " as it was: " + group.images[k].source + ", uniform");
                    baking.texels += static_cast<std::uint64_t>(group.images[k].width) * group.images[k].height;
                }
            }
        }
        std::vector<std::map<std::size_t, std::size_t>> new_image(sheet.size());
        for (std::size_t s = 0; s < first.slots.size(); ++s) {
            const Clock::time_point image_start = Clock::now();
            const std::uint32_t divisor = first.divisors[first.slots[s]];
            Canvas canvas({placement.size.width / divisor, placement.size.height / divisor});
            std::uint64_t source_bytes = 0;
            for (std::size_t u = 0; u < sheet.size(); ++u) {
                const std::size_t source = layout.image_sources[sheet[u]->images[sheet[u]->slots[s]]];
                std::string error;
                const std::optional<image::Image> decoded = image::decode(document.image(source).bytes, error);
                if (!decoded) {
                    common::logger().info("Stopped at image " + std::to_string(s + 1) + " of " +
                                          std::to_string(first.slots.size()) + " for " + label + ": " +
                                          source_names[source] + " can't be decoded");
                    baking.ok = false;
                    return baking;
                }
                canvas.copy(*decoded, divisor, triangles[u]);
                source_bytes += document.image(source).bytes.size;
                document.releaseMappedPages();
            }
            Baked baked = canvas.finish();
            baking.covered += baked.covered;
            const image::Size fitted = image::fittedSize({baked.image.width, baked.image.height}, options.max_size, 1);
            if (fitted != image::Size{baked.image.width, baked.image.height}) {
                const bool alpha = image::analyze(baked.image).alpha;
                baked.image = image::resize(baked.image, fitted, first.content.at(first.images[first.slots[s]]), alpha);
            }
            baking.texels += baked.image.texels();
            const int channels = baked.image.source_channels == 2 || baked.image.source_channels == 4 ? 4 : 3;
            const std::vector<std::uint8_t> png = image::encodePng(baked.image, channels);
            const std::size_t first_source = layout.image_sources[first.images[first.slots[s]]];
            const std::string name =
                names.reserve(fs::u8path(source_names[first_source]).replace_extension(".png").u8string());
            common::OutputFile file = outputs.create(directory / fs::u8path(name));
            file.write({png.data(), png.size()});
            file.close();
            Json image_json = json["images"][first.images[first.slots[s]]];
            image_json.erase("uri");
            image_json.erase("bufferView");
            image_json["mimeType"] = "image/png";
            const std::size_t added = gltf::addImage(layout, std::move(image_json), name, png.size());
            baking.images.push_back({name, baked.image.width, baked.image.height});
            for (std::size_t u = 0; u < sheet.size(); ++u) {
                const std::size_t k = sheet[u]->slots[s];
                new_image[u][sheet[u]->images[k]] = added;
                GroupImage& image = out[sheet[u]->index].images[k];
                image.output = name;
                image.output_width = baked.image.width;
                image.output_height = baked.image.height;
                std::string message = "Baked image " + std::to_string(s + 1);
                message += " of " + std::to_string(first.slots.size());
                message += " for " + label;
                message += ": " + image.source;
                message += " " + std::to_string(image.width) + "x" + std::to_string(image.height);
                message += " -> " + name;
                message += " " + std::to_string(baked.image.width) + "x" + std::to_string(baked.image.height);
                message += ", " + common::formatBytes(source_bytes);
                message += " -> " + common::formatBytes(png.size());
                message += " in " + common::formatDuration(secondsSince(image_start));
                common::logger().info(message);
            }
        }
        for (std::size_t u = 0; u < sheet.size(); ++u) {
            Unit& unit = *sheet[u];
            for (const std::size_t m : unit.materials) {
                for (const TextureUse& use : uses[m]) {
                    if (const auto found = new_image[u].find(*use.image); found != new_image[u].end()) {
                        json["textures"][use.texture]["source"] = found->second;
                    }
                }
            }
            // New texture coordinates: the moved charts, over the atlas's size.
            const std::vector<std::int32_t>& chart_of = placement.chart_of[u];
            for (Primitive& primitive : unit.primitives) {
                auto& uvs = primitive.data.attributes[primitive.texcoord].values;
                for (std::size_t v = 0; v < primitive.data.vertex_count; ++v) {
                    const std::size_t g = primitive.offset + v;
                    if (chart_of[g] < 0) {
                        continue; // Not drawn: its UV stays.
                    }
                    const auto& m = placement.moves[static_cast<std::size_t>(chart_of[g])];
                    uvs[v * 2] = static_cast<float>((static_cast<double>(unit.uv_mesh[g * 2]) + static_cast<double>(m[0])) /
                                                    placement.size.width);
                    uvs[v * 2 + 1] = static_cast<float>(
                        (static_cast<double>(unit.uv_mesh[g * 2 + 1]) + static_cast<double>(m[1])) / placement.size.height);
                }
                written.push_back(std::move(primitive));
                Primitive& kept = written.back();
                const cgltf_primitive& source = data.meshes[kept.mesh].primitives[kept.primitive];
                if (compressed_geometry(source)) {
                    // Draco or meshopt: the whole primitive is written plain.
                    gltf::replaceGeometry(layout, kept.mesh, kept.primitive, gltf::addPlainGeometry(layout, kept.data));
                } else {
                    // Only the texture coordinates change: the other accessors stay.
                    const Json& old = json["meshes"][kept.mesh]["primitives"][kept.primitive];
                    gltf::PrimitiveGeometry geometry;
                    geometry.attributes = old["attributes"];
                    geometry.attributes[unit.texcoord_name] =
                        gltf::addPlainAttribute(layout, kept.data.attributes[kept.texcoord], false);
                    if (old.contains("indices")) {
                        geometry.indices = old["indices"].get<std::size_t>();
                    }
                    geometry.targets = old.value("targets", Json());
                    geometry.mode = old.value("mode", 4);
                    gltf::replaceGeometry(layout, kept.mesh, kept.primitive, geometry);
                }
            }
        }
        return baking;
    };

    // A unit on its own: repacked if its images lose enough texels
    // (docs/uv.md#atlas-size).
    const auto finishAlone = [&](Unit& unit, const Placement& placement) {
        const Clock::time_point bake_start = Clock::now();
        Group& group = out[unit.index];
        group.charts = placement.charts;
        group.texels_before = texelsOf(group.images);
        group.texels_after = texelsIn(unit, group.images, placement.size);
        if (static_cast<double>(group.texels_after) > (1.0 - options.min_gain) * static_cast<double>(group.texels_before)) {
            // texels_after keeps the atlas's size, for measurements.
            group.status = Status::no_gain;
        } else {
            const Baking baking = bakeLayout({&unit}, placement, group.materials.front());
            if (!baking.ok) {
                skip(group, "image-decode-failed", "materials whose images can't be decoded are left as they are");
            } else {
                group.status = Status::repacked;
                group.texels_after = baking.texels;
                group.occupancy_before = static_cast<double>(baking.covered) / static_cast<double>(group.texels_before);
                group.occupancy_after = static_cast<double>(baking.covered) / static_cast<double>(group.texels_after);
            }
        }
        unit.seconds += secondsSince(bake_start);
        group.seconds = unit.seconds;
        release(unit);
    };

    // 4. Units alone, or kept for merging with units of the same key.
    const std::uint32_t cap = options.max_size != 0 ? options.max_size : default_page_cap;
    std::map<std::string, std::size_t> alike;
    for (const Unit& unit : units) {
        if (options.merge && !unit.key.empty()) {
            ++alike[unit.key];
        }
    }
    struct Candidate {
        Unit* unit = nullptr;
        Placement alone;
        // What goes into a page: its repacked atlas, or its charts as they
        // are, cropped, whichever is smaller.
        Placement block;
        // Fine texels of its block, and its images' texels apart.
        std::uint64_t area = 0;
        std::uint64_t apart = 0;
    };
    std::map<std::string, std::vector<Candidate>> pending;
    for (Unit& unit : units) {
        if (!readGeometry(unit)) {
            continue;
        }
        const Clock::time_point pack_start = Clock::now();
        Placement alone = pack({&unit}, options);
        unit.seconds += secondsSince(pack_start);
        Group& group = out[unit.index];
        if (!alone.ok) {
            skip(group, alone.added ? "uv-unplaced-vertices" : "uv-pack-failed",
                 alone.added ? "materials with vertices in no chart are left as they are"
                             : "materials xatlas can't pack are left as they are");
            group.seconds = unit.seconds;
            release(unit);
            continue;
        }
        const bool partners = options.merge && !unit.key.empty() && alike[unit.key] > 1;
        Placement block;
        if (partners) {
            block = cropped(unit, alone);
            const auto area_of = [](image::Size size) { return static_cast<std::uint64_t>(size.width) * size.height; };
            if (area_of(alone.size) < area_of(block.size)) {
                block = alone;
            }
        }
        if (partners && block.size.width <= cap && block.size.height <= cap) {
            Candidate candidate;
            candidate.unit = &unit;
            candidate.area = static_cast<std::uint64_t>(block.size.width) * block.size.height;
            const std::uint64_t before = texelsOf(group.images);
            const std::uint64_t after = texelsIn(unit, group.images, alone.size);
            candidate.apart =
                static_cast<double>(after) > (1.0 - options.min_gain) * static_cast<double>(before) ? before : after;
            candidate.alone = std::move(alone);
            candidate.block = std::move(block);
            pending[unit.key].push_back(std::move(candidate));
            continue;
        }
        if (partners) {
            group.not_merged = "over-cap";
        }
        finishAlone(unit, alone);
    }

    // 5. Pages: the units of one key in as few layouts within the cap as
    // their charts fit, of one size, when that adds no texels over the units
    // apart (docs/uv.md#merging).
    for (auto& entry : pending) {
        const std::string& key = entry.first;
        std::vector<Candidate>& candidates = entry.second;
        const auto apart = [&](const char* reason) {
            for (Candidate& candidate : candidates) {
                out[candidate.unit->index].not_merged = candidates.size() > 1 ? reason : "";
                finishAlone(*candidate.unit, candidate.alone);
            }
        };
        if (candidates.size() < 2) {
            apart("");
            continue;
        }
        const Clock::time_point plan_start = Clock::now();
        // Largest first, each into the page that holds least so far.
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.area > b.area; });
        std::uint64_t area = 0;
        for (const Candidate& candidate : candidates) {
            area += candidate.area;
        }
        const std::uint64_t page_area = static_cast<std::uint64_t>(cap) * cap;
        std::vector<std::vector<std::size_t>> bins;
        std::vector<Placement> placements;
        bool fits = false;
        for (auto count = static_cast<std::size_t>(std::max<std::uint64_t>(1, (area + page_area - 1) / page_area));
             count < candidates.size() && !fits; ++count) {
            bins.assign(count, {});
            std::vector<std::uint64_t> load(count, 0);
            for (std::size_t c = 0; c < candidates.size(); ++c) {
                const auto least = static_cast<std::size_t>(std::min_element(load.begin(), load.end()) - load.begin());
                bins[least].push_back(c);
                load[least] += candidates[c].area;
            }
            placements.clear();
            fits = true;
            for (const std::vector<std::size_t>& bin : bins) {
                std::vector<image::Size> sizes;
                sizes.reserve(bin.size());
                for (const std::size_t c : bin) {
                    sizes.push_back(candidates[c].block.size);
                }
                // Two ways to fill a page: the blocks side by side, or every
                // chart of the page's groups packed afresh. Blocks keep
                // atlases that are tight already; charts fill the gaps that
                // large blocks leave. The smaller page within the cap wins.
                const auto fitsCap = [&](image::Size size) { return size.width <= cap && size.height <= cap; };
                const auto area_of = [](image::Size size) { return static_cast<std::uint64_t>(size.width) * size.height; };
                const Arrangement arrangement = arrange(sizes, candidates[bin.front()].unit->snap, cap);
                Placement charted;
                if (bin.size() > 1) {
                    std::vector<Unit*> sheet;
                    sheet.reserve(bin.size());
                    for (const std::size_t c : bin) {
                        sheet.push_back(candidates[c].unit);
                    }
                    charted = pack(sheet, options);
                }
                const bool blocks_fit = arrangement.ok && fitsCap(arrangement.size);
                const bool charts_fit = charted.ok && fitsCap(charted.size);
                if (charts_fit && (!blocks_fit || area_of(charted.size) < area_of(arrangement.size))) {
                    placements.push_back(std::move(charted));
                    continue;
                }
                if (!blocks_fit) {
                    fits = false;
                    break;
                }
                // Each block's layout, moved to its place in the page.
                Placement placement;
                placement.added = true;
                placement.ok = true;
                placement.size = arrangement.size;
                for (std::size_t i = 0; i < bin.size(); ++i) {
                    const Placement& block = candidates[bin[i]].block;
                    const auto first_chart = static_cast<std::int32_t>(placement.moves.size());
                    std::vector<std::int32_t> chart_of = block.chart_of.front();
                    for (std::int32_t& chart : chart_of) {
                        chart = chart >= 0 ? chart + first_chart : -1;
                    }
                    placement.chart_of.push_back(std::move(chart_of));
                    for (const auto& move : block.moves) {
                        placement.moves.push_back({move[0] + arrangement.offsets[i][0], move[1] + arrangement.offsets[i][1]});
                    }
                    placement.charts += block.charts;
                }
                placements.push_back(std::move(placement));
            }
        }
        if (!fits) {
            apart("over-cap");
            continue;
        }
        // Pages of one size, so that a later --max-size scales them alike,
        // when that adds at most the tolerance to the pages' own sizes.
        image::Size common_size;
        std::string sizes;
        for (const Placement& placement : placements) {
            common_size.width = std::max(common_size.width, placement.size.width);
            common_size.height = std::max(common_size.height, placement.size.height);
            sizes += " " + std::to_string(placement.size.width) + "x" + std::to_string(placement.size.height);
        }
        std::uint64_t texels_apart = 0;
        for (const Candidate& candidate : candidates) {
            texels_apart += candidate.apart;
        }
        // The pages' texels, with the uniform images their groups keep.
        const auto texels_merged = [&](bool alike_sizes) {
            std::uint64_t texels = 0;
            for (std::size_t b = 0; b < bins.size(); ++b) {
                for (const std::size_t c : bins[b]) {
                    const Unit& unit = *candidates[c].unit;
                    const Group& group = out[unit.index];
                    for (std::size_t k = 0; k < group.images.size(); ++k) {
                        if (unit.uniform[k]) {
                            texels += static_cast<std::uint64_t>(group.images[k].width) * group.images[k].height;
                        }
                    }
                }
                const image::Size size = alike_sizes ? common_size : placements[b].size;
                const Unit& first = *candidates[bins[b].front()].unit;
                for (const std::size_t k : first.slots) {
                    texels += static_cast<std::uint64_t>(size.width / first.divisors[k]) * (size.height / first.divisors[k]);
                }
            }
            return texels;
        };
        const auto within = [&](std::uint64_t texels) {
            return static_cast<double>(texels) <= (1.0 + merge_tolerance) * static_cast<double>(texels_apart);
        };
        const std::uint64_t alike_texels = texels_merged(true);
        const std::uint64_t own_texels = texels_merged(false);
        std::string message = std::to_string(candidates.size()) + " alike groups (" + key + "): ";
        message += std::to_string(bins.size()) + (bins.size() == 1 ? " page:" : " pages:");
        message += sizes;
        message += ", " + std::to_string(own_texels) + " texels, ";
        message += std::to_string(alike_texels) + " at one size, against ";
        message += std::to_string(texels_apart) + " apart";
        common::logger().debug(message);
        if (!within(own_texels)) {
            apart("more-texels");
            continue;
        }
        if (static_cast<double>(alike_texels) <= (1.0 + merge_tolerance) * static_cast<double>(own_texels)) {
            for (Placement& placement : placements) {
                placement.size = common_size;
            }
        }
        const double plan_seconds = secondsSince(plan_start);
        for (std::size_t b = 0; b < bins.size(); ++b) {
            if (bins[b].size() == 1) {
                // A page of one group is that group alone.
                Candidate& candidate = candidates[bins[b].front()];
                finishAlone(*candidate.unit, candidate.alone);
                continue;
            }
            const Clock::time_point page_start = Clock::now();
            Page page;
            std::vector<Unit*> sheet;
            for (const std::size_t c : bins[b]) {
                Unit& unit = *candidates[c].unit;
                sheet.push_back(&unit);
                page.groups.push_back(unit.index);
                page.texels_before += texelsOf(out[unit.index].images);
                page.texels_apart += candidates[c].apart;
            }
            for (const std::size_t c : bins[b]) {
                page.charts += candidates[c].alone.charts;
            }
            const std::string label = "page " + std::to_string(report.pages.size() + 1);
            const Baking baking = bakeLayout(sheet, placements[b], label);
            for (Unit* unit : sheet) {
                Group& group = out[unit->index];
                if (!baking.ok) {
                    skip(group, "image-decode-failed", "materials whose images can't be decoded are left as they are");
                } else {
                    group.status = Status::merged;
                    group.page = report.pages.size();
                    group.texels_before = texelsOf(group.images);
                    group.charts = 0;
                }
                group.seconds = unit->seconds;
            }
            if (baking.ok) {
                for (const std::size_t c : bins[b]) {
                    out[candidates[c].unit->index].charts = candidates[c].alone.charts;
                }
                page.images = baking.images;
                page.texels_after = baking.texels;
                page.occupancy_before = static_cast<double>(baking.covered) / static_cast<double>(page.texels_before);
                page.occupancy_after = static_cast<double>(baking.covered) / static_cast<double>(page.texels_after);
                page.seconds = secondsSince(page_start) + plan_seconds / static_cast<double>(bins.size());
                report.pages.push_back(std::move(page));
            }
            for (Unit* unit : sheet) {
                release(*unit);
            }
        }
    }

    gltf::prune(layout);
    report.files = gltf::writeSeparate(document, layout, directory, stem, outputs);
    report.seconds = secondsSince(start);
    return report;
}

} // namespace meshtinker::uv
