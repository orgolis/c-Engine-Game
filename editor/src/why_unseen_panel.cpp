#include "why_unseen_panel.h"

#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "scene.h"
#include "undo_commands.h"
#include "why_unseen.h"

#include <imgui.h>

#include <algorithm>
#include <functional>

void ShowWhyUnseen(EditorState& st) {
    if (!st.show_why_unseen) return;
    ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Why can I not see this?", &st.show_why_unseen, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto scene  = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
        const auto object = FindEntityById(scene, st.selected_entity_id);
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        if (!object) {
            ImGui::TextUnformatted("Select an object in the Hierarchy.");
        } else {
            ImGui::TextUnformatted(object->GetName().c_str());
            ImGui::Separator();
            const glm::vec2 picture = st.viewport_image_max - st.viewport_image_min;
            const auto      reasons = schizo::editor::why_unseen(scene, object, st.viewport_camera, picture.y > 1.0f ? picture.x / picture.y : 16.0f / 9.0f);
            std::function<void()> pressed;      // after the list: it changes what the list is about
            for (const auto& r : reasons) {
                ImGui::PushID(&r);
                ImGui::TextUnformatted(r.why.c_str());
                if (!r.button.empty() && ImGui::Button(r.button.c_str())) {
                    pressed = [&st, &r, &scene] {
                        if (r.look) r.look(st.viewport_camera);
                        else if (r.add) AddObjects(st, scene, r.button, [&] { r.add(scene); }, /*select=*/false);
                        else if (r.object) EditObject(st, r.object, [&] { r.change(*r.object); });
                    };
                }
                ImGui::Spacing();
                ImGui::PopID();
            }
            if (reasons.empty())
                ImGui::TextUnformatted("Nothing that is known here keeps it off the picture. Press F to look at it: something else may stand in front of it.");
            if (pressed) pressed();
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}
