#include "material_editor_panel.h"
#include "number_field.h"

#include "asset_browser_panel.h"   // drag-drop payload names
#include "asset_path_util.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "material_asset_cache.h"
#include "scene_render_bridge.h"
#include "mesh_renderer_component.h"
#include "pending_value.h"
#include "scene.h"
#include "undo_commands.h"

#include <glm/glm.hpp>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using gws::assets::MaterialDesc;
using schizo::editor::AssetBrowserPanel;
using schizo::scene::AlphaMode;
using schizo::scene::Entity;
using schizo::scene::MeshRendererComponent;

namespace {

// Presets are starting points, not products: they set base colour, metallic and
// roughness and leave textures alone, because a preset that cleared the maps
// would silently discard work every time someone browsed the list.
struct Preset {
    const char* name;
    glm::vec3   albedo;
    float       metallic;
    float       roughness;
};
constexpr Preset kPresets[] = {
    {"Gold",     {1.00f, 0.84f, 0.00f}, 1.0f, 0.20f},
    {"Copper",   {0.97f, 0.68f, 0.19f}, 1.0f, 0.30f},
    {"Steel",    {0.77f, 0.78f, 0.78f}, 1.0f, 0.10f},
    {"Aluminum", {0.91f, 0.92f, 0.92f}, 1.0f, 0.20f},
    {"Plastic",  {0.20f, 0.80f, 0.90f}, 0.0f, 0.60f},
    {"Rubber",   {0.10f, 0.10f, 0.10f}, 0.0f, 0.90f},
    {"Wood",     {0.55f, 0.37f, 0.09f}, 0.0f, 0.80f},
    {"Ceramic",  {0.30f, 0.30f, 0.30f}, 0.0f, 0.40f},
    {"Fabric",   {0.40f, 0.40f, 0.40f}, 0.0f, 0.95f},
};

const ImVec4 kWarning(1.0f, 0.80f, 0.35f, 1.0f), kProblem(1.0f, 0.45f, 0.40f, 1.0f);

/// What the control just drawn is for.
void Hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}

/// One texture slot: path, a TEXTURE_ASSET drop target, and a clear button.
/// `hint` says what the slot is FOR, because "MR" and "AO" mean nothing to
/// someone who has not read a glTF spec, and a mislabelled map is a bug that
/// renders rather than errors.
bool TextureSlot(const char* label, const char* hint, std::string& path) {
    bool changed = false;
    ImGui::PushID(label);

    char buf[260];
    std::snprintf(buf, sizeof buf, "%s", path.c_str());
    ImGui::SetNextItemWidth(-90.0f);
    ImGui::InputText("##path", buf, sizeof buf);
    if (ImGui::IsItemDeactivatedAfterEdit() && path != buf) {
        path = buf;
        changed = true;
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(AssetBrowserPanel::kPayloadTexture)) {
            const char* p = static_cast<const char*>(pl->Data);
            if (p && p[0]) { path = p; changed = true; }
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine();
    if (path.empty()) {
        ImGui::TextDisabled("%s", label);
    } else {
        ImGui::Text("%s", label);
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) { path.clear(); changed = true; }
    }
    Hint(hint);
    ImGui::PopID();
    return changed;
}

/// A slot that an object's own settings do not have, and why.
void NoTextureSlot(const char* label, const char* why) {
    ImGui::BeginDisabled();
    char empty[2] = {0};
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(-90.0f);
    ImGui::InputText("##path", empty, sizeof empty, ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", label);
    ImGui::PopID();
    ImGui::EndDisabled();
    Hint(why);
}

/// The numbers of a surface. An object's own settings are the first of them only: the rest
/// would do nothing there.
bool Surface(MaterialDesc& m, bool in_file) {
    bool changed = false;
    changed |= ImGui::ColorEdit4("Base Color", &m.base_color.r, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreview);
    Hint("Multiplies the base-colour texture. White = the texture unchanged.");
    changed |= schizo::editor::field::Number("Metallic", &m.metallic, 0.0f, 1.0f);
    changed |= schizo::editor::field::Number("Roughness", &m.roughness, 0.04f, 1.0f);
    Hint("0.04 is a mirror, 1.0 is fully diffuse. It cannot reach 0:\n"
         "the BRDF divides by roughness.");
    changed |= schizo::editor::field::Number("Occlusion", &m.occlusion, 0.0f, 1.0f);
    if (in_file) {
        changed |= schizo::editor::field::Number("Normal Scale", &m.normal_scale, 0.0f, 4.0f);
        Hint("Strength of the normal map. No effect without one bound.");
    }
    changed |= ImGui::ColorEdit3("Emissive", &m.emissive.r, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
    changed |= schizo::editor::field::Number("Emissive Glow", &m.emissive_intensity, 0.0f, 10.0f);
    Hint("HDR multiplier on the emissive colour. Bloom kicks in around 1.0,\n"
         "so push past ~1.5 for a surface that reads as a light source.");
    if (!in_file) {
        ImGui::TextDisabled("A material file also has clear coat, sheen, glass\nand more maps. Create one below.");
        return changed;
    }

    // The surface model's layer (0.9.2): how a dielectric reflects, a clear coat, a sheen.
    ImGui::SeparatorText("Surface");
    changed |= schizo::editor::field::Number("Reflectance", &m.reflectance, 0.0f, 1.0f);
    Hint("How strongly a non-metal reflects, face on: 0.5 is plastic, stone, wood, skin\n"
         "(4%, an IOR of 1.5); water ~0.35; gemstones up to 1. Metals ignore it --\n"
         "their base colour is their reflection.");
    changed |= schizo::editor::field::Number("Clearcoat", &m.clearcoat, 0.0f, 1.0f);
    Hint("A clear layer on top: car paint, varnish, lacquer, a wet surface. It reflects\n"
         "sharply over whatever the base does. 0 = none.");
    if (m.clearcoat > 0.0f) changed |= schizo::editor::field::Number("Clearcoat Roughness", &m.clearcoat_roughness, 0.0f, 1.0f);
    changed |= ImGui::ColorEdit3("Sheen", &m.sheen_color.r);
    Hint("A soft rim of light at grazing angles: cloth, velvet, dust, fuzz. Black = none.\n"
         "A clearcoat wins when both are set.");
    if (m.sheen_color.r + m.sheen_color.g + m.sheen_color.b > 0.0f) changed |= schizo::editor::field::Number("Sheen Roughness", &m.sheen_roughness, 0.0f, 1.0f);

    // Light through the surface (0.9.3): glass, liquids, gems -- refraction and caustics.
    ImGui::SeparatorText("Transmission");
    changed |= schizo::editor::field::Number("Transmission", &m.transmission, 0.0f, 1.0f);
    Hint("How much light passes THROUGH the surface: 1 is clear glass, water, a gem.\n"
         "What is behind it is seen bent by its IOR (Reflectance above) and tinted\n"
         "by its base colour; in sunlight it throws caustics. 0 = an ordinary surface.");
    if (m.transmission > 0.0f) {
        changed |= ImGui::DragFloat("Thickness", &m.thickness, 0.01f, 0.0f, 100.0f, "%.2f");
        Hint("How thick the object is, in its own units (a unit sphere: 1). Light bends\n"
             "and is absorbed over this distance. 0 = thin-walled: a pane, a bubble --\n"
             "light passes straight through.");
        changed |= ImGui::ColorEdit3("Absorption Colour", &m.attenuation_color.r);
        changed |= ImGui::DragFloat("Absorption Distance", &m.attenuation_distance, 0.01f, 0.0f, 1000.0f, "%.2f m");
        Hint("White light turns the colour above after travelling this far inside\n"
             "(thick tinted glass, a liquid, a gem). 0 = no absorption.");
        changed |= schizo::editor::field::Number("Dispersion", &m.dispersion, 0.0f, 5.0f);
        Hint("How much the bending differs per colour: a crystal splits light into a\n"
             "rainbow at its edges and in its caustics. 0 = none; glass ~0.3, crystal ~1.");
    }
    int c = static_cast<int>(m.caustics);
    static constexpr const char* kCaustics[] = {"Auto", "On", "Off"};
    if (ImGui::Combo("Caustics", &c, kCaustics, 3)) {
        m.caustics = static_cast<gws::assets::MaterialCaustics>(c);
        changed = true;
    }
    Hint("Whether the surface throws caustics in sunlight (Post-Processing > Caustics):\n"
         "Auto -- a transmissive surface does; On -- also a mirror or polished metal,\n"
         "which throws what it reflects; Off -- never.");
    return changed;
}

bool Presets(MaterialDesc& m) {
    ImGui::TextDisabled("Sets base colour, metallic and roughness. Textures are left alone.");
    ImGui::Separator();
    bool changed = false;
    for (const Preset& p : kPresets) {
        ImGui::PushID(p.name);
        // Swatch first, so the list is scannable by colour rather than by
        // reading nine words.
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float  h   = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddRectFilled(pos, ImVec2(pos.x + h * 1.6f, pos.y + h),
                                                  ImGui::GetColorU32(ImVec4(p.albedo.r, p.albedo.g, p.albedo.b, 1.0f)), 2.0f);
        ImGui::Dummy(ImVec2(h * 1.6f, h));
        ImGui::SameLine();
        if (ImGui::Selectable(p.name)) {
            m.base_color = glm::vec4(p.albedo, m.base_color.a);
            m.metallic   = p.metallic;
            m.roughness  = p.roughness;
            changed = true;
        }
        ImGui::PopID();
    }
    return changed;
}

// The maps of a file, and how they lie on the surface.
bool Textures(MaterialDesc& m) {
    bool changed = false;
    ImGui::TextDisabled("Drag textures from the Asset Browser onto a slot.");
    changed |= TextureSlot("Base Color", "Albedo / diffuse. Read as sRGB.", m.albedo_map);
    changed |= TextureSlot("Normal", "Tangent-space normal map. Linear data —\nloaded without sRGB decoding.", m.normal_map);
    changed |= TextureSlot("Metal/Rough", "glTF packing: GREEN = roughness, BLUE = metallic.\nLinear data.", m.metallic_roughness_map);
    changed |= TextureSlot("Occlusion", "Ambient occlusion, RED channel. Linear data.", m.occlusion_map);
    changed |= TextureSlot("Emissive", "Self-illumination. Read as sRGB, then scaled\nby Emissive Glow.", m.emissive_map);

    // Below the five maps because these modify what those produce rather than
    // replacing any of them.
    ImGui::SeparatorText("Detail");
    changed |= TextureSlot("Detail Color", "Higher-frequency colour blended over Base Color. "
                                           "Mid-grey is neutral, which is what detail textures "
                                           "are authored around.", m.detail_albedo_map);
    changed |= TextureSlot("Detail Normal", "Higher-frequency normal added to the base normal.", m.detail_normal_map);
    changed |= ImGui::DragFloat("Detail tiling", &m.detail_scale, 0.1f, 1.0f, 128.0f, "%.1fx");
    changed |= schizo::editor::field::Number("Detail color strength", &m.detail_albedo_strength, 0.0f, 1.0f);
    changed |= schizo::editor::field::Number("Detail normal strength", &m.detail_normal_strength, 0.0f, 2.0f);
    if (m.detail_albedo_map.empty() && m.detail_normal_map.empty()) ImGui::TextDisabled("  No detail maps - strengths have no effect.");

    ImGui::SeparatorText("Parallax");
    changed |= TextureSlot("Height", "Greyscale depth. White is the surface, black is deepest.", m.height_map);
    changed |= schizo::editor::field::Number("Parallax depth", &m.parallax_depth, 0.0f, 0.2f, "%.3f");
    if (m.height_map.empty())           ImGui::TextDisabled("  No height map - parallax is off.");
    else if (m.parallax_depth <= 0.0f)  ImGui::TextDisabled("  Depth 0 - the ray march is skipped entirely.");

    // Applies to every map above at once -- transforming them individually is how
    // one map ends up unaligned with the rest and the surface looks subtly wrong
    // in a way nobody can point at.
    ImGui::SeparatorText("UV transform");
    changed |= ImGui::DragFloat2("Tiling", &m.uv_scale.x, 0.01f, 0.01f, 256.0f, "%.2f");
    Hint("How many times the maps repeat across the mesh's UVs.\n"
         "Lets a wall and a floor share one brick material at\n"
         "different densities instead of duplicating the .mat.");
    changed |= ImGui::DragFloat2("Offset", &m.uv_offset.x, 0.005f, -16.0f, 16.0f, "%.3f");
    Hint("Shifts the maps across the surface. Useful to break up\n"
         "visible repetition between two objects using one material.");
    if (ImGui::SmallButton("Reset UV")) {
        m.uv_scale  = glm::vec2(1.0f);
        m.uv_offset = glm::vec2(0.0f);
        changed = true;
    }
    return changed;
}

/// The settings of a .mat. True when one has been changed. The same for a file that an
/// object uses and for one chosen in the Asset Browser: a terrain has no material of its
/// own, so its layers' files can only be edited there.
bool EditFile(EditorState& st, const std::string& path, const MaterialDesc& is) {
    MaterialDesc m = is;
    bool changed = false;
    if (ImGui::BeginTabBar("##mat_tabs")) {
        if (ImGui::BeginTabItem("Surface")) {
            changed |= Surface(m, /*in_file=*/true);
            changed |= ImGui::Checkbox("Two sides", &m.double_sided);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The backs of its triangles are drawn too, and lit: for a leaf, a flag, a sheet of paper.\n"
                                  "It costs more to draw. A closed body does not need it.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Textures")) { changed |= Textures(m); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Presets"))  { changed |= Presets(m);  ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    if (changed) EditMaterial(st, path, m);
    ImGui::Separator();
    ImGui::TextDisabled("Kept in %s", path.c_str());
    return changed;
}

/// Say what is wrong and what is happening instead. Empty fields would leave somebody
/// changing values that drive nothing while the object is drawn with something else.
void CannotLoad(EditorState& st, const std::string& path, const char* what_now) {
    ImGui::TextColored(kProblem, "This material could not be loaded.");
    ImGui::TextWrapped("%s", what_now);
    if (ImGui::Button("Load it again##mat")) st.material_assets->invalidate(path);
}

/// What this object has instead of its material's values. Deliberately OUTSIDE the tabs
/// of the file: those change it for every object using it, these only this one, and it
/// stands right under the line that says how many share it because it is the answer to that.
bool Overrides(const std::shared_ptr<MeshRendererComponent>& mr) {
    using MR = MeshRendererComponent;
    const uint32_t ov = mr->GetMaterialOverrides();
    if (!ImGui::CollapsingHeader("This object overrides", ov ? ImGuiTreeNodeFlags_DefaultOpen : 0)) return false;
    ImGui::TextDisabled("Ticked fields use this object's value instead of\n"
                        "the material's. Unticking restores the material's.");
    bool changed = false;
    const auto flag = [&](const char* label, uint32_t bit) {
        bool on = mr->HasMaterialOverride(bit);
        if (ImGui::Checkbox(label, &on)) { mr->SetMaterialOverride(bit, on); changed = true; }
        return on;
    };
    if (flag("Tint##ovc", MR::kOverrideBaseColor)) {
        glm::vec4 c = mr->GetColor();
        ImGui::SameLine();
        if (ImGui::ColorEdit4("##ovcv", &c.x, ImGuiColorEditFlags_NoInputs)) { mr->SetColor(c); changed = true; }
    }
    if (flag("Metallic##ovm", MR::kOverrideMetallic)) {
        float v = mr->GetMetallic();
        ImGui::SameLine(); ImGui::SetNextItemWidth(-1.0f);
        if (schizo::editor::field::Number("##ovmv", &v, 0.0f, 1.0f)) { mr->SetMetallic(v); changed = true; }
    }
    if (flag("Roughness##ovr", MR::kOverrideRoughness)) {
        float v = mr->GetRoughness();
        ImGui::SameLine(); ImGui::SetNextItemWidth(-1.0f);
        if (schizo::editor::field::Number("##ovrv", &v, 0.0f, 1.0f)) { mr->SetRoughness(v); changed = true; }
    }
    if (flag("Emissive##ove", MR::kOverrideEmissive)) {
        glm::vec3 e = mr->GetEmissive();
        if (ImGui::ColorEdit3("##ovev", &e.x, ImGuiColorEditFlags_NoInputs)) { mr->SetEmissive(e); changed = true; }
        float gi = mr->GetEmissiveIntensity();
        ImGui::SameLine(); ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragFloat("##ovegv", &gi, 0.05f, 0.0f, 64.0f, "glow %.2f")) { mr->SetEmissiveIntensity(gi); changed = true; }
    }
    if (flag("UV tiling / offset##ovu", MR::kOverrideUv)) {
        glm::vec2 sc = mr->GetUvScale(), of = mr->GetUvOffset();
        if (ImGui::DragFloat2("Tiling##ovuv", &sc.x, 0.01f, 0.01f, 256.0f, "%.2f"))    { mr->SetUvScale(sc);  changed = true; }
        if (ImGui::DragFloat2("Offset##ovuo", &of.x, 0.005f, -16.0f, 16.0f, "%.3f"))   { mr->SetUvOffset(of); changed = true; }
    }
    if (ov != 0u) {
        if (ImGui::SmallButton("Clear all overrides")) { mr->SetMaterialOverrides(0u); changed = true; }
        ImGui::SameLine();
        ImGui::TextDisabled("(back to the material exactly)");
    }
    return changed;
}

/// Editing a shared file while believing it belongs to the object is the one mistake this
/// section invites, so it is answered before the first slider rather than discovered later.
void SaySharers(const EditorState& st, const Entity& object, const std::string& path) {
    int others = 0;
    for (const auto& e : st.editor_scene->GetScene()->EntitiesWithAny<MeshRendererComponent>()) {
        const auto mr = e ? e->GetComponent<MeshRendererComponent>() : nullptr;
        if (mr && e.get() != &object && mr->GetMaterialPath() == path) ++others;
    }
    if (others > 0)
        ImGui::TextColored(kWarning, "Shared: %d other object%s use%s this material.", others, others == 1 ? "" : "s", others == 1 ? "s" : "");
}

/// The object's own settings, for one without a file.
bool OwnSettings(EditorState& st, const Entity& object, const std::shared_ptr<MeshRendererComponent>& mr) {
    ImGui::TextDisabled("Inline material — these settings belong to this object alone.");

    // Read the component into a desc, edit it, write back what a component can
    // actually hold. Going through MaterialDesc keeps one set of controls for
    // both cases rather than two that drift apart.
    MaterialDesc m;
    m.base_color         = mr->GetColor();
    m.metallic           = mr->GetMetallic();
    m.roughness          = mr->GetRoughness();
    m.occlusion          = mr->GetOcclusion();
    m.emissive           = mr->GetEmissive();
    m.emissive_intensity = mr->GetEmissiveIntensity();
    m.albedo_map         = mr->GetAlbedoTexturePath();

    bool changed = false;
    if (ImGui::BeginTabBar("##inline_tabs")) {
        if (ImGui::BeginTabItem("Surface")) { changed |= Surface(m, /*in_file=*/false); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Textures")) {
            changed |= TextureSlot("Base Color", "Albedo / diffuse. Read as sRGB.", m.albedo_map);
            NoTextureSlot("Normal", "An object's inline settings can only carry a base-colour texture.\n"
                                    "Create a material asset below to use normal, metal/rough,\n"
                                    "occlusion and emissive maps.");
            NoTextureSlot("Metal/Rough", "Create a material asset to use this slot.");
            NoTextureSlot("Occlusion", "Create a material asset to use this slot.");
            NoTextureSlot("Emissive", "Create a material asset to use this slot.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Presets")) { changed |= Presets(m); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    if (changed) {
        mr->SetColor(m.base_color);
        mr->SetMetallic(m.metallic);
        mr->SetRoughness(m.roughness);
        mr->SetOcclusion(m.occlusion);
        mr->SetEmissive(m.emissive);
        mr->SetEmissiveIntensity(m.emissive_intensity);
        mr->SetAlbedoTexturePath(m.albedo_map);
    }

    // ---- a file with these settings ----
    ImGui::Separator();
    ImGui::TextUnformatted("Create a material asset from these settings");
    static PendingPath file;                       // named like the object, until somebody types another name
    file.follow(object.GetId(), "assets/materials/" + object.GetName() + ".mat");
    ImGui::SetNextItemWidth(-90.0f);
    ImGui::InputText("##new_mat_path", file.text, sizeof file.text);
    ImGui::SameLine();
    if (ImGui::Button("Create") && file.text[0]) {
        std::string path = file.text;
        if (!gws::assets::is_material_path(path)) path += gws::assets::kMaterialExtension;
        m.name = std::filesystem::path(path).stem().string();
        std::error_code ec;
        if (std::filesystem::exists(schizo::editor::utf8_path(schizo::editor::resolve_asset_path(path)), ec)) {
            // Another object may use it, and undo would not bring it back.
            st.set_status(path + " is there already: give the new one another name, or drag that one onto the slot above");
        } else if (!st.material_assets->save(path, m)) {
            st.set_status(path + " cannot be written");
        } else {
            // Assign it, so "Create" means the object is now using it --
            // creating a file the object ignores would be a confusing half-action.
            mr->SetMaterialPath(path);
            changed = true;
            spdlog::info("[MaterialEditor] created '{}' and assigned it to '{}'", path, object.GetName());
        }
    }
    ImGui::TextDisabled("The object switches to the new asset, and other objects\n"
                        "can then be pointed at the same file.");
    return changed;
}

/// The materials of a model, each with the .mat that is drawn in its place.
bool slot_materials(EditorState& st, MeshRendererComponent& mr, const std::string& model) {
    const auto* known = st.models ? st.models->known(model) : nullptr;
    std::vector<std::string> names;
    if (known && known->scene)
        for (const auto& n : known->scene->material_names)
            if (!n.empty() && std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
    const size_t in_model = names.size();
    for (const auto& s : mr.GetSlotMaterials())
        if (std::find(names.begin(), names.end(), s.first) == names.end()) names.push_back(s.first);
    if (names.empty()) return false;
    bool changed = false;
    ImGui::TextUnformatted("The model's materials");
    ImGui::SameLine();
    ImGui::TextDisabled("(drag a .mat onto one)");
    Hint("A material here is drawn in place of the one the model brings. It is kept by its name:\n"
         "save the model again from Blender, and it still has it.");
    for (size_t i = 0; i < names.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const std::string had = mr.GetSlotMaterial(names[i]);
        const auto set = [&](const char* path) { mr.SetSlotMaterial(names[i], path); changed = true; };
        char buf[260];
        std::snprintf(buf, sizeof buf, "%s", had.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        ImGui::InputTextWithHint("##slot", "the model's own", buf, sizeof buf);
        if (ImGui::IsItemDeactivatedAfterEdit() && had != buf) set(buf);
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(AssetBrowserPanel::kPayloadMaterial))
                if (const char* p = static_cast<const char*>(pl->Data); p && p[0]) set(p);
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(names[i].c_str());
        if (i >= in_model && known && known->scene) {
            ImGui::SameLine();
            ImGui::TextDisabled("(no longer in the model)");
        }
        if (!had.empty() && !st.material_assets->get(had)) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s cannot be read", had.c_str());
        ImGui::PopID();
    }
    ImGui::Separator();
    return changed;
}

}  // namespace

bool ShowMaterial(EditorState& st, const std::shared_ptr<Entity>& object) {
    const auto mr = object->GetComponent<MeshRendererComponent>();
    if (!mr) {
        ImGui::TextDisabled("This entity has no Mesh Renderer, so it has no surface\n"
                            "to give a material to. Add one from the Components list.");
        return false;
    }
    if (!st.material_assets) {
        ImGui::TextDisabled("Material cache unavailable.");
        return false;
    }
    bool changed = false;

    // ---- Imported model: whose material is drawn ----------------------------
    // An imported model draws with the materials it was imported with (glTF
    // ships its own; OBJ uses its .mtl), so everything below does nothing to it
    // until it is told to use this object's material instead. That choice used
    // to be a checkbox at the bottom of the panel, under Alpha Mode, and editing
    // the values above it changed nothing on screen. It now comes first, and
    // editing a value or assigning a material turns it on (0.9.24).
    const auto* mc = std::as_const(*object).GetMeshComponent();
    const bool imported = mc && !mc->mesh_path.empty();
    if (imported) {
        bool ov = mr->GetOverrideAssetMaterial();
        if (ImGui::Checkbox("Use this material instead of the model's own", &ov)) {
            mr->SetOverrideAssetMaterial(ov);
            changed = true;
        }
        Hint("Off: the model keeps the materials it was imported with\n"
             "(glTF ships its own; OBJ uses its .mtl).\n"
             "On: the material below replaces them on EVERY part of the model.");
        if (!ov)
            ImGui::TextDisabled("The model draws with its own materials. Changing\n"
                                "anything below switches it to this material.");
        ImGui::Separator();
    }
    if (imported && !mr->GetOverrideAssetMaterial()) changed |= slot_materials(st, *mr, mc->mesh_path);
    // Any edit below on an imported model means "use this".
    const auto use_this_material = [&] {
        if (imported && !mr->GetOverrideAssetMaterial()) {
            mr->SetOverrideAssetMaterial(true);
            changed = true;
        }
    };

    // ---- The material slot -------------------------------------------------
    ImGui::TextUnformatted("Material Asset");
    ImGui::SameLine();
    ImGui::TextDisabled("(drag a .mat here)");
    const auto assign = [&](const char* path) {
        mr->SetMaterialPath(path);
        changed = true;
        if (path[0]) use_this_material();
    };
    char buf[260];
    std::snprintf(buf, sizeof buf, "%s", mr->GetMaterialPath().c_str());
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##mat_slot", "none — using this object's inline material", buf, sizeof buf);
    if (ImGui::IsItemDeactivatedAfterEdit() && mr->GetMaterialPath() != buf) assign(buf);
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(AssetBrowserPanel::kPayloadMaterial)) {
            const char* p = static_cast<const char*>(pl->Data);
            if (p && p[0]) assign(p);
        }
        ImGui::EndDragDropTarget();
    }
    if (mr->HasMaterial()) {
        // Detach, not delete. The .mat stays on disk — an entity dropping
        // its reference must never be able to destroy an asset other
        // entities may still be using.
        if (ImGui::SmallButton("Detach##mat")) assign("");
        Hint("Stop using this material asset and fall back to this\n"
             "object's inline settings. The .mat file is not deleted.");
    }
    ImGui::Separator();

    if (!mr->HasMaterial()) {
        if (OwnSettings(st, *object, mr)) { changed = true; use_this_material(); }
    } else {
        const std::string path = mr->GetMaterialPath();
        if (const MaterialDesc* is = st.material_assets->get(path)) {
            SaySharers(st, *object, path);
            ImGui::TextUnformatted(is->name.empty() ? "(unnamed)" : is->name.c_str());
            const bool own = Overrides(mr);
            changed |= own;
            // What is changed of the file is not a change of the scene, which only has its path.
            if (EditFile(st, path, *is) || own) use_this_material();
        } else {
            CannotLoad(st, path, "The object is rendering from its inline settings. Check the "
                                 "path above, or detach the material to edit those settings here.");
        }
    }

    // ---- Alpha mode: always the component's, in both cases ------------------
    // Which pass an object is drawn in is a property of the PLACEMENT, not of
    // the material: the same glass can legitimately be cutout foliage on one
    // object and blended on another. Keeping it here rather than in the .mat is
    // what makes a shared material safe to attach to anything.
    ImGui::Separator();
    ImGui::TextUnformatted("Alpha Mode");
    ImGui::SameLine();
    ImGui::TextDisabled("(per object, not part of the material)");
    int am = static_cast<int>(mr->GetAlphaMode());
    bool am_changed = false;
    am_changed |= ImGui::RadioButton("Opaque##mr_am", &am, 0); ImGui::SameLine();
    am_changed |= ImGui::RadioButton("Cutout##mr_am", &am, 1); ImGui::SameLine();
    am_changed |= ImGui::RadioButton("Blend##mr_am",  &am, 2);
    if (am_changed) {
        mr->SetAlphaMode(static_cast<AlphaMode>(am));
        changed = true;
    }
    ImGui::TextDisabled("Opaque: no transparency.  Cutout: hard discard below cutoff.\n"
                        "Blend: real translucency (forward pass, after lighting).");
    if (mr->GetAlphaMode() == AlphaMode::Cutout) {
        float cutoff = mr->GetAlphaCutoff();
        if (schizo::editor::field::Number("Alpha Cutoff##mr", &cutoff, 0.0f, 1.0f)) {
            mr->SetAlphaCutoff(cutoff);
            changed = true;
        }
    }
    return changed;
}

void ShowMaterialFile(EditorState& st, const std::string& path) {
    if (!st.material_assets || path.empty()) return;
    const MaterialDesc* is = st.material_assets->get(path);
    if (!is) {
        CannotLoad(st, path, "The file may be missing or malformed. Fix it on disk, then "
                             "load it again -- the editor will not substitute a default, because a "
                             "material that quietly renders as white looks like a lighting "
                             "bug rather than a missing file.");
        return;
    }
    ImGui::TextUnformatted(is->name.empty() ? "(unnamed)" : is->name.c_str());
    ImGui::TextWrapped("Edits here change the ASSET, so every object and every terrain "
                       "layer using it changes with it.");
    ImGui::Separator();
    EditFile(st, path, *is);
}
