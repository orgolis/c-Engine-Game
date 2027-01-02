#include "project_links.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace gws::assets {
namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string ending(const std::string& rel) {
    const size_t dot = rel.find_last_of("./");
    return dot == std::string::npos || rel[dot] == '/' ? std::string() : lower(rel.substr(dot));
}
std::string folder_of(const std::string& rel) {
    const size_t s = rel.rfind('/');
    return s == std::string::npos ? std::string() : rel.substr(0, s + 1);
}
bool one_of(const std::string& e, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* x) { return e == x; });
}

// A scene's or model's companions that stand beside it, named without a folder.
bool is_companion(const std::string& e) {
    return one_of(e, {".r32", ".splat", ".splat2", ".stack", ".holes", ".flow", ".mask", ".paint", ".mtl", ".bin"});
}
bool is_script_ending(const std::string& e) { return one_of(e, {".cpp", ".cc", ".cs", ".py", ".lua"}); }
// Files that are only loaded because something names them.
bool is_asset(const std::string& e) {
    return one_of(e, {".glb", ".gltf", ".obj", ".fbx", ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".exr", ".ktx2", ".dds",
                      ".wav", ".ogg", ".mp3", ".flac", ".mat", ".prefab", ".ui", ".animgraph", ".seq", ".lgraph", ".vfx",
                      ".ttf", ".otf"}) || is_companion(e);
}
// What can be named.
bool is_named_kind(const std::string& e) { return is_asset(e) || is_script_ending(e) || e == ".scene"; }
// Loaded without being named: everything there is starts from these.
bool is_start(const std::string& rel, const std::string& e) {
    return !is_asset(e) || rel.rfind("config/", 0) == 0;
}
// Texts whose file names mean something. Notes, logs, build files are none of them.
bool is_read(const std::string& e) {
    return !one_of(e, {".md", ".log", ".json", ".yml", ".yaml", ".cmd", ".bat", ".ps1", ".sh", ".bak", ".tmp", ".orig", ".csv", ".html",
                       ".gitignore", ".gitattributes", ".blend", ".blend1", ".psd", ".zip", ".exe", ".dll", ".pdb", ".so", ".a", ".o",
                       ".glb", ".fbx", ".bin", ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".exr", ".ktx2", ".dds", ".wav", ".ogg",
                       ".mp3", ".flac", ".ttf", ".otf", ".r32", ".splat", ".splat2", ".stack", ".holes", ".flow", ".mask", ".paint", ".ctex", ".spv", ""});
}

// Cuts what nobody reads out of a line: a remark at its start, and in code from // on.
bool is_remark(const std::string& line, bool code) {
    const size_t a = line.find_first_not_of(" \t");
    if (a == std::string::npos) return true;
    if (line[a] == '#') return line.compare(a, 8, "#include") != 0;
    return code ? line.compare(a, 2, "//") == 0 || line[a] == '*' : line.compare(a, 2, "//") == 0;
}

// The ends of everything in `s` that reads like a file's name.
template <class F> void each_ending(const std::string& s, F&& f) {
    for (size_t i = s.find('.'); i != std::string::npos; i = s.find('.', i + 1)) {
        size_t e = i + 1;
        while (e < s.size() && std::isalnum(static_cast<unsigned char>(s[e]))) ++e;
        if (e == i + 1 || e - i > 11) continue;
        if (e < s.size() && (s[e] == '.' || s[e] == '_' || s[e] == '(' || s[e] == '/' || s[e] == '\\')) continue;
        if (is_named_kind(lower(s.substr(i, e - i)))) f(e);
    }
}

std::string clean(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    for (size_t d; (d = p.find("//")) != std::string::npos;) p.erase(d, 1);
    while (p.rfind("./", 0) == 0) p.erase(0, 2);
    // a/b/../c -> a/c
    for (size_t d; (d = p.find("/../")) != std::string::npos && d > 0;) {
        const size_t b = p.rfind('/', d - 1);
        p.erase(b == std::string::npos ? 0 : b + 1, d + 4 - (b == std::string::npos ? 0 : b + 1));
    }
    return p;
}
std::string without_percent(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else o += s[i];
    }
    return o;
}
bool is_absolute(const std::string& p) {
    return (p.size() > 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && p[2] == '/') || (!p.empty() && p[0] == '/');
}

bool read_text(const fs::path& p, std::string& out) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > 64ull * 1024 * 1024) return false;
    std::ifstream f(p, std::ios::binary);
    char head[1024];
    f.read(head, sizeof head);
    if (std::memchr(head, 0, static_cast<size_t>(f.gcount()))) return false;
    f.clear();
    f.seekg(0);
    out.resize(static_cast<size_t>(size));
    f.read(out.data(), static_cast<std::streamsize>(size));
    out.resize(static_cast<size_t>(f.gcount()));
    return true;
}

// The whole project by name, asked without minding capitals.
struct Files {
    std::unordered_map<std::string, std::string> by_lower;   // -> as it is on the disk
    std::unordered_map<std::string, uint64_t>    bytes;
    std::vector<fs::path> also;

    // The file that `said` in `from` means, or "". `elsewhere`: it is in one of `also`.
    std::string find(const std::string& said, const std::string& from, bool& elsewhere) const {
        elsewhere = false;
        if (auto it = by_lower.find(lower(said)); it != by_lower.end()) return it->second;
        const std::string beside = clean(folder_of(from) + said);
        if (auto it = by_lower.find(lower(beside)); it != by_lower.end()) return it->second;
        std::error_code ec;
        for (const auto& a : also)
            if (fs::is_regular_file(a / fs::path(said), ec)) { elsewhere = true; return said; }
        return {};
    }
};

}  // namespace

std::vector<Mention> mentions_in(const std::string& text, const std::string& kind) {
    std::vector<Mention> out;
    const bool script = is_script_ending(kind);
    int number = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('.') == std::string::npos || is_remark(line, script)) continue;
        // What an object is called is no file, whatever it looks like.
        if (line.rfind("NAME=", 0) == 0) continue;
        each_ending(line, [&](size_t e) {
            // Back to where the name can have begun at the earliest: spaces are allowed in it.
            const char* stops = script ? "\"'" : "\"'=|,;\t<>";
            size_t b = e;
            while (b > 0 && !std::strchr(stops, line[b - 1])) --b;
            if (!script && e < line.size() && line[e] == '=') return;   // LAYER.1.MASK=spine: a key
            if (script && (b == 0 || e >= line.size() || !std::strchr("\"'", line[e]))) return;   // no whole text
            while (b < e && line[b] == ' ') ++b;
            std::string path = clean(line.substr(b, e - b));
            if (path.size() < 5 || (path.find(':') != std::string::npos && !is_absolute(path))) return;   // http://, engine:...
            Mention m;
            m.line = number;
            m.path = kind == ".gltf" ? without_percent(path) : path;
            m.in_script = script;
            out.push_back(std::move(m));
        });
    }
    return out;
}

ProjectLinks check_links(const fs::path& project, const LinkOptions& options) {
    ProjectLinks result;
    Files files;
    files.also = options.also;
    std::vector<std::string> order;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(project, fs::directory_options::skip_permission_denied, ec), last; it != last; it.increment(ec)) {
        if (ec) break;
        const std::string rel = it->path().lexically_relative(project).generic_string();
        const std::string name = it->path().filename().string();
        const bool folder = it->is_directory(ec);
        if (folder) {
            if (name[0] == '.' || name == "cooked" || name == "build" || name == "art_source" || (options.skip && options.skip(rel, true)))
                it.disable_recursion_pending();
            continue;
        }
        if (name[0] == '.' || (options.skip && options.skip(rel, false))) continue;
        files.by_lower[lower(rel)] = rel;
        files.bytes[rel] = it->file_size(ec);
        order.push_back(rel);
    }
    std::sort(order.begin(), order.end());

    std::unordered_map<std::string, std::vector<std::string>> names;   // file -> the files it names
    std::vector<std::string> begun;   // the starts of names a script puts together while it runs
    for (const auto& rel : order) {
        const std::string e = ending(rel);
        std::string text;
        if (!is_read(e) || !read_text(project / fs::path(rel), text)) continue;
        ++result.files;
        auto& mine = names[rel];
        std::set<std::string> said;
        for (Mention& m : mentions_in(text, e)) {
            m.file = rel;
            if (m.in_script)   // "stone_%d.glb"
                if (const size_t hole = m.path.find('%'); hole != std::string::npos) {
                    if (hole > 4) begun.push_back(lower(m.path.substr(0, hole)));
                    continue;
                }
            // "icon assets/icons/a.png", "texture assets/my fire.png 4 4": the longest reading there is.
            bool elsewhere = false;
            std::string found, as_said;
            for (size_t b = 0; b != std::string::npos && found.empty(); ) {
                as_said = m.path.substr(b);
                if (is_absolute(as_said)) break;
                found = files.find(as_said, rel, elsewhere);
                const size_t space = m.path.find(' ', b);
                b = space == std::string::npos ? std::string::npos : m.path.find_first_not_of(' ', space);
            }
            if (!found.empty()) {
                ++result.mentions;
                if (!elsewhere) {
                    mine.push_back(found);
                    if (found != as_said && found != clean(folder_of(rel) + as_said)) m.state = Mention::State::OtherCase;
                }
                if (m.state == Mention::State::Found) continue;
                m.path = as_said;
            } else {
                // Nothing there: what was meant is the last word, or from the word on that begins with a folder there is.
                size_t from = m.path.rfind(' ') == std::string::npos ? 0 : m.path.rfind(' ') + 1;
                for (size_t b = 0; b < m.path.size();) {
                    const size_t slash = m.path.find('/', b), space = m.path.find(' ', b);
                    if (slash != std::string::npos && slash < space) {
                        const std::string first = m.path.substr(b, slash - b);
                        if (is_absolute(m.path.substr(b)) || fs::is_directory(project / first, ec)) { from = b; break; }
                    }
                    if (space == std::string::npos) break;
                    b = space + 1;
                }
                m.path.erase(0, from);
                // A bare name is a file only where companions are named; "player.png" in a sentence is none.
                if (m.path.find('/') == std::string::npos && !is_companion(ending(m.path))) continue;
                ++result.mentions;
                m.state = is_absolute(m.path) ? Mention::State::Outside : Mention::State::Missing;
            }
            if (said.insert(m.path).second) result.broken.push_back(std::move(m));
        }
        if (is_script_ending(e)) {
            // "assets/models/stone_" + number: everything that begins like this may be meant.
            for (size_t a = text.find('"'); a != std::string::npos;) {
                const size_t z = text.find_first_of("\"\n", a + 1);
                if (z == std::string::npos) break;
                const std::string t = clean(text.substr(a + 1, z - a - 1));
                if (text[z] == '"' && t.find('/') != std::string::npos && t.size() > 4 && ending(t).empty() && t.find(' ') == std::string::npos)
                    begun.push_back(lower(t));
                a = text.find('"', z + 1);
            }
        }
    }

    // What is reached from the files that are read without being named.
    std::unordered_set<std::string> reached;
    std::vector<std::string> next;
    const auto reach = [&](const std::string& f) { if (reached.insert(f).second) next.push_back(f); };
    for (const auto& rel : order)
        if (is_start(rel, ending(rel))) reach(rel);
    std::sort(begun.begin(), begun.end());
    begun.erase(std::unique(begun.begin(), begun.end()), begun.end());
    for (const auto& rel : order) {
        const std::string l = lower(rel);
        for (const auto& b : begun)
            if (l.rfind(b, 0) == 0) { reach(rel); break; }
    }
    // Files that belong to another by their name: player@run.glb to player.glb, stone.glb.import to stone.glb,
    // and hello.de.wav, the same sound in another language, to hello.wav.
    std::unordered_map<std::string, std::vector<std::string>> beside;
    for (const auto& rel : order) {
        const std::string dir = folder_of(rel), name = rel.substr(dir.size());
        const size_t cut = name.find('@');
        beside[dir + name.substr(0, cut != std::string::npos ? cut : name.find('.'))].push_back(rel);
    }
    while (!next.empty()) {
        const std::string f = std::move(next.back());
        next.pop_back();
        if (auto it = names.find(f); it != names.end()) for (const auto& n : it->second) reach(n);
        const std::string dir = folder_of(f), name = f.substr(dir.size());
        if (auto it = beside.find(dir + name.substr(0, name.find_first_of("@."))); it != beside.end())
            for (const auto& n : it->second)
                if (n.find('@', dir.size()) != std::string::npos || n.rfind(f + ".", 0) == 0 ||
                    (one_of(ending(f), {".wav", ".ogg", ".mp3", ".flac"}) && ending(n) == ending(f))) reach(n);
    }
    for (const auto& rel : order)
        if (!reached.count(rel)) result.unused.push_back({rel, files.bytes[rel]});
    std::stable_sort(result.unused.begin(), result.unused.end(), [](const UnusedFile& a, const UnusedFile& b) { return a.bytes > b.bytes; });
    return result;
}

std::string in_words(const Mention& m) {
    const char* what = m.state == Mention::State::Missing   ? " is missing"
                     : m.state == Mention::State::OtherCase ? " is written with other capitals than the file has (not found on Linux)"
                     : m.state == Mention::State::Outside   ? " is a place on this computer, not in the project"
                                                            : " is there";
    return m.file + ", line " + std::to_string(m.line) + ": " + m.path + what;
}

}  // namespace gws::assets
