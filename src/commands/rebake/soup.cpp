#include "soup.hpp"

#include "meshtinker/common/failure.hpp"
#include "meshtinker/gltf/geometry.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string>

namespace meshtinker::rebake {

namespace {

double determinant(const gltf::Matrix& m) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) +
           m[8] * (m[1] * m[6] - m[2] * m[5]);
}

std::string primitiveName(std::size_t mesh, std::size_t primitive) {
    return "mesh " + std::to_string(mesh) + " primitive " + std::to_string(primitive);
}

} // namespace

std::size_t Soup::placementOf(std::uint32_t vertex) const {
    const auto found = std::upper_bound(placements.begin(), placements.end(), vertex,
                                        [](std::uint32_t v, const Placement& p) { return v < p.first_vertex; });
    return static_cast<std::size_t>(found - placements.begin()) - 1;
}

double Soup::extent() const {
    std::array<double, 3> low{1e300, 1e300, 1e300};
    std::array<double, 3> high{-1e300, -1e300, -1e300};
    for (std::size_t i = 0; i + 2 < positions.size(); i += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            low[k] = std::min(low[k], static_cast<double>(positions[i + k]));
            high[k] = std::max(high[k], static_cast<double>(positions[i + k]));
        }
    }
    double result = 0;
    for (std::size_t k = 0; k < 3; ++k) {
        result = std::max(result, high[k] - low[k]);
    }
    return result;
}

Soup readSoup(gltf::Document& document, common::Workspace& workspace, common::Diagnostics& diagnostics,
              const std::string& left_out_code, bool first_placement_only) {
    const cgltf_data& data = document.data();
    gltf::GeometryReader reader(document, workspace);
    Soup soup;
    std::vector<bool> skinned(data.meshes_count, false);
    for (std::size_t n = 0; n < data.nodes_count; ++n) {
        if (data.nodes[n].mesh != nullptr && data.nodes[n].skin != nullptr) {
            skinned[static_cast<std::size_t>(data.nodes[n].mesh - data.meshes)] = true;
        }
    }
    // By mesh, the soup primitives it holds.
    std::vector<std::vector<std::size_t>> of_mesh(data.meshes_count);
    for (std::size_t m = 0; m < data.meshes_count; ++m) {
        for (std::size_t p = 0; p < data.meshes[m].primitives_count; ++p) {
            Soup::Primitive primitive;
            primitive.mesh = m;
            primitive.index = p;
            const gltf::TriangleReadStatus status = gltf::readTriangles(document, reader, workspace, m, p, primitive.data);
            if (status == gltf::TriangleReadStatus::not_triangles) {
                continue;
            }
            if (status != gltf::TriangleReadStatus::ok) {
                diagnostics.warn("primitive-not-read", "Primitives whose geometry can't be read were left out",
                                 primitiveName(m, p));
                continue;
            }
            if (skinned[m] || !primitive.data.targets.empty()) {
                diagnostics.warn(left_out_code, "Skinned and morphed primitives were left out",
                                 primitiveName(m, p));
                continue;
            }
            of_mesh[m].push_back(soup.primitives.size());
            soup.primitives.push_back(std::move(primitive));
        }
    }
    std::vector<bool> placed(soup.primitives.size(), false);
    std::uint64_t vertices = 0;
    std::uint64_t corners = 0;
    for (std::size_t n = 0; n < data.nodes_count; ++n) {
        const cgltf_node& node = data.nodes[n];
        if (node.mesh == nullptr) {
            continue;
        }
        const auto m = static_cast<std::size_t>(node.mesh - data.meshes);
        const gltf::Matrix world = gltf::worldMatrix(node);
        const gltf::Instancing instances = gltf::instancing(node);
        for (const cgltf_accessor* accessor : {instances.translation, instances.rotation, instances.scale}) {
            if (accessor != nullptr) {
                reader.prepare(*accessor);
            }
        }
        for (std::size_t i = 0; i < instances.count; ++i) {
            const gltf::Matrix matrix =
                node.has_mesh_gpu_instancing != 0 ? gltf::multiply(world, gltf::instanceMatrix(instances, i)) : world;
            for (const std::size_t p : of_mesh[m]) {
                if (first_placement_only && placed[p]) {
                    diagnostics.warn("rebake-instances-share-uvs",
                                     "Meshes drawn several times were baked as their first node draws them",
                                     primitiveName(soup.primitives[p].mesh, soup.primitives[p].index));
                    continue;
                }
                placed[p] = true;
                Placement placement;
                placement.primitive = p;
                placement.matrix = matrix;
                placement.mirrored = determinant(matrix) < 0;
                placement.first_vertex = static_cast<std::uint32_t>(vertices);
                placement.first_corner = corners;
                vertices += soup.primitives[p].data.vertex_count;
                corners += soup.primitives[p].data.indices.size();
                if (vertices >= std::numeric_limits<std::uint32_t>::max()) {
                    throw common::rejected("too-large", "The scene has more than 2^32 - 1 vertices");
                }
                // Bvh's clusters address corners with 32-bit offsets.
                if (corners >= std::numeric_limits<std::uint32_t>::max()) {
                    throw common::rejected("too-large", "The scene has more than 2^32 - 1 triangle corners");
                }
                soup.placements.push_back(placement);
            }
        }
    }
    soup.positions = common::LargeArray<float>(workspace, 3 * static_cast<std::size_t>(vertices));
    soup.indices = common::LargeArray<std::uint32_t>(workspace, static_cast<std::size_t>(corners));
    for (const Placement& placement : soup.placements) {
        const gltf::TriangleData& source = soup.primitives[placement.primitive].data;
        const common::LargeArray<float>& positions = source.position().values;
        for (std::size_t v = 0; v < source.vertex_count; ++v) {
            const std::array<double, 3> p =
                gltf::apply(placement.matrix, {positions[3 * v], positions[3 * v + 1], positions[3 * v + 2]});
            for (std::size_t k = 0; k < 3; ++k) {
                soup.positions[3 * (placement.first_vertex + v) + k] = static_cast<float>(p[k]);
            }
        }
        const auto corner = static_cast<std::size_t>(placement.first_corner);
        for (std::size_t t = 0; t + 2 < source.indices.size(); t += 3) {
            soup.indices[corner + t] = placement.first_vertex + source.indices[t];
            soup.indices[corner + t + 1] = placement.first_vertex + source.indices[t + (placement.mirrored ? 2 : 1)];
            soup.indices[corner + t + 2] = placement.first_vertex + source.indices[t + (placement.mirrored ? 1 : 2)];
        }
    }
    return soup;
}

} // namespace meshtinker::rebake
