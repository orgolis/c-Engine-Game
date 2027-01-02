#include "enemy_types.h"
#include "definition_form.h"

#include <imgui.h>

#include <cstddef>
#include <string>

namespace schizo::editor {

bool draw_enemy_type(schizo::scene::NpcAgentComponent& agent) {
    bool changed = false;
    std::string type = agent.type;
    if (definition_combo("type", "enemy", type, project_names(), "(none: all values are its own)")) {
        set_enemy_type(agent, type);
        if (!type.empty()) agent.enabled = 1;       // who chooses a type wants one that moves
        changed = true;
    }
    ImGui::SetItemTooltip("An enemy type of the project (assets/gameplay/enemies). What you do not change here\n"
                          "follows its file: health, speed, senses, attack, loot.");
    if (agent.type.empty()) return changed;
    const schizo::ecs::EnemyDef* d = schizo::ecs::find_enemy(agent.type);
    if (!d) return changed;                                         // (the name is red)
    if (d->health > 0.0f) ImGui::TextDisabled("In Play: health %.0f%s%s", d->health, d->drops.empty() ? "" : ", drops ", d->drops.c_str());
    bool any = false;
    for (std::size_t i = 0; i < kEnemyAll; ++i) {
        if (!is_own_value(agent, i)) continue;
        if (!any) ImGui::TextDisabled("Its own values (x: as the type):");
        any = true;
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton((std::string(enemy_value_name(i)) + "  x").c_str())) {
            drop_own_value(agent, i);
            changed = true;
        }
        ImGui::PopID();
    }
    if (!any) ImGui::TextDisabled("All values are the type's.");
    return changed;
}

bool draw_agent_ability(schizo::scene::NpcAgentComponent& agent) {
    return definition_combo("ability", "ability", agent.ability, project_names());
}

bool draw_agent_behavior(schizo::scene::NpcAgentComponent& agent) {
    const bool changed = definition_combo("behavior", "behavior", agent.behavior, project_names(), "(a fighter: patrol, chase, search, go home)");
    ImGui::SetItemTooltip("What it does when: a behavior of the project (assets/gameplay/behaviors).\n"
                          "New one: New > Gameplay > Behavior in the Asset Browser. It begins as what every agent does.");
    return changed;
}

}  // namespace schizo::editor
