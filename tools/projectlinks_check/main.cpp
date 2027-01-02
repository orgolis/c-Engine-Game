// The check of a project's files (engine/core/assets/project_links.h): one broken name of each
// kind of file, names that are fine however they are written, and files nobody names.
#include "project_links.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace gws::assets;

static int g_failed = 0;
static void check(const char* what, bool ok) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++g_failed;
}

static fs::path g_dir;
static void put(const std::string& rel, const std::string& text = "x") {
    fs::create_directories((g_dir / rel).parent_path());
    std::ofstream(g_dir / rel, std::ios::binary) << text;
}

int main() {
    g_dir = fs::temp_directory_path() / "gws_projectlinks_check";
    std::error_code ec;
    fs::remove_all(g_dir, ec);

    for (const char* f : {"assets/models/stone.glb", "assets/models/player.glb", "assets/models/player@run.glb", "assets/models/old.glb",
                          "assets/textures/my stone.png", "assets/textures/only_old.png", "assets/icons/a.png", "assets/fx/fire.png",
                          "assets/built/part_1.glb", "assets/built/part_2.glb", "assets/told/part_7.glb", "scenes/terrain_1.r32", "assets/g/tex one.png",
                          "assets/sound/Call.wav", "assets/sound/Call.de.wav", "assets/g/g.bin"})
        put(f);
    put("project.schizo", "name = Test\ndefault_scene = scenes/gone.scene\n");
    put("scenes/a.scene",
        "VERSION=3\nNAME=plate.obj\nMESH_PATH=assets/models/stone.glb\nMESH_PATH=assets/models/gone.glb\nSKINNED_PATH=assets\\models\\player.glb\n"
        "TERRAIN_HEIGHTS=terrain_1.r32\nTERRAIN_SPLAT=terrain_1.splat\nSCRIPT_PARAM=hud=ui/gone.ui\nAUDIO_SRC_CLIP=assets/sound/call.wav\n"
        "MESH_RENDERER_MATERIAL=C:/Users/somebody/stone.mat\nMESH_RENDERER_MATERIAL=assets/stone.mat\nPREFAB=assets/a.prefab\r\n"
        "SCRIPT_PATH=assets/scripts/s.cpp\nSCRIPT_PATH=testgame/g.lgraph\nSEQUENCE=assets/s.seq\nSKINNED_GRAPH=assets/p.animgraph\nMESH_PATH=assets/g/g.gltf\n");
    put("assets/stone.mat", "ALBEDO_MAP=assets/textures/my stone.png\nNORMAL_MAP=assets/textures/gone one.png\n");
    put("assets/old.mat", "ALBEDO_MAP=assets/textures/only_old.png\n");
    put("assets/a.prefab", "MESH_PATH=assets/models/gone_too.glb\n");
    put("assets/p.animgraph", "LAYER.1.MASK=spine\nCLIP=assets/models/gone_clip.glb\n");
    put("assets/s.seq", "sound assets/sound/gone.wav\n");
    put("assets/g/g.gltf", "{\"images\":[{\"uri\":\"tex%20one.png\"},{\"uri\":\"lost/tex.png\"}],\"buffers\":[{\"uri\":\"g.bin\"}]}");
    put("testgame/g.lgraph", "pin\t2\tFile\tstring\tui/gone_graph.ui\n");
    put("ui/hud.ui", "# the file ui/remark.ui is no name\nlabel text=\"see player.png <icon=assets/icons/a.png>\" x=0.5\nimage src=assets/icons/gone.png\n");
    put("config/game.ini", "hud_ui=ui/hud.ui\nhide=ui/hud.ui,ui/gone_ini.ui\n");
    put("assets/gameplay/x.items", "item a\n  icon assets/icons/a.png\n  layer flames count 6 texture assets/fx/fire.png 4 4 16\n  model assets/models/gone_item.glb\n");
    put("assets/scripts/s.cpp",
        "#include \"a.h\"\n// \"assets/remark.glb\"\nauto a = model((\"assets/built/part_\" + n + \".glb\").c_str());\n"
        "snprintf(b, 9, \"assets/told/part_%d.glb\", 7);\nopen(\"assets/models/gone_script.glb\"); link(\"https://x.y/a.png\"); get(\"engine.ui\");\n");
    put("cooked/c.scene", "MESH_PATH=assets/models/not_looked_at.glb\n");
    put("notes/readme.md", "assets/models/not_looked_at.glb\n");

    const ProjectLinks r = check_links(g_dir);
    const auto broken = [&](const std::string& file, const std::string& path, Mention::State st = Mention::State::Missing) {
        return std::count_if(r.broken.begin(), r.broken.end(),
                             [&](const Mention& m) { return m.file == file && m.path == path && m.state == st; }) == 1;
    };
    const auto unused = [&](const std::string& f) {
        return std::any_of(r.unused.begin(), r.unused.end(), [&](const UnusedFile& u) { return u.file == f; });
    };
    check("the project's first scene", broken("project.schizo", "scenes/gone.scene"));
    check("a scene's model", broken("scenes/a.scene", "assets/models/gone.glb"));
    check("a scene's terrain file beside it", broken("scenes/a.scene", "terrain_1.splat"));
    check("a script's parameter in a scene", broken("scenes/a.scene", "ui/gone.ui"));
    check("other capitals", broken("scenes/a.scene", "assets/sound/call.wav", Mention::State::OtherCase));
    check("a place on this computer", broken("scenes/a.scene", "C:/Users/somebody/stone.mat", Mention::State::Outside));
    check("a material, with a space in the name", broken("assets/stone.mat", "assets/textures/gone one.png"));
    check("a prefab", broken("assets/a.prefab", "assets/models/gone_too.glb"));
    check("an animation graph", broken("assets/p.animgraph", "assets/models/gone_clip.glb"));
    check("a cutscene", broken("assets/s.seq", "assets/sound/gone.wav"));
    check("a .gltf", broken("assets/g/g.gltf", "lost/tex.png"));
    check("a logic graph", broken("testgame/g.lgraph", "ui/gone_graph.ui"));
    check("a screen", broken("ui/hud.ui", "assets/icons/gone.png"));
    check("a settings file, second of a list", broken("config/game.ini", "ui/gone_ini.ui"));
    check("gameplay data", broken("assets/gameplay/x.items", "assets/models/gone_item.glb"));
    check("a script", broken("assets/scripts/s.cpp", "assets/models/gone_script.glb"));
    check("nothing else is called broken", r.broken.size() == 16);
    if (r.broken.size() != 16) for (const auto& m : r.broken) std::printf("        %s\n", in_words(m).c_str());
    const auto line = std::find_if(r.broken.begin(), r.broken.end(), [](const Mention& m) { return m.path == "assets/models/gone.glb"; });
    check("the line is named", line != r.broken.end() && line->line == 4 && in_words(*line) == "scenes/a.scene, line 4: assets/models/gone.glb is missing");

    check("a model nobody names", unused("assets/models/old.glb"));
    check("a material nobody names, and what only it names", unused("assets/old.mat") && unused("assets/textures/only_old.png"));
    check("a clip beside its model is used", !unused("assets/models/player@run.glb"));
    check("a sound in another language is used", !unused("assets/sound/Call.de.wav"));
    check("names a script puts together are used", !unused("assets/built/part_2.glb") && !unused("assets/told/part_7.glb"));
    check("nothing else is called unused", r.unused.size() == 3);
    if (r.unused.size() != 3) for (const auto& u : r.unused) std::printf("        %s\n", u.file.c_str());

    LinkOptions o;
    fs::create_directories(g_dir / "elsewhere/assets/models");
    std::ofstream(g_dir / "elsewhere/assets/models/gone.glb") << "x";
    o.also = {g_dir / "elsewhere"};
    o.skip = [](const std::string& rel, bool) { return rel == "elsewhere" || rel == "assets/a.prefab"; };
    const ProjectLinks q = check_links(g_dir, o);
    check("the engine's own files count, files left out do not",
          std::none_of(q.broken.begin(), q.broken.end(), [](const Mention& m) { return m.path == "assets/models/gone.glb" || m.file == "assets/a.prefab"; }) &&
              std::any_of(q.broken.begin(), q.broken.end(), [](const Mention& m) { return m.path == "assets/a.prefab"; }));

    fs::remove_all(g_dir, ec);
    std::printf(g_failed ? "projectlinks_check: %d FAILED\n" : "projectlinks_check: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
