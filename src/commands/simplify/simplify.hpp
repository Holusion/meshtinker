#pragma once

#include "meshtinker/common/diagnostics.hpp"
#include "meshtinker/common/outputs.hpp"
#include "meshtinker/common/workspace.hpp"
#include "meshtinker/gltf/document.hpp"
#include "meshtinker/gltf/writer.hpp"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace meshtinker::simplify {

constexpr double default_error = 0.001;

struct Options {
    // How far the surface may move, as meshoptimizer estimates it, as a
    // fraction of the scene's size (the longest side of its bounding box in
    // world space).
    double error = default_error;
    // Keep every vertex on an open border (an edge only one triangle of the
    // scene uses) where it is, so that separately simplified tiles of one
    // set still meet exactly (meshopt_SimplifyLockBorder).
    bool lock_border = false;
    // Merge every triangle primitive into one, in world space, welded by
    // position, and simplify it without attributes: one primitive with
    // POSITION and smooth NORMAL, and no material (docs/simplify.md#positions-only).
    bool positions_only = false;
    gltf::ReadOptions read;
};

struct Counts {
    std::uint64_t primitives = 0;
    std::uint64_t vertices = 0;
    std::uint64_t faces = 0;
};

struct Report {
    double target_error = 0;
    // The largest error meshoptimizer reports for a simplified primitive,
    // relative to the scene's size.
    double achieved_error = 0;
    // Triangle primitives that were read, each counted once however many
    // nodes show its mesh.
    Counts input;
    Counts output;
    std::uint64_t simplified = 0;
    std::uint64_t unchanged = 0;
    // Primitives that lost every triangle, and were removed.
    std::uint64_t removed = 0;
    // Primitives copied as they are: points, lines, unreadable data.
    std::uint64_t skipped = 0;
    std::vector<gltf::WrittenFile> files;
    // With --positions-only: the scene's size (the longest side of its
    // bounding box, in world units), and how far the open borders moved,
    // relative to it.
    bool positions_only = false;
    double scene_size = 0;
    std::uint64_t border_vertices = 0;
    double border_max = 0;
    double border_p99 = 0;
    // Open-border vertices welded across seams, before simplifying.
    std::uint64_t seams_welded = 0;
    // Output faces turned away from the smooth normals at their corners.
    std::uint64_t folded_faces = 0;
};

// Simplifies the triangles of `input` and writes the model as `<stem>.gltf`,
// `<stem>.bin` and its images in `directory` (docs/simplify.md).
Report simplify(const std::filesystem::path& input, const std::filesystem::path& directory, const std::string& stem,
                const Options& options, common::Workspace& workspace, common::Outputs& outputs,
                common::Diagnostics& diagnostics);

nlohmann::ordered_json toJson(const Report& report, nlohmann::ordered_json header, const common::Diagnostics& diagnostics);
void printText(std::ostream& out, const Report& report);

} // namespace meshtinker::simplify
