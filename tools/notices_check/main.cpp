// ============================================================================
// notices_check: whoever gets the Engine, or a game made with it, gets the licence
// of everything in it.
//
// THIRD_PARTY_NOTICES.md is the one file that travels with every package and every
// exported game. Its last part, the licence texts, is made from the licence files in
// third_party/ -- by this program, with --write. Here the same part is made again and
// compared: a component that was added, or came in a new version, cannot be forgotten.
//
//   notices_check [root of the source]           what is missing?
//   notices_check --write [root of the source]   makes the texts again
// ============================================================================
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr const char* kTexts = "\n## The licences\n";
constexpr const char* kFence = "````";     // no licence text has it

// Folders in third_party with code that was written for the Engine: no licence to pass on.
const std::vector<std::string> kOurOwn = {"glad", "tinygltf"};

int failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// Without \r and without blanks at the end of a line: git may have changed the one, an
// editor the other.
std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string out, line;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        out += line + "\n";
    }
    return out;
}

std::string without_blank_ends(std::string s) {
    while (s.compare(0, 1, "\n") == 0) s.erase(0, 1);
    while (s.size() > 1 && s.compare(s.size() - 2, 2, "\n\n") == 0) s.pop_back();
    return s;
}

// LICENSE, LICENSE.md, copying.txt, COPYING.RUNTIME, NOTICE ...
std::vector<fs::path> licence_files(const fs::path& folder) {
    std::vector<fs::path> found;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        std::string name = e.path().filename().string();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (e.is_regular_file(ec) && (name.rfind("licen", 0) == 0 || name.rfind("copying", 0) == 0 || name.rfind("notice", 0) == 0))
            found.push_back(e.path());
    }
    std::sort(found.begin(), found.end());
    return found;
}

struct Component {
    std::string name;     // "Jolt Physics"
    std::string folder;   // "JoltPhysics", in third_party
};

// The rows of the table: | **Jolt Physics** | MIT | ... | `third_party/JoltPhysics` | ... |
std::vector<Component> components_in(const std::string& notices) {
    const std::string place = "`third_party/";
    std::vector<Component> rows;
    std::istringstream in(notices);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("| **", 0) != 0) continue;
        Component c;
        c.name = line.substr(4, line.find("**", 4) - 4);
        if (const auto at = line.find(place); at != std::string::npos)
            c.folder = line.substr(at + place.size(), line.find('`', at + place.size()) - at - place.size());
        rows.push_back(std::move(c));
    }
    return rows;
}

std::string texts_of(const fs::path& root, const std::vector<Component>& components) {
    std::string out;
    for (const Component& c : components) {
        out += "\n### " + c.name + "\n";
        for (const fs::path& f : licence_files(root / "third_party" / c.folder))
            out += "\n`third_party/" + c.folder + "/" + f.filename().string() + "`\n\n" + kFence + "text\n" +
                   without_blank_ends(text_of(f)) + kFence + "\n";
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    const bool write = argc > 1 && std::strcmp(argv[1], "--write") == 0;
    const fs::path root = argc > (write ? 2 : 1) ? fs::path(argv[argc - 1]) : fs::current_path();
    std::printf("=== notices_check ===\n\n");

    const fs::path file = root / "THIRD_PARTY_NOTICES.md";
    const std::string notices = text_of(file);
    const auto cut = notices.find(kTexts);
    check(cut != std::string::npos, "THIRD_PARTY_NOTICES.md is there and has a part \"The licences\"");
    if (cut == std::string::npos) return 1;

    const auto components = components_in(notices.substr(0, cut));
    check(!components.empty(), "it has a table with " + std::to_string(components.size()) + " components");
    for (const Component& c : components)
        if (c.folder.empty() || licence_files(root / "third_party" / c.folder).empty())
            check(false, c.name + " has no licence file" + (c.folder.empty() ? ": its row names no folder" : " in third_party/" + c.folder));

    std::error_code ec;
    for (const auto& e : fs::directory_iterator(root / "third_party", ec)) {
        const std::string folder = e.path().filename().string();
        if (!e.is_directory(ec) || std::find(kOurOwn.begin(), kOurOwn.end(), folder) != kOurOwn.end()) continue;
        if (std::none_of(components.begin(), components.end(), [&](const Component& c) { return c.folder == folder; }))
            check(false, "third_party/" + folder + " has no row in the table");
    }

    const std::string head = notices.substr(0, cut + std::strlen(kTexts)), want = head + texts_of(root, components);
    if (write && failures == 0) {
        std::ofstream(file, std::ios::binary) << want;
        std::printf("  written: %s\n", file.string().c_str());
        return 0;
    }
    check(notices == want, "every licence text in third_party stands in it word for word");
    if (notices != want) {
        std::istringstream a(notices), b(want);
        std::string has, wants;
        for (int line = 1; ; ++line) {
            const bool more = static_cast<bool>(std::getline(a, has)), more_wanted = static_cast<bool>(std::getline(b, wants));
            if (more && more_wanted && has == wants) continue;
            std::printf("       line %d is   \"%s\"\n       it should be \"%s\"\n       To make the texts again: notices_check --write\n",
                        line, more ? has.c_str() : "(the end)", more_wanted ? wants.c_str() : "(the end)");
            break;
        }
    }

    // TinyUSDZ's file only names the Apache licence, the runtime of GCC only its exception from the GPL.
    check(want.find("TERMS AND CONDITIONS FOR USE, REPRODUCTION, AND DISTRIBUTION") != std::string::npos &&
              want.find("GNU GENERAL PUBLIC LICENSE\n") != std::string::npos,
          "the whole Apache License 2.0 and the whole GPL 3.0 stand in it");

    // Who makes packages and games. (export_check looks into a game that the Windows exporter has made.)
    for (const char* maker : {"editor/CMakeLists.txt", ".github/workflows/package-linux.yml", "tools/export_game_linux.sh",
                              "tools/export_game_windows_cross.sh"})
        check(text_of(root / maker).find("THIRD_PARTY_NOTICES.md") != std::string::npos, std::string(maker) + " sends it along");

    std::printf("\n%s notices_check\n", failures ? "FAIL" : "OK  ");
    return failures ? 1 : 0;
}
