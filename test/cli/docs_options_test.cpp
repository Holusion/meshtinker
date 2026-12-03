// The documentation's option tables follow `--help` (AGENTS.md, "Command-line
// conventions"). Each command's page, docs/<command>.md, has a table of its own
// options under `## Options`, and docs/commands.md one of the options every
// command shares under `## Common options`: rows whose first cell starts with an
// option in backquotes. Every option `--help`
// lists must have a row in one of the two, every row of a command's table must
// be one of its options, and a default `--help` gives, `(default X)`, must
// appear in the row. The README's usage block is the start of the wrapper's
// `--help`, up to its list of commands.

#include "meshtinker/common/process.hpp"
#include "support/check.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace {

const fs::path& repository() {
    static const fs::path root = fs::path(MESHTINKER_TEST_DATA).parent_path().parent_path();
    return root;
}

std::string trimTrailingNewlines(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

std::optional<std::string> readFile(const fs::path& path) {
    std::ifstream stream(path);
    if (!stream) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << stream.rdbuf();
    return text.str();
}

// Option rows of the table under a page's `## <heading>`, by long option name:
// the whole row.
std::map<std::string, std::string> optionRows(const std::string& page, const std::string& heading) {
    static const std::regex row(R"(^\| *`-[^|]*\|.*$)");
    static const std::regex name(R"(--([a-z0-9-]+))");
    std::map<std::string, std::string> rows;
    std::istringstream lines(page);
    std::string line;
    bool in_section = false;
    while (std::getline(lines, line)) {
        if (line.rfind("## ", 0) == 0) {
            in_section = line == "## " + heading;
            continue;
        }
        if (!in_section || !std::regex_match(line, row)) {
            continue;
        }
        const std::string first = line.substr(1, line.find('|', 1) - 1);
        for (std::sregex_iterator it(first.begin(), first.end(), name), end; it != end; ++it) {
            rows[(*it)[1].str()] = line;
        }
    }
    return rows;
}

// Options `--help` lists, by long name, with the default it gives, if any.
std::map<std::string, std::optional<std::string>> helpOptions(const std::string& help) {
    static const std::regex option(R"(^ +(?:-[a-zA-Z], +)?--([a-z0-9-]+)(.*)$)");
    static const std::regex fallback(R"(\(default ([^:)][^)]*)\))");
    std::map<std::string, std::string> descriptions;
    std::istringstream lines(help.substr(help.find("\nOPTIONS:")));
    std::string line;
    std::string current;
    while (std::getline(lines, line)) {
        std::smatch match;
        if (std::regex_match(line, match, option)) {
            current = match[1].str();
            descriptions[current] = match[2].str();
        } else if (!current.empty() && line.find_first_not_of(' ') != std::string::npos) {
            descriptions[current] += " " + line;
        }
    }
    std::map<std::string, std::optional<std::string>> options;
    for (const auto& [name, description] : descriptions) {
        const std::string text = std::regex_replace(description, std::regex(" +"), " ");
        std::smatch match;
        options[name] = std::regex_search(text, match, fallback) ? std::optional(match[1].str()) : std::nullopt;
    }
    return options;
}

void fail(const std::string& message) {
    meshtinker::test::fail(message, __FILE__, __LINE__);
}

} // namespace

TEST_CASE(readme_usage_matches_wrapper_help) {
    const fs::path program = fs::path(MESHTINKER_BUILD_DIR) / "meshtinker";
    const auto help = meshtinker::common::captureOutput(program, {"meshtinker", "--help"});
    CHECK(help.has_value());
    const auto readme = readFile(repository() / "README.md");
    CHECK(readme.has_value());
    if (!help || !readme) {
        return;
    }
    const std::string expected = trimTrailingNewlines(help->substr(0, help->find("\nCommands:")));
    const std::string marker = "```console\n$ meshtinker --help\n";
    const std::size_t start = readme->find(marker);
    if (start == std::string::npos) {
        fail("README has no `$ meshtinker --help` block");
        return;
    }
    const std::size_t body = start + marker.size();
    const std::string block = trimTrailingNewlines(readme->substr(body, readme->find("```", body) - body));
    if (block != expected) {
        fail("README's `$ meshtinker --help` block is out of date. Replace it with:\n" + expected);
    }
}

TEST_CASE(docs_option_tables_match_help) {
    const fs::path build(MESHTINKER_BUILD_DIR);
    const auto common_page = readFile(repository() / "docs" / "commands.md");
    CHECK(common_page.has_value());
    const std::map<std::string, std::string> common = optionRows(common_page.value_or(""), "Common options");
    std::set<std::string> common_used;
    for (const auto& entry : fs::directory_iterator(build)) {
        const std::string file = entry.path().filename().string();
        if (file.rfind("meshtinker-", 0) != 0 || !meshtinker::common::isExecutableFile(entry.path())) {
            continue;
        }
        const std::string command = file.substr(11);
        const auto help = meshtinker::common::captureOutput(entry.path(), {file, "--help"});
        CHECK(help.has_value());
        const fs::path page_path = repository() / "docs" / (command + ".md");
        const auto page = readFile(page_path);
        if (!help) {
            continue;
        }
        if (!page) {
            fail("`" + command + "` has no page: docs/" + command + ".md");
            continue;
        }
        const std::map<std::string, std::string> own = optionRows(*page, "Options");
        const auto options = helpOptions(*help);
        for (const auto& [name, fallback] : options) {
            const std::string* row = nullptr;
            if (const auto it = own.find(name); it != own.end()) {
                row = &it->second;
            } else if (const auto shared = common.find(name); shared != common.end()) {
                row = &shared->second;
                common_used.insert(name);
            } else {
                fail("docs/" + command + ".md has no row for `--" + name + "` in its options table");
                continue;
            }
            if (fallback && row->find(*fallback) == std::string::npos) {
                fail("The row for `" + command + " --" + name + "` doesn't give its default, " + *fallback);
            }
        }
        for (const auto& [name, row] : own) {
            if (options.count(name) == 0) {
                fail("docs/" + command + ".md documents `--" + name + "`, which `" + command + " --help` doesn't list");
            }
        }
    }
    for (const auto& [name, row] : common) {
        if (common_used.count(name) == 0) {
            fail("docs/commands.md documents `--" + name + "`, which no command takes");
        }
    }
}
