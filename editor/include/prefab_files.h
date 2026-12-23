#pragma once

// ============================================================================
// The prefab files of a project: which there are, and what a new one is called.
// Saving, placing and editing them in the editor is in prefabs.h.
// ============================================================================

#include "asset_file_ops.h"   // assetops::is_reserved_stem

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace schizo::editor {

/// Where Save as Prefab puts them.
inline constexpr const char* kPrefabFolder = "assets/prefabs";

/// The file for an object with this name, without its ending. A name is any text:
/// "Light #2" and "a/b" are names of objects and not of files.
inline std::string prefab_file_name(const std::string& object) {
    std::string name;
    for (const char c : object) {
        const auto u = static_cast<unsigned char>(c);
        const bool ok = std::isalnum(u) || u >= 0x80 || c == '_' || c == '-' || c == ' ';   // 0x80: a letter of another language
        name += ok ? c : '_';
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) name = "Prefab";
    if (assetops::is_reserved_stem(name)) name += '_';
    return name;
}

struct PrefabFile {
    std::string label;   // "Guard"; one from another folder with that folder: "enemies/Orc". No two are the same
    std::string path;    // from the project's folder: "assets/prefabs/Guard.prefab"
};

/// All of a project's, by their labels: anywhere in `assets`, and in `prefabs`, where the
/// Inspector put them up to 0.9.49.
inline std::vector<PrefabFile> find_prefabs(const std::filesystem::path& project) {
    namespace fs = std::filesystem;
    std::vector<PrefabFile> found;
    for (const char* folder : {"assets", "prefabs"}) {
        std::error_code ec, ignored;
        for (fs::recursive_directory_iterator at(project / folder, fs::directory_options::skip_permission_denied, ec), end;
             !ec && at != end; at.increment(ec)) {
            if (at->path().extension() != ".prefab" || !at->is_regular_file(ignored)) continue;
            const auto relative = at->path().lexically_relative(project).generic_u8string();
            PrefabFile f{{}, std::string(relative.begin(), relative.end())};
            f.label = f.path.substr(0, f.path.size() - std::string(".prefab").size());
            for (const std::string known : {"assets/prefabs/", "assets/"})
                if (f.label.compare(0, known.size(), known) == 0) { f.label.erase(0, known.size()); break; }
            found.push_back(std::move(f));
        }
    }
    const auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    std::map<std::string, int> named;
    for (const PrefabFile& f : found) ++named[lower(f.label)];
    for (PrefabFile& f : found)
        if (named[lower(f.label)] > 1) f.label = f.path.substr(0, f.path.size() - std::string(".prefab").size());
    std::sort(found.begin(), found.end(), [&](const PrefabFile& a, const PrefabFile& b) {
        const std::string la = lower(a.label), lb = lower(b.label);
        return la != lb ? la < lb : a.path < b.path;
    });
    return found;
}

}  // namespace schizo::editor
