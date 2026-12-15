#include "meshtinker/mesh/normals.hpp"

#include "support/check.hpp"
#include "support/fixtures.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace meshtinker;

// A cube with its corners split per face, as UV seams split them: the three
// copies of each corner get one normal, along the corner's diagonal, since
// every face meets the corner at a right angle.
TEST_CASE(seams_share_one_smooth_normal) {
    std::vector<float> positions;
    std::vector<std::uint32_t> indices;
    for (int axis = 0; axis < 3; ++axis) {
        for (const float side : {-1.0F, 1.0F}) {
            const auto base = static_cast<std::uint32_t>(positions.size() / 3);
            const int u = (axis + 1) % 3;
            const int v = (axis + 2) % 3;
            for (const auto& corner : std::array<std::array<float, 2>, 4>{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}}) {
                std::array<float, 3> p{};
                p[static_cast<std::size_t>(axis)] = side;
                p[static_cast<std::size_t>(u)] = corner[0];
                p[static_cast<std::size_t>(v)] = corner[1];
                positions.insert(positions.end(), p.begin(), p.end());
            }
            // Counter-clockwise seen from outside.
            if (side > 0) {
                indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
            } else {
                indices.insert(indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
            }
        }
    }
    common::Workspace workspace(test::workDirectory("mesh/normals"), false);
    const common::LargeArray<float> normals =
        mesh::smoothNormals(positions.data(), positions.size() / 3, indices.data(), indices.size(), workspace);
    CHECK_EQ(normals.size(), positions.size());
    const auto expected = static_cast<float>(1 / std::sqrt(3.0));
    for (std::size_t i = 0; i < positions.size(); ++i) {
        CHECK(std::abs(normals[i] - positions[i] * expected) < 1e-6F);
    }
}

// A vertex no triangle uses, or only zero-area ones, points up (+Y).
TEST_CASE(lone_vertices_point_up) {
    const std::vector<float> positions{0, 0, 0, 1, 0, 0, 2, 0, 0, 5, 5, 5};
    const std::vector<std::uint32_t> indices{0, 1, 2};
    common::Workspace workspace(test::workDirectory("mesh/lone"), false);
    const common::LargeArray<float> normals = mesh::smoothNormals(positions.data(), 4, indices.data(), 3, workspace);
    for (std::size_t v = 0; v < 4; ++v) {
        CHECK_EQ(normals[3 * v], 0.0F);
        CHECK_EQ(normals[3 * v + 1], 1.0F);
        CHECK_EQ(normals[3 * v + 2], 0.0F);
    }
}
