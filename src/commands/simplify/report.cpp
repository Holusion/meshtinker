#include "simplify.hpp"

#include "meshtinker/common/format.hpp"

#include <iomanip>
#include <sstream>
#include <ostream>

namespace meshtinker::simplify {
namespace {

using Json = nlohmann::ordered_json;

Json countsJson(const Counts& counts) {
    return {{"primitives", counts.primitives}, {"vertices", counts.vertices}, {"faces", counts.faces}};
}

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
    Json json = std::move(header);
    json["error"] = {{"target", report.target_error}, {"achieved", report.achieved_error}};
    json["primitives"] = {{"simplified", report.simplified},
                          {"unchanged", report.unchanged},
                          {"removed", report.removed},
                          {"skipped", report.skipped}};
    if (report.positions_only) {
        // Relative to the scene's size, as the error is.
        json["sceneSize"] = report.scene_size;
        json["borders"] = {{"vertices", report.border_vertices},
                           {"distance", {{"max", report.border_max}, {"p99", report.border_p99}}}};
        json["seams"] = {{"welded", report.seams_welded}};
        json["folded"] = report.folded_faces;
    }
    json["input"] = countsJson(report.input);
    Json files = Json::array();
    for (const gltf::WrittenFile& file : report.files) {
        files.push_back({{"name", file.name}, {"byteSize", file.size}});
    }
    json["output"] = countsJson(report.output);
    json["output"]["files"] = std::move(files);
    json["diagnostics"] = diagnostics.toJson();
    return json;
}

void printText(std::ostream& out, const Report& report) {
    out << "Simplified " << report.simplified << " of " << report.input.primitives << " triangle primitives";
    if (report.removed > 0) {
        out << ", removed " << report.removed;
    }
    if (report.skipped > 0) {
        out << " (" << report.skipped << " other primitives copied)";
    }
    out << ", error " << report.achieved_error << " of " << report.target_error << " allowed\n";
    out << "Faces: " << report.input.faces << " -> " << report.output.faces << " ("
        << percent(report.output.faces, report.input.faces) << ")\n";
    out << "Vertices: " << report.input.vertices << " -> " << report.output.vertices << " ("
        << percent(report.output.vertices, report.input.vertices) << ")\n";
    if (report.positions_only) {
        out << "Merged into one surface, scene size " << report.scene_size << "; open borders moved by at most "
            << report.border_max << " (99th percentile " << report.border_p99 << ") of it, over "
            << report.border_vertices << " border vertices\n";
        out << "Seams welded: " << report.seams_welded << " vertices; folded faces: " << report.folded_faces << '\n';
    }
    for (const gltf::WrittenFile& file : report.files) {
        out << "  " << file.name << "  " << common::formatBytes(file.size) << '\n';
    }
}

} // namespace meshtinker::simplify
