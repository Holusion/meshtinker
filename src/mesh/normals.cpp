#include "meshtinker/mesh/normals.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace meshtinker::mesh {

namespace {

using Vector = std::array<double, 3>;

Vector sub(const float* a, const float* b) {
    return {static_cast<double>(a[0]) - b[0], static_cast<double>(a[1]) - b[1], static_cast<double>(a[2]) - b[2]};
}

Vector cross(const Vector& a, const Vector& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

double dot(const Vector& a, const Vector& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// The angle between a and b, both of non-zero length.
double angle(const Vector& a, const Vector& b) {
    return std::atan2(std::sqrt(dot(cross(a, b), cross(a, b))), dot(a, b));
}

} // namespace

common::LargeArray<float> smoothNormals(const float* positions, std::size_t vertex_count, const std::uint32_t* indices,
                                        std::size_t index_count, common::Workspace& workspace) {
    // Each vertex stands for the first vertex with its position.
    common::LargeArray<std::uint32_t> shadow(workspace, index_count);
    meshopt_generateShadowIndexBuffer(shadow.data(), indices, index_count, positions, vertex_count, 3 * sizeof(float),
                                      3 * sizeof(float));
    common::LargeArray<double> sums(workspace, 3 * vertex_count);
    std::fill(sums.begin(), sums.end(), 0.0);
    for (std::size_t t = 0; t + 2 < index_count; t += 3) {
        const float* p[3] = {positions + 3 * std::size_t{indices[t]}, positions + 3 * std::size_t{indices[t + 1]},
                             positions + 3 * std::size_t{indices[t + 2]}};
        const Vector face = cross(sub(p[1], p[0]), sub(p[2], p[0]));
        const double area = std::sqrt(dot(face, face));
        if (area == 0) {
            continue;
        }
        for (std::size_t k = 0; k < 3; ++k) {
            const Vector a = sub(p[(k + 1) % 3], p[k]);
            const Vector b = sub(p[(k + 2) % 3], p[k]);
            if (dot(a, a) == 0 || dot(b, b) == 0) {
                continue;
            }
            const double weight = angle(a, b) / area;
            double* sum = &sums[3 * std::size_t{shadow[t + k]}];
            for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += face[c] * weight;
            }
        }
    }
    // Every vertex reads its representative's sum: map each vertex to it.
    common::LargeArray<std::uint32_t> representative(workspace, vertex_count);
    for (std::size_t v = 0; v < vertex_count; ++v) {
        representative[v] = static_cast<std::uint32_t>(v);
    }
    for (std::size_t i = 0; i < index_count; ++i) {
        representative[indices[i]] = shadow[i];
    }
    common::LargeArray<float> normals(workspace, 3 * vertex_count);
    for (std::size_t v = 0; v < vertex_count; ++v) {
        const double* sum = &sums[3 * std::size_t{representative[v]}];
        const double length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        for (std::size_t c = 0; c < 3; ++c) {
            normals[3 * v + c] = length > 0 ? static_cast<float>(sum[c] / length) : (c == 1 ? 1.0F : 0.0F);
        }
    }
    return normals;
}

} // namespace meshtinker::mesh
