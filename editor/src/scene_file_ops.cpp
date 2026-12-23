#include "scene_file_ops.h"

#include "save_files.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace schizo::editor {

namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

bool ends_with(std::string_view s, std::string_view end) {
    return s.size() >= end.size() && s.substr(s.size() - end.size()) == end;
}

std::string read_whole(const fs::path& p, bool* ok = nullptr) {
    std::ifstream in(p, std::ios::binary);
    if (ok) *ok = in.is_open();
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The endings of the data files a scene's text names.
bool is_data_name(std::string_view s) {
    static constexpr std::array<std::string_view, 8> kEndings = {".r32", ".splat", ".splat2", ".stack", ".holes", ".flow", ".paint", ".mask"};
    return s.find_first_of("/\\") == std::string_view::npos &&
           std::any_of(kEndings.begin(), kEndings.end(), [&](std::string_view e) { return s.size() > e.size() && ends_with(s, e); });
}

// Calls `f` for each data file named in a scene's text and puts what it returns
// in its place. A name is the whole value of a line of a terrain, or one of the
// fields of a biome or a plant layer, which '|' separates.
template <class F>
std::string with_names(const std::string& text, F&& f) {
    std::string out;
    out.reserve(text.size());
    std::size_t line = 0;
    while (line < text.size()) {
        const std::size_t end = std::min(text.find_first_of("\r\n", line), text.size());
        const std::string_view key(text.data() + line, std::min(text.find('=', line), end) - line);
        std::size_t from = line + key.size();
        out += key;
        if (from < end && (key.rfind("TERRAIN", 0) == 0 || key.rfind("BIOME", 0) == 0 || key.rfind("FOLIAGE", 0) == 0)) {
            while (from < end) {
                out += text[from++];                        // the '=' or the '|' before the field
                const std::size_t to = std::min(text.find('|', from), end);
                const std::string_view field(text.data() + from, to - from);
                if (is_data_name(field)) out += f(std::string(field));
                else                     out += field;
                from = to;
            }
        }
        const std::size_t next = std::min(text.find_first_not_of("\r\n", end), text.size());
        out.append(text, from, next - from);
        line = next;
    }
    return out;
}

std::set<std::string> names_in(const std::string& text) {
    std::set<std::string> names;
    with_names(text, [&](std::string n) { names.insert(n); return n; });
    return names;
}

// What the other scenes and prefabs in the folder name.
std::set<std::string> names_of_others(const fs::path& scene) {
    std::set<std::string> names;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(scene.parent_path().empty() ? fs::path(".") : scene.parent_path(), ec))
        if (is_scene_file(e.path()) && e.path().filename() != scene.filename() && e.is_regular_file(ec)) names.merge(names_in(read_whole(e.path())));
    return names;
}

// "terrain_0.r32" of "north.scene.terrain_0.r32".
std::string without_scene(const std::string& name) {
    for (const char* mark : {".scene.", ".prefab."})
        if (const std::size_t at = name.rfind(mark); at != std::string::npos) return name.substr(at + std::string_view(mark).size());
    return name;
}

bool same_file(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

// The files of `scene` that nobody else needs.
void remove_files(const std::vector<fs::path>& files, const std::set<std::string>& others) {
    for (std::size_t i = files.size(); i-- > 0;) {          // the scene itself last
        if (others.count(utf8(files[i].filename()))) continue;
        std::error_code ec;
        fs::remove(files[i], ec);
        if (ec) spdlog::warn("[scene files] {} could not be deleted: {}", utf8(files[i]), ec.message());
    }
}

}  // namespace

bool is_scene_file(const fs::path& p) {
    std::string ext = utf8(p.extension());
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".scene" || ext == ".prefab";
}

std::vector<fs::path> files_of_scene(const fs::path& scene) {
    std::vector<fs::path> files = {scene};
    const fs::path dir = scene.parent_path();
    const std::string prefix = utf8(scene.filename()) + ".";
    std::error_code ec;
    std::set<std::string> own, scenes;                      // `north.scene.old.scene` is another scene, with files of its own
    for (const auto& e : fs::directory_iterator(dir.empty() ? fs::path(".") : dir, ec)) {
        const std::string name = utf8(e.path().filename());
        if (name.rfind(prefix, 0) != 0 || !e.is_regular_file(ec) || ends_with(name, ".tmp")) continue;
        (is_scene_file(e.path()) ? scenes : own).insert(name);
    }
    for (const std::string& s : scenes) std::erase_if(own, [&](const std::string& n) { return n.rfind(s + ".", 0) == 0; });
    for (const std::string& n : names_in(read_whole(scene)))
        if (fs::is_regular_file(dir / scene::disk_path(n), ec)) own.insert(n);
    for (const std::string& n : own) files.push_back(dir / scene::disk_path(n));
    return files;
}

bool scene_name_is_free(const fs::path& p) {
    std::error_code ec;
    if (fs::exists(p, ec)) return false;
    const std::string prefix = utf8(p.filename()) + ".";
    for (const auto& e : fs::directory_iterator(p.parent_path().empty() ? fs::path(".") : p.parent_path(), ec))
        if (utf8(e.path().filename()).rfind(prefix, 0) == 0) return false;
    return true;
}

bool transfer_scene(const fs::path& from, const fs::path& to, bool move) {
    if (from == to) return true;
    if (same_file(from, to)) {                              // `North` -> `north`: on Windows both name one file
        fs::path between;
        for (int i = 1; i < 100; ++i) {
            between = to.parent_path() / scene::disk_path(utf8(to.stem()) + "_" + std::to_string(i) + utf8(to.extension()));
            if (scene_name_is_free(between)) break;
        }
        if (!scene_name_is_free(between) || !transfer_scene(from, between, true)) return false;
        if (transfer_scene(between, to, true)) return true;
        transfer_scene(between, from, true);                // back to what it was
        return false;
    }

    bool readable = false;
    const std::string text = read_whole(from, &readable);
    if (!readable) { spdlog::error("[scene files] {} cannot be read", utf8(from)); return false; }

    // Old name -> new name, for every file but the scene.
    const std::string old_prefix = utf8(from.filename()) + ".", new_prefix = utf8(to.filename()) + ".";
    const std::vector<fs::path> files = files_of_scene(from);
    std::map<std::string, std::string> renamed;
    std::set<std::string> taken;
    for (std::size_t i = 1; i < files.size(); ++i) {
        const std::string name = utf8(files[i].filename());
        const std::string rest = name.rfind(old_prefix, 0) == 0 ? name.substr(old_prefix.size()) : without_scene(name);
        std::string next = new_prefix + rest;
        for (int n = 2; !taken.insert(next).second; ++n) next = new_prefix + std::to_string(n) + "_" + rest;
        renamed[name] = next;
    }

    scene::SaveFiles out;
    const auto beside = [&](const std::string& name) { return utf8(to.parent_path() / scene::disk_path(name)); };
    out.open(utf8(to), std::ios::binary) << with_names(text, [&](const std::string& n) { const auto it = renamed.find(n); return it == renamed.end() ? n : it->second; });
    for (std::size_t i = 1; i < files.size(); ++i) {
        const std::string bytes = read_whole(files[i], &readable);
        if (!readable) { spdlog::error("[scene files] {} cannot be read", utf8(files[i])); return false; }
        out.write(beside(renamed[utf8(files[i].filename())]), {{bytes.data(), bytes.size()}});
    }
    if (!out.commit()) { spdlog::error("[scene files] {} not {}: {}", utf8(from), move ? "moved" : "copied", out.error()); return false; }
    if (move) remove_files(files, names_of_others(from));
    spdlog::info("[scene files] {} {} to {} with {} more file(s)", utf8(from), move ? "moved" : "copied", utf8(to), files.size() - 1);
    return true;
}

bool delete_scene(const fs::path& scene) {
    remove_files(files_of_scene(scene), names_of_others(scene));
    std::error_code ec;
    return !fs::exists(scene, ec);
}

std::string path_after_move(const std::string& path, const fs::path& from, const fs::path& to) {
    if (path.empty()) return path;
    std::error_code ec;
    const fs::path p = fs::weakly_canonical(scene::disk_path(path), ec), was = fs::weakly_canonical(from, ec);
    const auto same = [](const fs::path& a, const fs::path& b) {
#ifdef _WIN32
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
        return a == b;
#endif
    };
    auto pi = p.begin();
    for (const fs::path& part : was)
        if (pi == p.end() || !same(*pi++, part)) return path;
    fs::path now = to;
    for (; pi != p.end(); ++pi) now /= *pi;
    return scene::disk_path(path).is_relative() ? utf8(fs::proximate(now, ec)) : utf8(now);
}

}  // namespace schizo::editor
