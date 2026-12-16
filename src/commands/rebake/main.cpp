// meshtinker-rebake: bakes a detailed model's textures onto a simplified one,
// through a new atlas (docs/rebake.md).

#include "rebake.hpp"

#include "meshtinker/cli/command.hpp"

#include <CLI/CLI.hpp>

#include <cstdlib>
#include <iostream>
#include <string>

namespace meshtinker::rebake {
namespace {

// A whole number from `low` to `high`, for CLI11's check.
std::function<std::string(const std::string&)> between(unsigned long low, unsigned long high, const std::string& what) {
    return [low, high, what](const std::string& value) {
        char* end = nullptr;
        const unsigned long number = std::strtoul(value.c_str(), &end, 10);
        const bool valid = end != value.c_str() && *end == '\0' && number >= low && number <= high;
        return valid ? std::string() : what + " must be a whole number from " + std::to_string(low) + " to " +
                                           std::to_string(high);
    };
}

int run(int argc, char** argv) {
    cli::Command command("rebake", "Bake a detailed model's textures onto a simplified one",
                         "Casts rays from the input's surface, through a new atlas, to the source (--source, or in a "
                         "chain its newest stage before simplification), and writes one material with one base "
                         "color PNG.",
                         cli::Kind::transform);
    Options options;
    command.addInput();
    command.addOutput();
    command.addSource("The detailed model whose textures are baked");
    command.app()
        .add_option("--size", options.size,
                    "The longest side of the baked texture, in texels (default " + std::to_string(default_size) + ")")
        ->type_name("N")
        ->check(between(16, 16384, "N"));
    command.app()
        .add_option("--samples", options.samples,
                    "Samples per texel along each axis (default " + std::to_string(default_samples) + ")")
        ->type_name("N")
        ->check(between(1, 8, "N"));
    command.app()
        .add_option("--padding", options.padding,
                    "Texels between charts (default " + std::to_string(default_padding) + ")")
        ->type_name("N")
        ->check(between(0, 64, "N"));
    command.addJsonOption();
    command.addTrustedOption();
    command.addWorkspaceOptions();
    return command.run(argc, argv, [&] {
        const std::filesystem::path directory = command.outputDirectory();
        options.read.trusted = command.trusted();
        common::Workspace workspace = command.workspace();
        Report report = rebake(command.input(), command.source(), directory, command.outputStem(), options, workspace,
                               command.outputs(), command.diagnostics());
        if (command.sourceStage()) {
            report.source_stage = command.sourceStage()->text();
        }
        const nlohmann::ordered_json json = toJson(report, command.jsonHeader(), command.diagnostics());
        command.publish(json);
        if (command.json()) {
            std::cout << json.dump(2) << '\n';
        } else {
            printText(std::cout, report);
        }
        return 0;
    });
}

} // namespace
} // namespace meshtinker::rebake

int main(int argc, char** argv) { return meshtinker::rebake::run(argc, argv); }
