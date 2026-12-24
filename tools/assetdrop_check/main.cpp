// ============================================================================
// assetdrop_check -- what dropping an asset on something MEANS.
//
// The rules live apart from any panel because a drop can land in several places
// (a hierarchy row, the viewport) and if each decided for itself, they would
// disagree. A texture that sets the albedo in one place and silently does
// nothing in another is not a bug anyone reports clearly.
//
// The failure modes asserted here are all silent ones:
//
//   * A texture dropped on a light, or a material on a camera, has nothing to
//     apply to. Doing nothing quietly is indistinguishable from a missed drop.
//   * A texture dropped on an object that shares its material repaints EVERY
//     object using it. Applying without saying so is the one outcome nobody
//     predicts.
//   * An .hdr classified as an ordinary texture would set an object's albedo to
//     an equirectangular sky, which renders -- as nonsense.
// ============================================================================

#include "asset_drop.h"

#include "entity.h"
#include "scene.h"
#include "terrain_component.h"
#include "viewport_camera.h"
#include "viewport_pick.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace ad = schizo::editor::assetdrop;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

ad::Target object(bool with_mat = false, int sharers = 0) {
    ad::Target t;
    t.exists             = true;
    t.has_mesh_renderer  = true;
    t.has_material_asset = with_mat;
    t.material_sharers   = sharers;
    return t;
}
ad::Target terrain() {
    ad::Target t;
    t.exists = true;
    t.has_terrain = true;
    return t;
}
ad::Target bare() {           // a light, a camera, an empty
    ad::Target t;
    t.exists = true;
    return t;
}
ad::Target nothing() { return ad::Target{}; }

// A terrain of 100 m whose middle is 3 m down, a crate over it, and a picture of 800 x 600.
struct View {
    std::shared_ptr<schizo::scene::Scene> scene = std::make_shared<schizo::scene::Scene>("view");
    std::shared_ptr<schizo::scene::Entity> hill = scene->CreateEntity("Hill"), crate = scene->CreateEntity("Crate");
    std::shared_ptr<schizo::scene::TerrainComponent> ground = hill->AddComponent<schizo::scene::TerrainComponent>();
    schizo::editor::ViewportCamera camera;
    View() {
        ground->Resize(64, 100.0f);
        hill->GetTransform()->SetLocalPosition({0.0f, -3.0f, 0.0f});
        crate->GetTransform()->SetLocalPosition({0.0f, 2.0f, 0.0f});
        crate->GetTransform()->SetLocalScale({2.0f, 2.0f, 2.0f});
    }
    std::string dropped(const glm::vec3& eye, const glm::vec3& at) {
        camera.LookAt(eye, at);
        const auto e = schizo::editor::DropTargetAt(scene, camera, 400.0f, 300.0f, 800.0f, 600.0f);
        return e ? e->GetName() : "nobody";
    }
    std::string clicked() const {
        const auto e = schizo::editor::PickEntityAt(scene, camera, 400.0f, 300.0f, 800.0f, 600.0f);
        return e ? e->GetName() : "nobody";
    }
};

}  // namespace

int main() {
    std::printf("=== assetdrop_check ===\n\n");

    std::printf("Extensions classify to the right kind:\n");
    {
        check(ad::kind_of("a/b/rock.mat")   == ad::Kind::Material, ".mat");
        check(ad::kind_of("checker.bmp")    == ad::Kind::Texture,  ".bmp");
        check(ad::kind_of("t.PNG")          == ad::Kind::Texture,  "extension match is case-insensitive");
        check(ad::kind_of("sky.hdr")        == ad::Kind::Hdr,      ".hdr is NOT a plain texture");
        check(ad::kind_of("spin.py")        == ad::Kind::Script,   ".py");
        check(ad::kind_of("Car.obj")        == ad::Kind::Mesh,     ".obj");
        check(ad::kind_of("hit.wav")        == ad::Kind::Audio,    ".wav");
        check(ad::kind_of("tree.prefab")    == ad::Kind::Prefab,   ".prefab");
        check(ad::kind_of("main.scene")     == ad::Kind::Scene,    ".scene");
        check(ad::kind_of("notes.txt")      == ad::Kind::Unknown,  ".txt has no drop action");
        check(ad::kind_of("noextension")    == ad::Kind::Unknown,  "a name with no dot");
        // ".mat" must not match "automatic" or similar -- the split is on the
        // LAST dot, and a substring search would be wrong here.
        check(ad::kind_of("my.material.mat") == ad::Kind::Material, "a name with several dots");
        check(ad::kind_of("format.matter")  == ad::Kind::Unknown,  "'.matter' is not '.mat'");
    }

    // Files dropped on the window from outside are copied into the project. What was
    // refused here came in without its colours (.mtl) or not at all (.bin, USD).
    std::printf("\nWhich files from outside go into the project:\n");
    {
        bool all = true;
        for (const char* f : {"C:/x/car.obj", "car.mtl", "car.gltf", "car.bin", "car.glb", "Car.FBX", "car.usd", "car.usda", "car.usdc", "car.USDZ", "wood.png", "wood.bmp", "sky.hdr", "hit.ogg"})
            if (!ad::belongs_in_project(f)) { all = false; std::printf("       refused: %s\n", f); }
        check(all, "models with what they name beside themselves, pictures, sounds");
        bool none = true;
        for (const char* f : {"notes.txt", "setup.exe", "main.scene", "noextension", "C:/my.obj/notes", ""})
            if (ad::belongs_in_project(f)) { none = false; std::printf("       taken: %s\n", f); }
        check(none, "nothing else");
    }

    std::printf("\nA material needs something that renders geometry:\n");
    {
        check(ad::decide(ad::Kind::Material, object()).action == ad::Action::SetObjectMaterial,
              "onto a mesh object: applied");
        check(ad::decide(ad::Kind::Material, terrain()).action == ad::Action::SetTerrainLayerMaterial,
              "onto terrain: goes to the current paint layer, not to a renderer it lacks");

        const ad::Decision on_light = ad::decide(ad::Kind::Material, bare(), "Sun");
        check(on_light.action == ad::Action::Reject, "onto a light: refused");
        check(on_light.message.find("Sun") != std::string::npos,
              "and the refusal names the object, so it is clear WHICH drop failed");
        check(!on_light.message.empty(), "a refusal is never silent");

        check(ad::decide(ad::Kind::Material, nothing()).action == ad::Action::Reject,
              "onto empty space: refused");
    }

    std::printf("\nA texture goes where it will not surprise anyone:\n");
    {
        const ad::Decision inline_case = ad::decide(ad::Kind::Texture, object(/*with_mat=*/false));
        check(inline_case.action == ad::Action::SetInlineAlbedo,
              "no material assigned: sets the object's OWN albedo, which affects nothing else");
        check(!inline_case.warns, "and warns about nothing, because nothing else changed");

        const ad::Decision solo = ad::decide(ad::Kind::Texture, object(true, /*sharers=*/0));
        check(solo.action == ad::Action::SetMaterialAlbedo,
              "material assigned, used by nobody else: applied to the material");
        check(!solo.warns, "no warning when it is nobody else's material");

        const ad::Decision shared = ad::decide(ad::Kind::Texture, object(true, /*sharers=*/7));
        check(shared.action == ad::Action::SetMaterialAlbedo,
              "material shared with others: still applied, not refused");
        check(shared.warns, "but flagged as affecting more than the target");
        check(shared.message.find("7") != std::string::npos,
              "and the message states HOW MANY others -- the number is the whole point");

        const ad::Decision one = ad::decide(ad::Kind::Texture, object(true, 1));
        check(one.message.find("1 other object.") != std::string::npos ||
              one.message.find("1 other object ") != std::string::npos ||
              one.message.find("1 other object") != std::string::npos,
              "one sharer reads as 'object', not 'objects'");
        check(shared.message.find("7 other objects") != std::string::npos,
              "seven read as 'objects'");

        check(ad::decide(ad::Kind::Texture, terrain()).action == ad::Action::SetTerrainLayerTexture,
              "onto terrain: the current paint layer");
        check(ad::decide(ad::Kind::Texture, bare()).action == ad::Action::Reject,
              "onto a light: refused rather than quietly ignored");
    }

    std::printf("\nAn .hdr is the environment, so it ignores what it lands on:\n");
    {
        const ad::Decision on_obj = ad::decide(ad::Kind::Hdr, object(), "Crate");
        check(on_obj.action == ad::Action::SetSceneSky,
              "dropped on an object: still sets the SCENE sky");
        check(on_obj.message.find("scene") != std::string::npos,
              "and says so, because the object did not change and the user watched it not change");
        check(ad::decide(ad::Kind::Hdr, nothing()).action == ad::Action::SetSceneSky,
              "dropped on empty space: same");
        check(ad::decide(ad::Kind::Hdr, terrain()).action == ad::Action::SetSceneSky,
              "dropped on terrain: same");
    }

    std::printf("\nScripts, meshes and sounds attach to an object:\n");
    {
        check(ad::decide(ad::Kind::Script, object()).action == ad::Action::AddScript, "script onto an object");
        check(ad::decide(ad::Kind::Script, bare()).action == ad::Action::AddScript,
              "script onto a light too -- a script needs no mesh, unlike a material");
        check(ad::decide(ad::Kind::Script, nothing()).action == ad::Action::Reject,
              "script onto empty space: refused");

        check(ad::decide(ad::Kind::Mesh, object()).action == ad::Action::SetMesh, "mesh onto an object");
        check(ad::decide(ad::Kind::Mesh, nothing()).action == ad::Action::Reject, "mesh onto empty space");

        check(ad::decide(ad::Kind::Audio, object()).action == ad::Action::AttachAudio, "sound onto an object");
        check(ad::decide(ad::Kind::Audio, nothing()).action == ad::Action::Reject, "sound onto empty space");
    }

    std::printf("\nPrefabs and scenes:\n");
    {
        check(ad::decide(ad::Kind::Prefab, object()).action == ad::Action::InstantiatePrefab,
              "prefab onto an object: instantiated under it");
        check(ad::decide(ad::Kind::Prefab, nothing()).action == ad::Action::InstantiatePrefab,
              "prefab onto empty space: instantiated at the root");

        const ad::Decision scene_on_obj = ad::decide(ad::Kind::Scene, object());
        check(scene_on_obj.action == ad::Action::Reject,
              "a scene cannot be applied to an object");
        check(scene_on_obj.message.find("Double-click") != std::string::npos,
              "and the refusal says what to do instead");
        check(ad::decide(ad::Kind::Scene, nothing()).action == ad::Action::LoadScene,
              "a scene onto empty space opens it");
    }

    std::printf("\nIn the viewport it is for what is under the mouse:\n");
    {
        View v;
        check(v.dropped({0, 6, 20}, {0, 2, 0}) == "Crate" && v.clicked() == "Crate", "an object: the one that a click chooses");
        check(v.dropped({0, 6, 20}, {10, -3, 0}) == "Hill", "the ground beside it: the terrain, all of it and not only its middle");
        check(v.clicked() == "nobody", "a click there still leaves the terrain alone");
        check(v.dropped({0, 6, 20}, {0, 30, 0}) == "nobody", "the sky: nobody");
        check(v.dropped({0, 6, 200}, {0, 4, 199}) == "nobody", "the ground outside the terrain, looking towards it: nobody");
        check(v.dropped({0, 6, 200}, {0, -3, 40}) == "Hill", "its far side from there: the terrain");
        check(v.dropped({0, -20, 20}, {0, 2, 0}) == "Crate", "from below the ground: what stands on it");
        for (int z = 0; z < 64; ++z) for (int x = 40; x < 48; ++x) v.ground->SetHole(x, z, true);   // a ditch, x 12.5 to 25
        check(v.dropped({18, 6, 0}, {18, -3, 0}) == "nobody" && v.dropped({10, 6, 0}, {10, -3, 0}) == "Hill", "a hole in it: nobody, and beside the hole the terrain");
        for (float& h : v.ground->MutableHeights()) h = 20.0f;
        check(v.dropped({0, 30, 20}, {0, 2, 0}) == "Hill", "an object below the ground: the terrain is in front of it");
        std::shared_ptr<schizo::scene::Entity> hit;
        const float down = schizo::editor::GroundHit(v.scene, {5, 40, 5}, {0, -1, 0}, 1000.0f, &hit);
        check(std::abs(down - 23.0f) < 0.01f && hit == v.hill, "straight down from 40 m to ground at 17 m: 23 m");
        check(std::abs(schizo::editor::HeightOverGround(v.scene, {5, 40, 5}) - 23.0f) < 0.01f, "and that is the height over the ground");
        const float plane = schizo::editor::GroundHit(v.scene, {500, 40, 5}, {0, -1, 0}, 1000.0f, &hit);
        check(std::abs(plane - 40.0f) < 0.01f && !hit, "where no terrain is, the ground is y = 0 and nobody's");
    }

    std::printf("\nEvery decision explains itself:\n");
    {
        const ad::Kind kinds[] = {ad::Kind::Material, ad::Kind::Texture, ad::Kind::Hdr,
                                  ad::Kind::Script, ad::Kind::Mesh, ad::Kind::Audio,
                                  ad::Kind::Prefab, ad::Kind::Scene, ad::Kind::Unknown};
        const ad::Target targets[] = {object(), object(true, 3), terrain(), bare(), nothing()};
        bool all_spoke = true;
        for (ad::Kind k : kinds)
            for (const ad::Target& t : targets)
                if (ad::decide(k, t).message.empty()) all_spoke = false;
        check(all_spoke,
              "no combination of kind and target produces a silent result -- 45 combinations");

        check(ad::decide(ad::Kind::Unknown, object()).action == ad::Action::Reject,
              "an unknown file type is refused, not guessed at");
    }

    std::printf("\n%d/%d checks passed\n", g_pass, g_pass + g_fail);
    if (g_fail) { std::printf("FAILED\n"); return 1; }
    std::printf("OK\n");
    return 0;
}
