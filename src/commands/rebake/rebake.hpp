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

namespace meshtinker::rebake {

constexpr std::uint32_t default_size = 2048;
constexpr std::uint32_t default_samples = 2;
constexpr std::uint32_t default_padding = 2;

struct Options {
    gltf::ReadOptions read;
    // The longest side of the baked texture, in texels.
    std::uint32_t size = default_size;
    // Samples per texel along each axis.
    std::uint32_t samples = default_samples;
    // Texels between charts.
    std::uint32_t padding = default_padding;
};

struct Report {
    // The source: its stage in a chain, else empty.
    std::string source_stage;
    std::uint64_t source_primitives = 0;
    std::uint64_t source_faces = 0;
    std::uint64_t source_images = 0;
    std::uint64_t target_primitives = 0;
    std::uint64_t target_faces = 0;
    std::uint64_t vertices_before = 0;
    std::uint64_t vertices_after = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t charts = 0;
    // The padding the charts were packed with: --padding, or less when
    // they didn't fit with it.
    std::uint32_t padding = 0;
    // Texels a chart covers, over the image's.
    double occupancy = 0;
    // D, relative to the scene's size, and the scene's size (world units).
    double max_distance = 0;
    double scene_size = 0;
    std::uint64_t texels_total = 0;
    std::uint64_t texels_covered = 0;
    // Covered texels with at least one sample that found the source.
    std::uint64_t texels_sampled = 0;
    std::uint64_t texels_filled = 0;
    std::uint64_t samples_total = 0;
    std::uint64_t samples_hit = 0;
    std::uint64_t samples_fallback = 0;
    std::uint64_t samples_missed = 0;
    // From the low-poly surface to the source, relative to the scene's size.
    double hit_mean = 0;
    double hit_p95 = 0;
    double hit_max = 0;
    double seconds = 0;
    std::vector<gltf::WrittenFile> files;
};

// Bakes the base color of `source` onto the geometry of `input`, through a
// new atlas, and writes the result as `<stem>.gltf`, `<stem>.bin` and one PNG
// in `directory` (docs/rebake.md).
Report rebake(const std::filesystem::path& input, const std::filesystem::path& source,
              const std::filesystem::path& directory, const std::string& stem, const Options& options,
              common::Workspace& workspace, common::Outputs& outputs, common::Diagnostics& diagnostics);

nlohmann::ordered_json toJson(const Report& report, nlohmann::ordered_json header, const common::Diagnostics& diagnostics);
void printText(std::ostream& out, const Report& report);

} // namespace meshtinker::rebake
