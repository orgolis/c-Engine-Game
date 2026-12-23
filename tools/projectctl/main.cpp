// ============================================================================
// projectctl — read and modify a project's gameplay state from outside the
// editor. Exposed as `gws project <subcommand>` (issue #8).
//
// This is the interface that makes the engine agent-drivable. The insight it
// rests on: our project state is TEXT, and every authorable component already
// self-describes through the registry — so an external tool can enumerate and
// edit gameplay data without linking the editor or opening a window. Unity and
// Unreal assistants cannot do this because their project state is opaque binary.
//
// Safety by construction:
//   * operates on FILES, so every change is a diff and shows up in git: a diff
//     of the one line that changed (ecs/gameplay_text.h)
//   * --save is explicit; without it nothing is written and the command is a
//     pure query
//   * an object is addressed by what stays the same between loads: in a scene's
//     .gameplay file its permanent ID (x4556123987) or, when it is the only one
//     of that name, its name; in a saved game its Save Id
//
// Subcommands:
//   list    --load <file> [--json]
//   add     --load <file> --save <file> --entity <id|name> --component <name>
//   remove  --load <file> --save <file> --entity <id|name> --component <name>
//   set     --load <file> --save <file> --entity <id|name> --component <name>
//           --field <name> --value <value>
// ============================================================================
#include "engine/core/assets/permanent_id.h"
#include "engine/core/ecs/gameplay_text.h"
#include "engine/core/ecs/register_all.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace schizo;

namespace {

const char* opt(int argc, char** argv, const char* n, const char* d = nullptr) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], n) == 0) return argv[i + 1];
    return d;
}
bool flag(int argc, char** argv, const char* n) {
    for (int i = 1; i < argc; ++i) if (std::strcmp(argv[i], n) == 0) return true;
    return false;
}
std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; }
    return o;
}

int fail(const std::string& msg) { std::fprintf(stderr, "projectctl: %s\n", msg.c_str()); return 1; }

// The objects of the scene a .gameplay file belongs to: it has no names itself.
struct Named { uint64_t id = 0, parent = 0; std::string name; bool off = false; };
std::vector<Named> scene_of(const std::string& gameplay_file) {
    std::vector<Named> objects;
    const std::string ending = ".gameplay";
    if (!gameplay_file.ends_with(ending)) return objects;
    std::ifstream in(gameplay_file.substr(0, gameplay_file.size() - ending.size()));
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("[ENTITY_")) objects.push_back({});
        else if (objects.empty()) continue;
        else if (line.starts_with("NAME=")) objects.back().name = line.substr(5);
        else if (line.starts_with("ID=")) objects.back().id = gws::assets::read_permanent_id(line.substr(3));
        else if (line.starts_with("PARENT_ID=")) objects.back().parent = gws::assets::read_permanent_id(line.substr(10));
        else if (line.starts_with("ACTIVE=0")) objects.back().off = true;
    }
    // Off is also what is below one that is off.
    std::unordered_map<uint64_t, size_t> at;
    for (size_t i = 0; i < objects.size(); ++i) at.emplace(objects[i].id, i);
    for (bool more = true; more;) {
        more = false;
        for (Named& o : objects)
            if (const auto up = at.find(o.parent); !o.off && o.parent && up != at.end() && objects[up->second].off) o.off = more = true;
    }
    return objects;
}

bool write_file(const std::string& path, const std::string& text) {
    const std::string fresh = path + ".tmp";
    {
        std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
        f << text;
        if (!f.flush()) return false;
    }
    std::error_code ec;
    fs::rename(fresh, path, ec);
    if (ec) fs::remove(fresh, ec);
    return !ec;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: projectctl <list|add|remove|set> --load <file> [...]\n");
        return 2;
    }
    const std::string sub  = argv[1];
    const bool        json = flag(argc, argv, "--json");
    const char*       in   = opt(argc, argv, "--load");
    const char*       out  = opt(argc, argv, "--save");

    ecs::register_all_components();

    if (!in) return fail("--load <file> is required");
    std::ifstream f(in, std::ios::binary);
    if (!f) return fail("no such file (--load)");
    ecs::GameplayText file(std::string{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()});
    f.close();
    if (const std::string why = file.problem(); !why.empty()) return fail(std::string(in) + ": " + why);

    // A scene's file names its objects by permanent ID, or up to 0.9.48 by their
    // place in the scene; a saved game by Save Id.
    const std::vector<Named> scene = scene_of(in);
    const bool by_id = file.permanent_ids();
    const auto key_of = [&](size_t i) { return by_id ? scene[i].id : static_cast<uint64_t>(i); };
    const auto name_of = [&](uint64_t key) {
        for (size_t i = 0; i < scene.size(); ++i) if (key_of(i) == key) return scene[i].name;
        return std::string();
    };
    const auto id_text = [&](uint64_t key) { return (by_id ? "x" : "#") + std::to_string(key); };

    // ------------------------------------------------------------------ list
    if (sub == "list") {
        if (json) std::printf("{\"entities\":[");
        else      std::printf("%zu entities in %s\n", file.objects().size(), in);
        for (size_t i = 0; i < file.objects().size(); ++i) {
            const auto& o = file.objects()[i];
            const std::string name = name_of(o.key);
            if (json) {
                if (file.saved_game()) std::printf("%s{\"save_id\":%llu,", i ? "," : "", static_cast<unsigned long long>(o.key));
                else std::printf("%s{\"id\":\"%s\",\"name\":\"%s\",\"off\":%s,", i ? "," : "", (by_id ? id_text(o.key) : std::to_string(o.key)).c_str(), esc(name).c_str(), o.off ? "true" : "false");
                std::printf("\"components\":[");
                bool first = true;
                for (const auto& c : file.components(o)) { std::printf("%s\"%s\"", first ? "" : ",", esc(c).c_str()); first = false; }
                std::printf("]}");
            } else {
                std::printf("  %s%s%s:", id_text(o.key).c_str(), name.empty() ? "" : (" " + name).c_str(), o.off ? " (off)" : "");
                for (const auto& c : file.components(o)) std::printf(" %s;", c.c_str());
                std::printf("\n");
            }
        }
        if (json) std::printf("]}\n");
        return 0;
    }
    if (sub != "add" && sub != "remove" && sub != "set") return fail("unknown subcommand (expected list, add, remove or set)");

    // Mutating subcommands from here on.
    const char* comp_name = opt(argc, argv, "--component");
    const char* ent_arg   = opt(argc, argv, "--entity");
    if (!comp_name) return fail("--component <name> is required");
    if (!ent_arg)   return fail("--entity <id or name> is required");
    if (!out)       return fail("--save <file> is required for a mutating command "
                                "(nothing is written without it, on purpose)");

    const std::string wanted = ent_arg;
    uint64_t key = 0;
    if (wanted.find_first_not_of("0123456789", wanted.starts_with('x') ? 1 : 0) == std::string::npos) {
        key = std::strtoull(wanted.c_str() + (wanted.starts_with('x') ? 1 : 0), nullptr, 10);
    } else {
        std::vector<uint64_t> with_name;
        for (size_t i = 0; i < scene.size(); ++i) if (scene[i].name == wanted) with_name.push_back(key_of(i));
        if (with_name.empty())
            return fail("no object is called \"" + wanted + "\"" + (scene.empty() ? ". Names are known when the scene file is beside its .gameplay file" : ""));
        if (with_name.size() > 1) {
            std::string all;
            for (uint64_t k : with_name) all += " " + id_text(k);
            return fail("several objects are called \"" + wanted + "\":" + all);
        }
        key = with_name.front();
    }

    const ecs::AuthorableComponent* ct = ecs::find_authorable(comp_name);
    if (!ct) return fail("unknown component '" + std::string(comp_name) + "'. Run `gws docs` for the list.");
    const std::string what = id_text(key) + (name_of(key).empty() ? "" : " " + name_of(key));

    if (!file.find(key)) {
        // An object of the scene that has had no gameplay components so far?
        size_t at = 0;
        while (at < scene.size() && key_of(at) != key) ++at;
        if (at == scene.size()) return fail("there is no object " + id_text(key));
        if (sub != "add") return fail(what + " has no gameplay components");
        std::vector<uint64_t> later;
        for (size_t i = at + 1; i < scene.size(); ++i) later.push_back(key_of(i));
        file.add_object(key, scene[at].off, later);
    }

    std::vector<uint8_t> bytes;
    const bool there = file.read(key, ct->name, bytes);
    if (sub == "add") {
        if (there) { std::printf("already present: %s\n", ct->name); }
        else { file.write(key, ct->name, ecs::default_component_bytes(*ct)); std::printf("added %s to %s\n", ct->name, what.c_str()); }
    } else if (sub == "remove") {
        if (!there) { std::printf("not present: %s\n", ct->name); }
        else { file.remove(key, ct->name); std::printf("removed %s from %s\n", ct->name, what.c_str()); }
    } else {
        const char* field = opt(argc, argv, "--field");
        const char* value = opt(argc, argv, "--value");
        if (!field || !value) return fail("--field and --value are required for `set`");
        if (!there) return fail(what + " does not have that component");
        std::string why;
        if (!ecs::set_component_field(*ct, bytes, field, value, why)) return fail(std::string(ct->name) + ": " + why);
        file.write(key, ct->name, bytes);
        std::printf("set %s.%s = %s on %s\n", ct->name, field, value, what.c_str());
    }

    if (!write_file(out, file.text())) return fail("could not write " + std::string(out));
    std::printf("wrote %s\n", out);
    return 0;
}
