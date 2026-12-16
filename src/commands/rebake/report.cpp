#include "rebake.hpp"

#include "meshtinker/common/format.hpp"

#include <iomanip>
#include <ostream>
#include <sstream>

namespace meshtinker::rebake {

namespace {

std::string percent(std::uint64_t part, std::uint64_t whole) {
    if (whole == 0) {
        return "-";
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << 100.0 * static_cast<double>(part) / static_cast<double>(whole) << '%';
    return out.str();
}

} // namespace

nlohmann::ordered_json toJson(const Report& report, nlohmann::ordered_json header, const common::Diagnostics& diagnostics) {
    nlohmann::ordered_json json = std::move(header);
    json["source"] = {{"stage", report.source_stage.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json(report.source_stage)},
                      {"primitives", report.source_primitives},
                      {"faces", report.source_faces},
                      {"images", report.source_images}};
    json["target"] = {{"primitives", report.target_primitives},
                      {"faces", report.target_faces},
                      {"vertices", {{"before", report.vertices_before}, {"after", report.vertices_after}}}};
    json["atlas"] = {{"size", {report.width, report.height}}, {"charts", report.charts}, {"padding", report.padding}, {"occupancy", report.occupancy}};
    json["sceneSize"] = report.scene_size;
    json["maxDistance"] = report.max_distance;
    json["texels"] = {{"total", report.texels_total},
                      {"covered", report.texels_covered},
                      {"sampled", report.texels_sampled},
                      {"filledByPushPull", report.texels_filled}};
    json["samples"] = {{"total", report.samples_total},
                       {"hit", report.samples_hit},
                       {"fallback", report.samples_fallback},
                       {"missed", report.samples_missed}};
    json["hitDistance"] = {{"mean", report.hit_mean}, {"p95", report.hit_p95}, {"max", report.hit_max}};
    json["seconds"] = report.seconds;
    nlohmann::ordered_json files = nlohmann::ordered_json::array();
    for (const gltf::WrittenFile& file : report.files) {
        files.push_back({{"name", file.name}, {"byteSize", file.size}});
    }
    json["files"] = std::move(files);
    json["diagnostics"] = diagnostics.toJson();
    return json;
}

void printText(std::ostream& out, const Report& report) {
    out << "Baked " << report.source_faces << " source faces";
    if (!report.source_stage.empty()) {
        out << " (stage " << report.source_stage << ")";
    }
    out << " onto " << report.target_faces << " faces, in a " << report.width << "x" << report.height << " atlas of "
        << report.charts << " charts (" << percent(report.texels_covered, report.texels_total) << " covered)\n";
    out << "Samples: " << report.samples_total << ", " << percent(report.samples_hit, report.samples_total) << " hit, "
        << percent(report.samples_fallback, report.samples_total) << " fell back, "
        << percent(report.samples_missed, report.samples_total) << " missed, within " << report.max_distance
        << " of the scene's size\n";
    out << "Vertices: " << report.vertices_before << " -> " << report.vertices_after << ", in "
        << common::formatDuration(report.seconds) << '\n';
    for (const gltf::WrittenFile& file : report.files) {
        out << "  " << file.name << "  " << common::formatBytes(file.size) << '\n';
    }
}

} // namespace meshtinker::rebake
