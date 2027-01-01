// ============================================================================
// gameplay_check — verifies the F1/F2 ECS gameplay-authoring data path: the
// authorable-component registry + reflection-driven read/write that the editor
// inspector uses (add component -> walk fields -> edit by offset -> persists).
// ============================================================================
#include "ecs/world.h"
#include "ecs/gameplay_map.h"
#include "ecs/gameplay_profile.h"
#include "ecs/gameplay_perks.h"
#include "ecs/gameplay_melee.h"
#include "items_templates.h"   // editor/include: the Items editor's templates
#include "ecs/authorable_components.h"
#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_tags.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_abilities.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_damage.h"
#include "ecs/gameplay_events.h"
#include "ecs/gameplay_triggers.h"
#include "ecs/gameplay_state_machine.h"
#include "ecs/gameplay_combat.h"
#include "ecs/gameplay_progression.h"
#include "ecs/gameplay_skills.h"
#include "ecs/gameplay_items.h"
#include "ecs/gameplay_inventory.h"
#include "ecs/gameplay_item_file.h"
#include "ecs/gameplay_crafting.h"
#include "ecs/gameplay_economy.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_movers.h"
#include "ecs/gameplay_quests.h"
#include "ecs/gameplay_npc.h"
#include "ecs/gameplay_savegame.h"
#include "ecs/gameplay_places.h"
#include "ecs/gameplay_text.h"
#include "ecs/gameplay_social.h"
#include "ecs/gameplay_weapons.h"
#include "ecs/gameplay_loadout.h"
#include "ecs/gameplay_vehicles.h"
#include "ecs/gameplay_building.h"
#include "ecs/gameplay_survival.h"
#include "ecs/gameplay_stealth.h"
#include "ecs/prefab.h"
#include "reflection/reflection.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>
#include "ecs/project_stat_rules.h"
#include "ecs/gameplay_gear_actions.h"

namespace ecs = schizo::ecs;

static int g_fail = 0;
static void check(const char* what, bool ok) {
    std::cout << (ok ? "  [ OK ] " : "  [FAIL] ") << what << "\n";
    if (!ok) ++g_fail;
}

// Two facing combat actors 1.3 apart (attacker at origin, +Z forward); the target
// has a Health attribute so hits route through G0. Default hitbox reaches it.
static void setup_combat_pair(ecs::World& w, ecs::Entity& atk, ecs::Entity& tgt, float tgt_max_poise = 100.0f) {
    atk = w.create(); tgt = w.create();
    w.add<ecs::Transform>(atk, ecs::Transform{});
    ecs::Transform tt; tt.position = glm::vec3(0.0f, 0.0f, 1.3f);
    w.add<ecs::Transform>(tgt, tt);
    w.add<ecs::CombatActor>(atk, ecs::CombatActor{});
    ecs::CombatActor ct; ct.max_poise = tgt_max_poise; ct.poise = tgt_max_poise;
    w.add<ecs::CombatActor>(tgt, ct);
    w.add<ecs::AttributeSet>(tgt, ecs::AttributeSet{});
    w.get<ecs::AttributeSet>(tgt).define("Health", 100, 0, 100);
}

void check_definition_files(void (*check)(const char*, bool));   // definition_files.cpp

int main() {
    check_definition_files(&check);
    // Online hosts own damage; co-op filters player friendly fire while duels allow it.
    {
        ecs::World w;auto a=w.create(),b=w.create(),enemy=w.create(),part=w.create();
        for(auto e:{a,b,enemy}){ecs::AttributeSet stats;stats.define("Health",100,0,100);w.add<ecs::AttributeSet>(e,stats);}
        ecs::GameplayTags players;players.add("team.player");w.add<ecs::GameplayTags>(a,players);w.add<ecs::GameplayTags>(b,players);
        w.add<ecs::DamageReceiver>(part,ecs::DamageReceiver{b,2.f});
        auto& policy=w.registry().ctx().emplace<ecs::DamageAuthority>();policy.authoritative=false;
        check("network clients cannot apply predicted damage",ecs::apply_damage(w,enemy,ecs::DamageInfo{25,"kinetic","Health",a})==0&&w.get<ecs::AttributeSet>(enemy).get("Health")==100);
        policy.authoritative=true;policy.friendly_fire=false;
        check("co-op protects allied multipart hurtboxes",ecs::apply_damage(w,part,ecs::DamageInfo{25,"kinetic","Health",a})==0&&w.get<ecs::AttributeSet>(b).get("Health")==100);
        check("co-op still damages enemies",ecs::apply_damage(w,enemy,ecs::DamageInfo{25,"kinetic","Health",a})==25);
        policy.friendly_fire=true;
        check("PvP permits authoritative player damage",ecs::apply_damage(w,b,ecs::DamageInfo{25,"kinetic","Health",a})==25);
    }

    ecs::register_core_components();

    // The registry the inspector iterates.
    const auto& types = ecs::authorable_components();
    check("authorable registry is non-empty", !types.empty());

    const ecs::AuthorableComponent* health = ecs::find_authorable("Health");
    check("Health is authorable", health != nullptr);
    check("Ability State is authorable", ecs::find_authorable("Ability State") != nullptr);
    if (!health) { std::cout << "gameplay_check: " << g_fail << " FAILED\n"; return 1; }

    check("Health reflects fields", health->type && health->type->fields.size() == 3);

    ecs::World w;
    const ecs::Entity e = w.create();

    // add / has / get — the inspector's add + present path.
    check("component absent before add", !health->has(w, e));
    health->add(w, e);
    check("component present after add", health->has(w, e));
    void* comp = health->get(w, e);
    check("get() returns the live component", comp != nullptr);

    // Reflection-driven WRITE by field offset (exactly what draw_field does):
    // set current -> 42, max -> 250 via the reflected fields, then read back the
    // real component to prove the generic edit hit the actual memory.
    bool wrote_current = false, wrote_max = false;
    gws::reflect::for_each_field(comp, *health->type,
        [&](const gws::reflect::FieldInfo& f, void* p) {
            if (std::strcmp(f.name, "current") == 0) { *static_cast<float*>(p) = 42.0f;  wrote_current = true; }
            if (std::strcmp(f.name, "max")     == 0) { *static_cast<float*>(p) = 250.0f; wrote_max     = true; }
        });
    check("walked + wrote 'current' and 'max' generically", wrote_current && wrote_max);

    const ecs::Health& live = w.get<ecs::Health>(e);
    check("generic write reached the real component (current==42)", live.current == 42.0f);
    check("generic write reached the real component (max==250)",    live.max     == 250.0f);

    // Persistence intent: the component stays on the entity across other edits.
    w.add<ecs::Transform>(e, ecs::Transform{});   // simulate the per-frame Transform rewrite
    check("gameplay component survives a Transform rewrite", health->has(w, e) &&
          w.get<ecs::Health>(e).current == 42.0f);

    // remove — the inspector's Remove button.
    health->remove(w, e);
    check("component removed", !health->has(w, e));

    // F3: a component round-trips through reflection bytes (the exact mechanism
    // save_gameplay/load_gameplay use for the .gameplay sidecar).
    {
        struct Sink : gws::reflect::IByteSink {
            std::vector<uint8_t>* b;
            void write(const void* d, size_t n) override {
                auto p = static_cast<const uint8_t*>(d); b->insert(b->end(), p, p + n);
            }
        };
        struct Src : gws::reflect::IByteSource {
            const uint8_t* p; const uint8_t* e;
            bool read(void* o, size_t n) override { if (p + n > e) return false; std::memcpy(o, p, n); p += n; return true; }
            bool skip(size_t n) override { if (p + n > e) return false; p += n; return true; }
        };
        const auto* ti = gws::reflect::reflect<ecs::Health>();
        ecs::Health src_c; src_c.current = 42.0f; src_c.max = 250.0f; src_c.regen = 3.0f;
        std::vector<uint8_t> bytes; Sink sink; sink.b = &bytes;
        for (const auto& f : ti->fields)
            if (f.serializer.write) f.serializer.write(sink, reinterpret_cast<const char*>(&src_c) + f.offset);

        ecs::Health dst_c{};
        Src rd; rd.p = bytes.data(); rd.e = bytes.data() + bytes.size();
        for (const auto& f : ti->fields)
            if (f.serializer.read) f.serializer.read(rd, reinterpret_cast<char*>(&dst_c) + f.offset);

        check("F3: component round-trips through reflection bytes",
              dst_c.current == 42.0f && dst_c.max == 250.0f && dst_c.regen == 3.0f);
    }

    // F4: prefab capture -> text -> from_text -> instantiate round-trip.
    {
        ecs::World pw;
        const ecs::Entity src = pw.create();
        pw.add<ecs::Health>(src, ecs::Health{});      pw.get<ecs::Health>(src).current = 77.0f;
        pw.add<ecs::AbilityState>(src, ecs::AbilityState{}); pw.get<ecs::AbilityState>(src).charges = 5;

        ecs::Prefab pf = ecs::Prefab::capture(pw, src, "Enemy");
        check("prefab captures the present components", pf.components.size() == 2);

        ecs::Prefab pf2 = ecs::Prefab::from_text(pf.to_text());
        check("prefab round-trips through text", pf2.name == "Enemy" && pf2.components.size() == 2);

        const ecs::Entity spawned = pw.create();      // instantiate onto a fresh entity
        pf2.apply(pw, spawned);
        check("prefab instantiation restores components + values",
              pw.has<ecs::Health>(spawned)       && pw.get<ecs::Health>(spawned).current == 77.0f &&
              pw.has<ecs::AbilityState>(spawned) && pw.get<ecs::AbilityState>(spawned).charges == 5u);
    }

    // G0: data-driven AttributeSet — define ARBITRARY stats; custom-serialize;
    // flow through the same authorable/save/prefab path as POD components.
    {
        ecs::register_attribute_component();
        const ecs::AuthorableComponent* attrs = ecs::find_authorable("Attributes");
        check("AttributeSet is authorable via custom hooks",
              attrs && attrs->type == nullptr && attrs->serialize && attrs->deserialize);
        if (attrs) {
            ecs::World aw;
            const ecs::Entity a = aw.create();
            attrs->add(aw, a);
            auto& set = *static_cast<ecs::AttributeSet*>(attrs->get(aw, a));
            set.define("Health", 120, 0, 120);   // any names — a game defines its own
            set.define("Sanity", 80, 0, 100);
            set.set("Health", 42);
            check("define/set arbitrary attributes",
                  set.get("Health") == 42.0f && set.get("Sanity") == 80.0f && set.attributes.size() == 2);

            const auto bytes = ecs::serialize_authorable(*attrs, &set);
            ecs::AttributeSet set2;
            ecs::deserialize_authorable(*attrs, &set2, bytes.data(), bytes.size());
            check("AttributeSet custom serialize round-trips",
                  set2.get("Health") == 42.0f && set2.get("Sanity") == 80.0f && set2.attributes.size() == 2);

            const ecs::Entity spawned2 = aw.create();
            ecs::Prefab::from_text(ecs::Prefab::capture(aw, a, "Monster").to_text()).apply(aw, spawned2);
            const auto* set3 = static_cast<ecs::AttributeSet*>(attrs->get(aw, spawned2));
            check("prefab carries the data-driven attributes",
                  set3 && set3->get("Health") == 42.0f && set3->get("Sanity") == 80.0f);
        }
    }

    // G0: data-driven GameplayTags — hierarchical, user-defined, same path.
    {
        ecs::register_tags_component();
        const ecs::AuthorableComponent* tags = ecs::find_authorable("Tags");
        check("GameplayTags is authorable via custom hooks", tags && tags->serialize && tags->deserialize);

        ecs::GameplayTags g;
        g.add("state.stunned.hard");
        g.add("element.fire");
        g.add("element.fire");                       // dedup
        check("tags add + dedup", g.tags.size() == 2);
        check("hierarchical match: parent query hits child",
              g.has("state") && g.has("state.stunned") && g.has("state.stunned.hard"));
        check("no false match on a different branch", !g.has("state.frozen") && !g.has("element.ice"));
        check("exact vs hierarchical", g.has_exact("element.fire") && !g.has_exact("element"));

        std::vector<uint8_t> tb; tags->serialize(&g, tb);
        ecs::GameplayTags g2; tags->deserialize(&g2, tb.data(), tb.size());
        check("tags round-trip through custom serialize",
              g2.tags.size() == 2 && g2.has("state.stunned") && g2.has_exact("element.fire"));
    }

    // G0: gameplay effects — instant / periodic DoT / duration-tag / buff-revert,
    // all operating on the data-driven attributes + tags by NAME.
    {
        ecs::World ew;
        const ecs::Entity e = ew.create();
        ew.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        auto& set = ew.get<ecs::AttributeSet>(e);
        set.define("Health", 100, 0, 100);

        ecs::apply_effect(ew, e, ecs::make_instant("Hit", "Health", -30.0f));
        check("instant effect changes attribute (100 -> 70)", set.get("Health") == 70.0f);

        ecs::apply_effect(ew, e, ecs::make_dot("Poison", "Health", -5.0f, 1.0f, 3.0f));
        ecs::tick_effects(ew, 1.0f);
        ecs::tick_effects(ew, 1.0f);
        check("periodic DoT applies each period (70 -> 60)", set.get("Health") == 60.0f);
        ecs::tick_effects(ew, 1.5f);   // final tick then expiry
        check("DoT applies final tick + expires (-> 55, none active)",
              set.get("Health") == 55.0f && ew.get<ecs::ActiveEffects>(e).effects.empty());

        ecs::GameplayEffect stun;
        stun.name = "Stun"; stun.duration_type = ecs::EffectDurationType::Duration; stun.duration = 2.0f;
        stun.granted_tags = {"state.stunned"};
        ecs::apply_effect(ew, e, stun);
        check("duration effect grants a tag while active",
              ew.has<ecs::GameplayTags>(e) && ew.get<ecs::GameplayTags>(e).has("state.stunned"));
        ecs::tick_effects(ew, 2.5f);
        check("granted tag is removed on expiry", !ew.get<ecs::GameplayTags>(e).has("state.stunned"));

        set.set("Health", 40.0f);
        ecs::GameplayEffect buff;
        buff.name = "Fortify"; buff.duration_type = ecs::EffectDurationType::Duration; buff.duration = 1.0f;
        buff.revert_on_end = true;
        buff.modifiers.push_back({"Health", ecs::EffectOp::Add, 50.0f});
        ecs::apply_effect(ew, e, buff);
        check("duration buff applies on start (40 -> 90)", set.get("Health") == 90.0f);
        ecs::tick_effects(ew, 1.5f);
        check("buff reverts on expiry (90 -> 40)", set.get("Health") == 40.0f);
    }

    // G0: ability system — cost (attribute) + cooldown + tag gate, applying
    // effects on activation. All data — a game defines its own abilities.
    {
        ecs::World aw;
        const ecs::Entity caster = aw.create();
        const ecs::Entity target = aw.create();

        aw.add<ecs::AttributeSet>(caster, ecs::AttributeSet{});
        aw.get<ecs::AttributeSet>(caster).define("Stamina", 100, 0, 100);
        aw.add<ecs::AttributeSet>(target, ecs::AttributeSet{});
        aw.get<ecs::AttributeSet>(target).define("Health", 100, 0, 100);

        ecs::AbilitySet set;
        ecs::Ability dash;
        dash.name = "Power Strike";
        dash.cost_attribute = "Stamina"; dash.cost = 30.0f; dash.cooldown = 5.0f;
        dash.block_tags = {"state.stunned"};
        dash.effects_target.push_back(ecs::make_instant("Strike", "Health", -40.0f));
        set.abilities.push_back(ecs::AbilitySlot{dash, 0.0f});
        aw.add<ecs::AbilitySet>(caster, set);

        bool activated = ecs::try_activate_ability(aw, caster, 0, target);
        check("ability activates (cost paid, effect applied)",
              activated && aw.get<ecs::AttributeSet>(caster).get("Stamina") == 70.0f &&
              aw.get<ecs::AttributeSet>(target).get("Health") == 60.0f);
        check("ability is on cooldown after activation",
              aw.get<ecs::AbilitySet>(caster).abilities[0].cooldown_remaining == 5.0f);

        bool again = ecs::try_activate_ability(aw, caster, 0, target);
        check("cannot re-activate while on cooldown", !again &&
              aw.get<ecs::AttributeSet>(caster).get("Stamina") == 70.0f);

        ecs::tick_abilities(aw, 5.0f);
        check("cooldown ticks down to ready",
              aw.get<ecs::AbilitySet>(caster).abilities[0].cooldown_remaining == 0.0f);

        // block tag gates activation
        aw.add<ecs::GameplayTags>(caster, ecs::GameplayTags{});
        aw.get<ecs::GameplayTags>(caster).add("state.stunned");
        check("blocked tag prevents activation", !ecs::try_activate_ability(aw, caster, 0, target));
        aw.get<ecs::GameplayTags>(caster).remove_exact("state.stunned");

        // insufficient cost gates activation
        aw.get<ecs::AttributeSet>(caster).set("Stamina", 10.0f);
        check("insufficient cost prevents activation", !ecs::try_activate_ability(aw, caster, 0, target));
    }

    // Skill trees as data, learning that grants abilities.
    {
        const char* data =
            "ability sk_bolt\n  name Bolt\n  target aimed\nend\n"
            "ability sk_nova\n  name Nova\n  target area\nend\n"
            "skill sk_a\n  name Bolt\n  tree sk_test\n  cost 0\n  unlocks sk_bolt\nend\n"
            "skill sk_b\n  name Toughness\n  tree sk_test\n  cost 1\n  grant Health 25\n  tag perk.tough\nend\n"
            "skill sk_c\n  name Nova\n  tree sk_test\n  cost 1\n  requires sk_a\n  requires sk_b\n  unlocks sk_nova\nend\n"
            "skill sk_other\n  tree other_tree\nend\n";
        ecs::register_items_text(data);
        const ecs::SkillTree tree = ecs::skill_tree_named("sk_test");
        check("skill data: the tree's nodes in the order written, with costs, needs and grants",
              tree.nodes.size() == 3 && tree.nodes[2].id == "sk_c" && tree.nodes[2].prerequisites.size() == 2 &&
              tree.nodes[2].abilities.size() == 1 && tree.nodes[1].grants.size() == 1 && tree.nodes[1].granted_tags.size() == 1 &&
              tree.id == "sk_test");
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::AttributeSet>(me, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(me).define("Health", 100, 0, 100);
        check("set skill tree: unknown trees are refused", !ecs::set_skill_tree(w, me, "no_such_tree"));
        const bool set = ecs::set_skill_tree(w, me, "sk_test");
        w.get<ecs::Progression>(me).skill_points = 1;
        const bool locked = ecs::skill_state(w, me, "sk_c") == 0 && !ecs::learn_skill(w, me, "sk_c");
        const bool a = ecs::learn_skill(w, me, "sk_a");
        const bool b = ecs::learn_skill(w, me, "sk_b");
        const bool c_no_points = !ecs::learn_skill(w, me, "sk_c");
        w.get<ecs::Progression>(me).skill_points = 1;
        const bool can_c = ecs::skill_state(w, me, "sk_c") == 1;
        const bool c = ecs::learn_skill(w, me, "sk_c");
        const std::vector<std::string> bar = w.has<ecs::AbilityBar>(me) ? w.get<ecs::AbilityBar>(me).slots : std::vector<std::string>{};
        check("learning: needs come first, points are spent, its abilities go on the bar, bonuses and tags apply",
              set && locked && a && b && c_no_points && can_c && c && ecs::skill_state(w, me, "sk_c") == 2 &&
              bar.size() == 2 && bar[0] == "sk_bolt" && bar[1] == "sk_nova" &&
              w.get<ecs::AttributeSet>(me).find("Health")->max == 125.0f && w.has<ecs::GameplayTags>(me) &&
              w.get<ecs::GameplayTags>(me).has("perk.tough"));
        // A Skill Tree put on an object by hand: what it has learned comes with the first skill.
        const ecs::Entity bare = w.create();
        w.add<ecs::SkillTree>(bare, tree);
        check("a skill tree alone is enough to learn from",
              ecs::skill_state(w, bare, "sk_a") == 1 && ecs::skill_state(w, bare, "sk_c") == 0 && ecs::unlock_skill(w, bare, "sk_a") &&
              ecs::skill_state(w, bare, "sk_a") == 2 && !ecs::unlock_skill(w, bare, "sk_a"));
        // The tree saves with its abilities; older data (without them) still reads.
        std::vector<uint8_t> buf;
        ecs::serialize_skill_tree(&tree, buf);
        ecs::SkillTree back;
        ecs::deserialize_skill_tree(&back, buf.data(), buf.size());
        ecs::SkillTree old_tree = tree;
        for (auto& n : old_tree.nodes) n.abilities.clear();
        std::vector<uint8_t> old_buf;
        ecs::serialize_skill_tree(&old_tree, old_buf);
        old_buf.resize(old_buf.size() - 4 - 4 * old_tree.nodes.size() - 4 - old_tree.id.size());   // as an older engine wrote it
        ecs::SkillTree old_back;
        ecs::deserialize_skill_tree(&old_back, old_buf.data(), old_buf.size());
        check("skill tree saving: abilities and id kept; data from before them still reads",
              back.nodes.size() == 3 && back.nodes[2].abilities == tree.nodes[2].abilities && back.id == "sk_test" &&
              old_back.nodes.size() == 3 && old_back.nodes[2].prerequisites.size() == 2 && old_back.nodes[2].abilities.empty());
        // The Items editor keeps skill blocks as written.
        const ecs::ItemsDoc doc = ecs::parse_items_doc(data);
        const std::string written = ecs::items_doc_to_text(doc);
        check("items editor: skill blocks are kept, in place, as written",
              doc.entries.size() == 6 && doc.entries[2].is("skill") && doc.entries[2].id() == "sk_a" && written == data);
    }

    // Guns carried: giving, switching (each magazine kept, a draw time),
    // picking one up, saving the loadout.
    {
        ecs::register_items_text(
            "item lo_rounds\n  kind material\n  max_stack 500\nend\n"
            "item lo_shells\n  kind material\n  max_stack 100\nend\n"
            "weapon lo_rifle\n  fire auto\n  damage 20\n  magazine 30\n  ammo lo_rounds\nend\n"
            "weapon lo_shotgun\n  damage 12\n  pellets 8\n  magazine 6\n  draw 0.7\n  ammo lo_shells\nend\n"
            "weapon lo_pistol\n  damage 25\n  magazine 12\n  ammo lo_rounds\nend\n");
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        w.add<ecs::Inventory>(me, ecs::Inventory{});
        ecs::inventory_add(w.get<ecs::Inventory>(me), ecs::ItemInstance{"lo_rounds", 100, 0, {}});
        const bool first = ecs::give_weapon(w, me, "lo_rifle") && w.has<ecs::WeaponState>(me) &&
                           w.get<ecs::WeaponState>(me).weapon_id == "lo_rifle" && w.get<ecs::WeaponState>(me).ammo_in_mag == 30;
        const bool second = ecs::give_weapon(w, me, "lo_shotgun") && w.get<ecs::WeaponState>(me).weapon_id == "lo_rifle";
        const bool again = !ecs::give_weapon(w, me, "lo_shotgun") && !ecs::give_weapon(w, me, "no_such_gun");
        check("loadout: the first gun goes into the hand, the next is carried; no gun twice",
              first && second && again && w.get<ecs::WeaponLoadout>(me).slots.size() == 2);
        // Fire 5 rounds' worth, switch away and back: the magazine is as it was left.
        w.get<ecs::WeaponState>(me).ammo_in_mag = 25;
        const bool to_shotgun = ecs::cycle_weapon(w, me, +1);
        const auto& ws = w.get<ecs::WeaponState>(me);
        const bool drawn = ws.weapon_id == "lo_shotgun" && ws.ammo_in_mag == 6 && ws.cooldown > 0.69f;
        const bool shot_while_drawing = ecs::fire_weapon(w, me, glm::vec3(0), glm::vec3(0, 0, -1), w.get<ecs::WeaponState>(me));
        const bool back = ecs::last_weapon(w, me) && w.get<ecs::WeaponState>(me).weapon_id == "lo_rifle" &&
                          w.get<ecs::WeaponState>(me).ammo_in_mag == 25;
        const bool wrap = ecs::cycle_weapon(w, me, -1) && w.get<ecs::WeaponState>(me).weapon_id == "lo_shotgun";
        check("switching: each magazine kept, the drawn gun waits its draw time, round the list, back to the last",
              to_shotgun && drawn && !shot_while_drawing && back && wrap && !ecs::select_weapon(w, me, 7));
        // Rounds loaded but not yet taken from the bag leave it when the gun is put away.
        ecs::select_weapon(w, me, 0);
        auto& rifle = w.get<ecs::WeaponState>(me);
        ecs::sync_ammo_with_inventory(rifle, w.get<ecs::Inventory>(me));
        const int bag_before = ecs::inventory_count(w.get<ecs::Inventory>(me), "lo_rounds");
        rifle.reserve -= 5;
        rifle.ammo_in_mag += 5;
        ecs::select_weapon(w, me, 1);
        check("switching settles the ammunition: no free rounds",
              ecs::inventory_count(w.get<ecs::Inventory>(me), "lo_rounds") == bag_before - 5);
        // A gun on the ground: picked up, carried; picked up again, its ammunition instead.
        auto pickup = [&](const char* id) {
            const ecs::Entity p = w.create();
            w.add<ecs::Transform>(p, ecs::Transform{});
            w.add<ecs::Interactable>(p, ecs::Interactable{});
            w.add<ecs::Pickup>(p, ecs::Pickup{id, 1});
            return ecs::interact(w, me, p);
        };
        const int shells_before = ecs::inventory_count(w.get<ecs::Inventory>(me), "lo_shells");
        const bool got_pistol = pickup("lo_pistol") && w.get<ecs::WeaponLoadout>(me).slots.size() == 3 &&
                                ecs::inventory_count(w.get<ecs::Inventory>(me), "lo_pistol") == 0;
        const bool shells = pickup("lo_shotgun") && w.get<ecs::WeaponLoadout>(me).slots.size() == 3 &&
                            ecs::inventory_count(w.get<ecs::Inventory>(me), "lo_shells") == shells_before + 6;
        check("pickups: a gun joins those carried; one already carried gives a magazine of its ammunition",
              got_pistol && shells);
        // A bare gun in hand (no loadout yet) is the loadout's first; the loadout saves.
        ecs::World w2;
        const ecs::Entity other = w2.create();
        ecs::WeaponState lone; lone.weapon_id = "lo_pistol"; lone.ammo_in_mag = 3;
        w2.add<ecs::WeaponState>(other, lone);
        const bool made = ecs::give_weapon(w2, other, "lo_rifle") && w2.get<ecs::WeaponLoadout>(other).slots[0].weapon_id == "lo_pistol" &&
                          w2.get<ecs::WeaponLoadout>(other).slots[0].ammo_in_mag == 3;
        std::vector<uint8_t> buf;
        ecs::serialize_loadout(&w.get<ecs::WeaponLoadout>(me), buf);
        ecs::WeaponLoadout back_l;
        ecs::deserialize_loadout(&back_l, buf.data(), buf.size());
        const auto& l = w.get<ecs::WeaponLoadout>(me);
        check("loadout: made from the gun in hand; saved and read back",
              made && back_l.slots.size() == l.slots.size() && back_l.current == l.current && back_l.last == l.last &&
              back_l.slots[0].ammo_in_mag == l.slots[0].ammo_in_mag);
    }

    // Weapon slots: a limit on the guns carried; more go into the bag and come
    // out of it into a slot; stowing; rounds neither made nor lost.
    {
        ecs::register_items_text("weapon lo_smg\n  fire auto\n  damage 14\n  magazine 25\n  ammo lo_rounds\nend\n");
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        w.add<ecs::Inventory>(me, ecs::Inventory{});
        ecs::inventory_add(w.get<ecs::Inventory>(me), ecs::ItemInstance{"lo_rounds", 200, 0, {}});
        auto L = [&]() -> ecs::WeaponLoadout& { return w.get<ecs::WeaponLoadout>(me); };
        auto bag = [&](const char* id) { return ecs::inventory_count(w.get<ecs::Inventory>(me), id); };
        auto hand = [&]() { return w.has<ecs::WeaponState>(me) ? w.get<ecs::WeaponState>(me).weapon_id : std::string(); };
        auto cell = [&](const char* id) {
            const auto& its = w.get<ecs::Inventory>(me).items;
            for (size_t i = 0; i < its.size(); ++i)
                if (its[i].def_id == id) return i;
            return its.size();
        };
        auto rounds = [&]() {   // lo_rounds in the bag and in every magazine that loads them
            int n = bag("lo_rounds");
            const auto& lo = L();
            for (size_t i = 0; i < lo.slots.size(); ++i) {
                const ecs::WeaponDef* d = ecs::find_weapon(lo.slots[i].weapon_id);
                if (!d || d->ammo_item != "lo_rounds") continue;
                const bool held = static_cast<int>(i) == lo.current && w.has<ecs::WeaponState>(me);
                n += held ? w.get<ecs::WeaponState>(me).ammo_in_mag : lo.slots[i].ammo_in_mag;
            }
            return n;
        };
        ecs::set_weapon_slots(w, me, 3);
        const bool empty_start = L().slots.size() == 3 && L().current == -1 && hand().empty();
        const bool three = ecs::give_weapon(w, me, "lo_rifle") && hand() == "lo_rifle" && ecs::give_weapon(w, me, "lo_shotgun") &&
                           ecs::give_weapon(w, me, "lo_pistol") && hand() == "lo_rifle";
        const bool full = !ecs::give_weapon(w, me, "lo_smg") && ecs::loadout_free_slot(L()) == -1;
        const int r0 = bag("lo_rounds");
        const bool bagged = ecs::receive_weapon(w, me, "lo_smg") == ecs::GunReceived::Bagged && bag("lo_smg") == 1 &&
                            bag("lo_rounds") == r0 + 25 && ecs::loadout_count(L()) == 3;
        const bool had = ecs::receive_weapon(w, me, "lo_smg") == ecs::GunReceived::Ammo && bag("lo_smg") == 1 &&
                         bag("lo_rounds") == r0 + 50;
        check("weapon slots: an empty hand takes the first gun; three carried; a fourth goes into the bag with a magazine",
              empty_start && three && full && bagged && had);

        const int shells0 = bag("lo_shells");
        const bool stowed = ecs::stow_weapon(w, me, 1) && !ecs::slot_filled(L(), 1) && L().slots.size() == 3 &&
                            bag("lo_shotgun") == 1 && bag("lo_shells") == shells0 + 6 && hand() == "lo_rifle";
        const bool skip = ecs::cycle_weapon(w, me, +1) && hand() == "lo_pistol" && ecs::cycle_weapon(w, me, +1) &&
                          hand() == "lo_rifle" && !ecs::select_weapon(w, me, 1);
        check("stowing: the gun goes into the bag with its magazine's rounds; its slot stays, empty, and switching skips it",
              stowed && skip);

        const int before = rounds();
        const bool into_free = ecs::use_item(w, me, w.get<ecs::Inventory>(me), cell("lo_smg")) &&
                               L().slots[1].weapon_id == "lo_smg" && L().slots[1].ammo_in_mag == 25 && hand() == "lo_rifle" &&
                               bag("lo_smg") == 0 && rounds() == before;
        const int before2 = rounds();
        const bool swap = ecs::use_item(w, me, w.get<ecs::Inventory>(me), cell("lo_shotgun")) &&
                          L().slots[0].weapon_id == "lo_shotgun" && hand() == "lo_shotgun" && bag("lo_rifle") == 1 &&
                          w.get<ecs::WeaponState>(me).ammo_in_mag == 6 && rounds() == before2;
        const bool named = ecs::equip_weapon_from_inventory(w, me, "lo_rifle", 2) && L().slots[2].weapon_id == "lo_rifle" &&
                           bag("lo_pistol") == 1 && hand() == "lo_shotgun" && !ecs::equip_weapon_from_inventory(w, me, "lo_rifle", 0) &&
                           !ecs::equip_weapon_from_inventory(w, me, "lo_pistol", 5);
        check("from the bag: into an empty slot; with all full in place of the gun in hand (drawn) or a slot named; "
              "rounds neither made nor lost",
              into_free && swap && named);

        const bool hand_stowed = ecs::stow_weapon(w, me, 0) && hand() == "lo_smg" && ecs::stow_weapon(w, me, 1) &&
                                 hand() == "lo_rifle" && ecs::stow_weapon(w, me, 2) && hand().empty() && L().current == -1 &&
                                 ecs::loadout_count(L()) == 0 && !ecs::cycle_weapon(w, me, 1);
        const bool regive = ecs::use_item(w, me, w.get<ecs::Inventory>(me), cell("lo_pistol")) && hand() == "lo_pistol" &&
                            L().current == 0;
        check("stowing the gun in hand draws another; with none left the hand is empty, and the next gun goes into it",
              hand_stowed && regive);

        w.get<ecs::Inventory>(me).max_slots = static_cast<int>(w.get<ecs::Inventory>(me).items.size());
        const bool refused = !ecs::stow_weapon(w, me, 0) && hand() == "lo_pistol" && ecs::slot_filled(L(), 0);
        w.get<ecs::Inventory>(me).max_slots = 20;
        std::vector<uint8_t> buf;
        ecs::serialize_loadout(&L(), buf);
        ecs::WeaponLoadout back;
        ecs::deserialize_loadout(&back, buf.data(), buf.size());
        std::vector<uint8_t> v1;   // a loadout saved before weapon slots
        ecs::detail::put_i32(v1, 1);
        ecs::detail::put_i32(v1, 1);
        ecs::detail::put_str(v1, "lo_rifle");
        ecs::detail::put_i32(v1, 7);
        ecs::detail::put_i32(v1, 0);
        ecs::detail::put_i32(v1, -1);
        ecs::WeaponLoadout old;
        ecs::deserialize_loadout(&old, v1.data(), v1.size());
        check("a full bag refuses a gun; weapon slots are saved (empty ones too); an older loadout has no limit",
              refused && back.max_slots == 3 && back.slots.size() == 3 && back.slots[0].weapon_id == "lo_pistol" &&
              back.slots[1].weapon_id.empty() && old.max_slots == 0 && old.slots.size() == 1 && old.slots[0].ammo_in_mag == 7);

        ecs::World w3;
        const ecs::Entity e3 = w3.create();
        w3.add<ecs::Inventory>(e3, ecs::Inventory{});
        for (const char* g : {"lo_rifle", "lo_shotgun", "lo_pistol", "lo_smg"}) ecs::give_weapon(w3, e3, g);
        ecs::select_weapon(w3, e3, 3);
        ecs::set_weapon_slots(w3, e3, 2);
        const auto& l3 = w3.get<ecs::WeaponLoadout>(e3);
        check("fewer weapon slots: the guns beyond go into the bag, never the one in hand",
              ecs::loadout_count(l3) == 2 && l3.slots.size() == 2 && l3.slots[0].weapon_id == "lo_rifle" &&
              l3.slots[1].weapon_id == "lo_smg" && l3.current == 1 && w3.get<ecs::WeaponState>(e3).weapon_id == "lo_smg" &&
              ecs::inventory_count(w3.get<ecs::Inventory>(e3), "lo_pistol") == 1 &&
              ecs::inventory_count(w3.get<ecs::Inventory>(e3), "lo_shotgun") == 1);
    }

    // Spread: each pellet its own direction, evenly round the aim (small,
    // consecutive seeds used to give every pellet the same corner of the cone).
    {
        ecs::register_items_text("weapon sp_shotgun\n  damage 5\n  pellets 9\n  spread 5\n  magazine 6\n  range 50\nend\n");
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        ecs::WeaponState ws;
        ws.weapon_id = "sp_shotgun";
        ws.ammo_in_mag = 6;
        std::vector<ecs::ShotTrace> shots;
        const bool fired = ecs::fire_weapon(w, me, glm::vec3(0), glm::vec3(0, 0, -1), ws, nullptr, 3, nullptr, &shots);
        bool distinct = shots.size() == 9, inside = true;
        glm::vec3 mean(0.0f);
        float widest = 0.0f;
        for (size_t i = 0; i < shots.size(); ++i) {
            const glm::vec3 d = glm::normalize(shots[i].end - shots[i].start);
            mean += d;
            const float ang = glm::degrees(std::acos(std::clamp(-d.z, -1.0f, 1.0f)));
            inside = inside && ang <= 5.01f;
            widest = std::max(widest, ang);
            for (size_t j = 0; j < i; ++j)
                distinct = distinct && glm::length(d - glm::normalize(shots[j].end - shots[j].start)) > 1e-4f;
        }
        mean = glm::normalize(mean);
        const float bias = glm::degrees(std::acos(std::clamp(-mean.z, -1.0f, 1.0f)));
        check("a shotgun's pellets spread: each its own way, within the cone, round the aim (no shared bias)",
              fired && distinct && inside && widest > 2.0f && bias < 2.0f);
    }

    // An aimed ability with a spread goes off its aim, each time a little
    // differently, never wider than its cone (soldiers miss at range).
    {
        ecs::register_items_text("ability sp_shot\n  target aimed\n  range 40\n  spread 4\n  damage 1 kinetic\nend\n");
        const ecs::AbilityDef* sd = ecs::find_ability_def("sp_shot");
        bool parsed = sd && std::abs(sd->spread - 4.0f) < 1e-4f, inside = true, varied = false;
        glm::vec3 first(0.0f);
        float widest = 0.0f;
        if (sd) {
            ecs::World aw;
            const ecs::Entity me = aw.create();
            for (int i = 0; i < 40; ++i) {
                ecs::AbilityCastInput ci;
                ci.origin = glm::vec3(0.0f);
                ci.aim = glm::vec3(0.0f, 0.0f, -1.0f);
                const ecs::AbilityFired f = ecs::ability_detail::fire(aw, me, *sd, -1, ci, nullptr, nullptr);
                const float ang = glm::degrees(std::acos(std::clamp(-f.dir.z, -1.0f, 1.0f)));
                inside = inside && ang <= 4.01f;
                widest = std::max(widest, ang);
                if (i == 0) first = f.dir;
                else varied = varied || glm::length(f.dir - first) > 1e-4f;
            }
        }
        check("an aimed ability with a spread goes off its aim -- differently each time, within its cone",
              parsed && inside && varied && widest > 1.5f);
    }

    // Abilities that fly (`speed`, `arc`): they take effect where they land,
    // not at once; they pass the caster's own side; effect blocks load.
    {
        const char* data =
            "ability fl_bolt\n  target aimed\n  range 40\n  damage 25 fire\n  speed 20\n  vfx fl_bolt\nend\n"
            "ability fl_bomb\n  target area_at_aim\n  range 30\n  radius 3\n  damage 50 explosive\n  speed 12\n  arc 9.8\nend\n"
            "ability fl_jab\n  target aimed\n  range 5\n  damage 5 physical\n  effect Speed -2 3\nend\n"
            "effect fl_bolt_trail\n  layer core rate 100 life 0.1 0.2 size 0.4 0.1 color 4 2 0.5 1\nend\n";
        ecs::register_items_text(data);
        const ecs::AbilityDef* bolt = ecs::find_ability_def("fl_bolt");
        const ecs::AbilityDef* bomb = ecs::find_ability_def("fl_bomb");
        const ecs::AbilityDef* jab = ecs::find_ability_def("fl_jab");
        ecs::World w;
        auto actor = [&](glm::vec3 at, const char* team) {
            const ecs::Entity e = w.create();
            ecs::Transform tr; tr.position = at;
            w.add<ecs::Transform>(e, tr);
            ecs::AttributeSet a; a.define("Health", 100.0f, 0.0f, 100.0f); a.define("Speed", 5.0f, 0.0f, 10.0f);
            w.add<ecs::AttributeSet>(e, a);
            ecs::CombatActor ca; ca.hurt_radius = 0.5f; ca.hurt_height = 0.0f;
            w.add<ecs::CombatActor>(e, ca);
            ecs::GameplayTags g; g.add(team);
            w.add<ecs::GameplayTags>(e, g);
            return e;
        };
        const ecs::Entity me = actor({0, 1, 0}, "team.player");
        const ecs::Entity foe = actor({0, 1, -10}, "team.enemy");
        const ecs::Entity pal = actor({0, 1, -5}, "team.enemy");
        ecs::AbilityCastInput ci;
        ci.origin = {0, 1, 0}; ci.aim = {0, 0, -1}; ci.caster_pos = {0, 1, 0};
        const ecs::AbilityFired f = ecs::ability_detail::fire(w, me, *bolt, -1, ci, nullptr, nullptr);
        const bool launched = f.launched && w.has<ecs::AbilityShots>(me) && w.get<ecs::AbilityShots>(me).shots.size() == 1 &&
                              w.get<ecs::AttributeSet>(pal).get("Health") == 100.0f;
        std::vector<ecs::AbilityImpact> impacts;
        std::vector<ecs::AbilityFlight> flights;
        float t_hit = -1.0f;
        for (int i = 0; i < 60 && t_hit < 0.0f; ++i) {
            ecs::tick_ability_shots(w, 1.0f / 60.0f, nullptr, nullptr, &impacts, &flights);
            if (!impacts.empty()) t_hit = (i + 1) / 60.0f;
        }
        check("a flying ability does nothing at once, flies, and hits the first one in its way when it gets there",
              launched && !flights.empty() && impacts.size() == 1 && impacts[0].on_actor &&
              std::fabs(t_hit - 0.225f) < 0.04f && w.get<ecs::AttributeSet>(pal).get("Health") == 75.0f &&
              w.get<ecs::AttributeSet>(foe).get("Health") == 100.0f && w.get<ecs::AbilityShots>(me).shots.empty());

        // The world is moved under it while it flies (floating origin), and back.
        for (const glm::vec3 by : {glm::vec3(-3008.0f, 0.0f, 1984.0f), glm::vec3(3008.0f, 0.0f, -1984.0f)}) {
            ci.origin = ci.caster_pos = w.get<ecs::Transform>(me).position;
            ecs::ability_detail::fire(w, me, *bolt, -1, ci, nullptr, nullptr);
            w.registry().get_or_emplace<ecs::AbilityZones>(me).zones.assign(1, {"fire", glm::vec3(1.0f, 2.0f, 3.0f), 5.0f, 9.0f});
            w.registry().get_or_emplace<ecs::Movement>(me).state.mantle_top = glm::vec3(4.0f, 5.0f, 6.0f);
            ecs::tick_ability_shots(w, 1.0f / 60.0f, nullptr, nullptr, &impacts, &flights);
            impacts.clear();
            const float before = w.get<ecs::AttributeSet>(pal).get("Health");
            w.each<ecs::Transform>([&](ecs::Entity, ecs::Transform& t) { t.position += by; });
            ecs::move_gameplay_places(w, by);
            for (int i = 0; i < 60 && impacts.empty(); ++i) ecs::tick_ability_shots(w, 1.0f / 60.0f, nullptr, nullptr, &impacts, &flights);
            check("one that flies while the world is moved hits all the same, and the burning ground and the ledge move along",
                  impacts.size() == 1 && impacts[0].on_actor && w.get<ecs::AttributeSet>(pal).get("Health") == before - 25.0f &&
                      w.get<ecs::AbilityZones>(me).zones[0].pos == glm::vec3(1.0f, 2.0f, 3.0f) + by && w.get<ecs::Movement>(me).state.mantle_top == glm::vec3(4.0f, 5.0f, 6.0f) + by);
        }
        w.get<ecs::AbilityZones>(me).zones.clear();
        w.get<ecs::AttributeSet>(pal).define("Health", 75.0f, 0.0f, 100.0f);
        ci.origin = ci.caster_pos = {0, 1, 0};
        impacts.clear();

        // The enemy side's jab passes its own (pal is in the way) and reaches the player.
        ecs::AbilityCastInput ej;
        ej.origin = {0, 1, -10}; ej.aim = {0, 0, 1}; ej.caster_pos = {0, 1, -10};
        const ecs::AbilityFired j = ecs::ability_detail::fire(w, foe, *jab, -1, ej, nullptr, nullptr);
        check("an attack passes its own side and reaches the other",
              !j.on_actor && w.get<ecs::AttributeSet>(pal).get("Health") == 75.0f);
        ej.origin = {0, 1, -4};
        const ecs::AbilityFired j2 = ecs::ability_detail::fire(w, foe, *jab, -1, ej, nullptr, nullptr);
        check("...when in reach: damage and its lasting effect",
              j2.on_actor && w.get<ecs::AttributeSet>(me).get("Health") == 95.0f);

        // A thrown bomb falls on the ground (a plane at y = 0) and goes off there.
        const ecs::WorldRayFn ground = [](const glm::vec3& o, const glm::vec3& d, float max_t, float& tt, glm::vec3& n) {
            if (d.y >= -1e-4f || o.y < 0.0f) return false;
            tt = -o.y / d.y;
            if (tt > max_t) return false;
            n = glm::vec3(0, 1, 0);
            return true;
        };
        ecs::World w2;
        const ecs::Entity thrower = w2.create();
        w2.add<ecs::Transform>(thrower, ecs::Transform{});
        const ecs::Entity near = w2.create();
        ecs::Transform nt; nt.position = {0, 0.5f, -13.0f};   // ~1.3 m from where it lands
        w2.add<ecs::Transform>(near, nt);
        ecs::AttributeSet na; na.define("Health", 100.0f, 0.0f, 100.0f);
        w2.add<ecs::AttributeSet>(near, na);
        ecs::AbilityCastInput ti;
        ti.origin = {0, 1.5f, 0}; ti.aim = glm::normalize(glm::vec3(0, 0.5f, -1)); ti.caster_pos = {0, 1, 0};
        ecs::ability_detail::fire(w2, thrower, *bomb, -1, ti, &ground, nullptr);
        std::vector<ecs::AbilityImpact> booms;
        for (int i = 0; i < 300 && booms.empty(); ++i) ecs::tick_ability_shots(w2, 1.0f / 60.0f, &ground, nullptr, &booms, nullptr);
        // 12 m/s at 26.6 degrees from 1.5 m, falling at 9.8: it comes down after 1.33 s, 14.3 m out.
        const bool landed = booms.size() == 1 && std::fabs(booms[0].point.y) < 0.05f && std::fabs(booms[0].point.z + 14.25f) < 0.4f;
        check("a thrown one arcs down, lands on the ground and goes off around where it landed",
              landed && w2.get<ecs::AttributeSet>(near).get("Health") == 50.0f);

        // Data: written back, and effect blocks (not an ability's `effect` line).
        const std::string back = ecs::ability_def_text(*bomb);
        const ecs::ItemsDoc doc = ecs::parse_items_doc(data);
        check("speed and arc are written back; an effect block is kept as written, an ability's effect line is not a block",
              back.find("  speed 12\n") != std::string::npos && back.find("  arc 9.8\n") != std::string::npos &&
              doc.entries.size() == 4 && doc.entries[3].is("effect") && doc.entries[3].id() == "fl_bolt_trail" &&
              jab->target_effects.size() == 1 && schizo::vfx::find_effect("fl_bolt_trail") &&
              schizo::vfx::find_effect("Speed") == nullptr);
    }

    // Gear: worn from the bag, swapped back into it, armour that takes damage
    // off, items with a description and an ability.
    {
        const char* data =
            "item gr_helmet\n  name Helmet\n  kind armor\n  slot head\n  mod Health 20\n  mod resist.physical 0.25\n"
            "  about +20 health, a quarter less damage\nend\n"
            "item gr_hood\n  name Hood\n  kind armor\n  slot head\n  mod Mana 40\nend\n"
            "item gr_bomb\n  name Bomb\n  kind consumable\n  max_stack 5\n  casts gr_blast\nend\n";
        ecs::register_items_text(data);
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::AttributeSet>(me, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(me).define("Health", 100, 0, 100);
        w.get<ecs::AttributeSet>(me).define("Mana", 50, 0, 50);
        w.add<ecs::Inventory>(me, ecs::Inventory{});
        auto& inv = w.get<ecs::Inventory>(me);
        ecs::inventory_add(inv, ecs::ItemInstance{"gr_helmet", 1, 0, {}});
        ecs::inventory_add(inv, ecs::ItemInstance{"gr_hood", 1, 0, {}});
        ecs::inventory_add(inv, ecs::ItemInstance{"gr_bomb", 2, 0, {}});
        const bool worn = ecs::use_item(w, me, w.get<ecs::Inventory>(me), 0) &&
                          ecs::inventory_count(w.get<ecs::Inventory>(me), "gr_helmet") == 0 &&
                          w.get<ecs::AttributeSet>(me).find("Health")->max == 120.0f;
        const float dealt = ecs::apply_damage(w, me, ecs::DamageInfo{40.0f, "physical"});
        check("gear: Use puts it on from the bag; its bonuses and armour (an attribute it lacked) apply",
              worn && std::fabs(dealt - 30.0f) < 0.01f);
        const bool swap = ecs::equip_from_inventory(w, me, "gr_hood", nullptr) &&
                          ecs::inventory_count(w.get<ecs::Inventory>(me), "gr_helmet") == 1 &&
                          ecs::inventory_count(w.get<ecs::Inventory>(me), "gr_hood") == 0 &&
                          w.get<ecs::AttributeSet>(me).find("Health")->max == 100.0f &&
                          w.get<ecs::AttributeSet>(me).find("Mana")->max == 90.0f &&
                          w.get<ecs::AttributeSet>(me).get("resist.physical") == 0.0f;
        const bool off = ecs::unequip_to_inventory(w, me, "head") && ecs::inventory_count(w.get<ecs::Inventory>(me), "gr_hood") == 1 &&
                         w.get<ecs::AttributeSet>(me).find("Mana")->max == 50.0f && !ecs::unequip_to_inventory(w, me, "head");
        const bool not_owned = !ecs::equip_from_inventory(w, me, "gr_nothing", nullptr);
        check("gear: another in the same slot sends the first back to the bag; taking it off returns it; nothing from nowhere",
              swap && off && not_owned);
        size_t bomb = 0;
        for (size_t i = 0; i < w.get<ecs::Inventory>(me).items.size(); ++i)
            if (w.get<ecs::Inventory>(me).items[i].def_id == "gr_bomb") bomb = i;
        const bool thrown = ecs::use_item(w, me, w.get<ecs::Inventory>(me), bomb) && w.has<ecs::AbilityRequests>(me) &&
                            w.get<ecs::AbilityRequests>(me).ids.size() == 1 && w.get<ecs::AbilityRequests>(me).ids[0] == "gr_blast" &&
                            ecs::inventory_count(w.get<ecs::Inventory>(me), "gr_bomb") == 1;
        const ecs::ItemDef* h = ecs::find_item("gr_helmet");
        const std::string text = ecs::item_def_text(*ecs::find_item("gr_bomb")) + ecs::item_def_text(*h) +
                                 ecs::weapon_def_text(*ecs::find_weapon("lo_shotgun"));
        check("items: an ability asked for when used; about, casts and draw written back",
              thrown && h->description == "+20 health, a quarter less damage" &&
              text.find("  casts gr_blast\n") != std::string::npos && text.find("  about +20 health") != std::string::npos &&
              text.find("  draw 0.7\n") != std::string::npos);
    }

    // D0: life and death.
    {
        ecs::World w;
        ecs::GameplayEventBus bus;
        int died_events = 0;
        bus.subscribe("died", [&died_events](const ecs::GameplayEvent&) { ++died_events; });
        ecs::Rng rng(7);
        auto creature = [&](float hp, bool respawns) {
            const ecs::Entity e = w.create();
            w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
            w.get<ecs::AttributeSet>(e).define("Health", 100, 0, 100);
            w.get<ecs::AttributeSet>(e).set("Health", hp);
            ecs::Mortal m;
            m.corpse_time = 1.0f;
            m.respawns = respawns;
            m.loot.push_back({"d0_coin", 1.0f, 1.0f, 2, 2, 0});
            w.add<ecs::Mortal>(e, m);
            return e;
        };
        const ecs::Entity foe = creature(10.0f, false);
        const ecs::Entity me = creature(50.0f, true);
        std::vector<ecs::LifeEvent> ev;
        ecs::tick_life(w, 0.1f, &bus, rng, ev);
        bus.flush();
        const bool alive = ev.empty() && !ecs::is_dead(w, foe);
        ecs::apply_damage(w, foe, ecs::DamageInfo{25.0f, "kinetic"});
        ecs::tick_life(w, 0.1f, &bus, rng, ev);
        bus.flush();
        check("life: health at zero is death -- tagged, announced, its loot dropped",
              alive && ev.size() == 1 && ev[0].kind == ecs::LifeEvent::Kind::Died && ev[0].entity == foe &&
              ecs::is_dead(w, foe) && died_events == 1 && ev[0].loot.size() == 1 && ev[0].loot[0].def_id == "d0_coin" &&
              ev[0].loot[0].quantity == 2);
        ev.clear();
        for (int i = 0; i < 8; ++i) ecs::tick_life(w, 0.1f, &bus, rng, ev);
        const bool not_yet = ev.empty();
        for (int i = 0; i < 5; ++i) ecs::tick_life(w, 0.1f, &bus, rng, ev);
        check("life: the body is removed after its corpse time, once", not_yet && ev.size() == 1 &&
              ev[0].kind == ecs::LifeEvent::Kind::Removed && died_events == 1);
        ev.clear();
        w.get<ecs::AttributeSet>(me).set("Health", 0.0f);
        ecs::tick_life(w, 0.1f, &bus, rng, ev);
        const bool me_dead = ecs::is_dead(w, me);
        for (int i = 0; i < 30; ++i) ecs::tick_life(w, 0.1f, &bus, rng, ev);
        bool respawned = false;
        for (const auto& e : ev) respawned |= e.kind == ecs::LifeEvent::Kind::Respawn && e.entity == me;
        check("life: one who respawns comes back with full health, not removed",
              me_dead && respawned && !ecs::is_dead(w, me) && w.get<ecs::AttributeSet>(me).get("Health") == 100.0f);
        std::vector<uint8_t> buf;
        ecs::serialize_mortal(&w.get<ecs::Mortal>(foe), buf);
        ecs::Mortal back;
        ecs::deserialize_mortal(&back, buf.data(), buf.size());
        ecs::register_life_components();
        check("life: Mortal saves its settings, not its death; authorable",
              back.corpse_time == 1.0f && !back.respawns && back.loot.size() == 1 && back.loot[0].min_qty == 2 &&
              !back.dead && ecs::find_authorable("Mortal") != nullptr);
    }

    // C6: a save made in Play -- the player's place and the game state.
    {
        ecs::register_persistence_components();
        ecs::World w;
        const ecs::Entity pl = w.create();
        w.add<ecs::SaveId>(pl, ecs::SaveId{ecs::kSaveKeyPlayer});
        w.add<ecs::AttributeSet>(pl, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(pl).define("Health", 100, 0, 100);
        w.get<ecs::AttributeSet>(pl).set("Health", 35.0f);
        const ecs::Entity fl = w.create();
        w.add<ecs::SaveId>(fl, ecs::SaveId{ecs::kSaveKeyWorldFlags});
        w.add<ecs::WorldFlags>(fl, ecs::WorldFlags{});
        ecs::set_world_flag(w.get<ecs::WorldFlags>(fl), "door.open", 1);
        ecs::PlaySave s;
        s.has_player = true;
        s.position = glm::vec3(1.5f, -2.25f, 1000.125f);
        s.rotation = glm::normalize(glm::quat(0.9f, 0.0f, 0.43f, 0.0f));
        s.camera = glm::normalize(glm::quat(0.98f, 0.2f, 0.0f, 0.0f));
        s.play_time = 12.5;
        s.game = ecs::SaveGame::capture(w);
        ecs::PlaySave r;
        const bool parsed = ecs::PlaySave::from_text(s.to_text(), r);
        check("play save: the player's place and look come back exactly",
              parsed && r.has_player && r.position == s.position && r.rotation == s.rotation && r.camera == s.camera &&
              r.play_time == 12.5);
        // Changed after the save, then loaded: back as it was.
        w.get<ecs::AttributeSet>(pl).set("Health", 90.0f);
        ecs::set_world_flag(w.get<ecs::WorldFlags>(fl), "door.open", 0);
        r.game.apply(w);
        check("play save: loading puts the game state back (health, world flags)",
              w.get<ecs::AttributeSet>(pl).get("Health") == 35.0f && ecs::world_flag(w.get<ecs::WorldFlags>(fl), "door.open") == 1);
        // What is different in the scene.
        using Object = ecs::PlaySave::Object;
        Object moved;
        moved.id = 4556123987ull;
        moved.placed = moved.hung = moved.gameplay = true;
        moved.position = {1.1f, -2.0f, 3e-7f};
        moved.rotation = glm::normalize(glm::quat(0.5f, 0.1f, 0.2f, 0.3f));
        moved.scale = {1.0f, 2.0f, 0.333333f};
        moved.parent = 77;
        moved.on = 0;
        moved.components = {"Attributes\t0011ff", "Tags\t"};
        moved.script = "coins\tint\t3\nline two \\n";
        Object gone;
        gone.id = 5;
        gone.gone = true;
        Object bare;                            // it had components, and has none now
        bare.id = 6;
        bare.gameplay = true;
        s.has_world = true;
        s.scene = "scenes/the old mill.scene";
        s.objects = {moved, gone, bare};
        s.placed = {{"assets/prefabs/big wolf.prefab", 77, {moved, gone}}, {"a.prefab", 0, {bare}}};
        s.placed[0].parts[0].id = s.placed[0].parts[1].id = s.placed[1].parts[0].id = 0;     // parts go by their order
        s.loot = {{{4.0f, 5.0f, 6.0f}, "00aa"}};
        ecs::PlaySave w2;
        const bool    read = ecs::PlaySave::from_text(s.to_text(), w2);
        const Object* m    = w2.objects.size() == 3 ? &w2.objects[0] : nullptr;
        check("play save: what is different in the scene comes back exactly",
              read && w2.has_world && w2.scene == s.scene && m && m->id == moved.id && m->placed && m->position == moved.position &&
              m->rotation == moved.rotation && m->scale == moved.scale && m->hung && m->parent == 77 && m->on == 0 &&
              m->components == moved.components && m->script == moved.script && w2.objects[1].gone && !w2.objects[1].placed &&
              w2.objects[2].gameplay && w2.objects[2].components.empty() && w2.objects[2].on == -1);
        check("play save: and so do placed prefabs, loot and the player",
              w2.placed.size() == 2 && w2.placed[0].prefab == s.placed[0].prefab && w2.placed[0].spawner == 77 &&
              w2.placed[0].parts.size() == 2 && w2.placed[0].parts[0].script == moved.script && w2.placed[0].parts[1].gone &&
              w2.placed[1].spawner == 0 && w2.placed[1].parts.size() == 1 && w2.loot.size() == 1 &&
              w2.loot[0].position == s.loot[0].position && w2.loot[0].pickup == "00aa" && w2.position == s.position &&
              w2.game.entries.size() == s.game.entries.size() && w2.to_text() == s.to_text());
        ecs::PlaySave bad;
        check("play save: not a save is refused", !ecs::PlaySave::from_text("SAVEGAME 0\n", bad));
    }

    // Project scene objects are queued once on resolution, including delayed impacts.
    {
        const auto doc = ecs::parse_items_doc(
            "ability place_test\n target self\n spawn_prefab assets/prefabs/test wall.prefab\n"
            " spawn_offset 2 0.25\n spawn_health 40\n spawn_hurtbox 0.7 0.5\n spawn_lifetime 8\n spawn_limit 2\nend\n");
        auto def = ecs::parse_abilities_text(ecs::ability_def_text(doc.entries.at(0).as<ecs::AbilityDef>())).at(0);
        check("ability object: editor preserves prefab, offsets and lifecycle",
              def.spawn_prefab == "assets/prefabs/test wall.prefab" && def.spawn_health == 40 &&
              def.spawn_lifetime == 8 && def.spawn_limit == 2 && def.spawn_hurt_radius == .7f && def.spawn_hurt_height == .5f);
        ecs::World w;
        const auto caster = w.create();
        ecs::AbilityCastInput in;
        in.aim = glm::vec3(1,0,0);
        in.caster_pos = glm::vec3(4,1,0);
        ecs::ability_detail::fire(w,caster,def,0,in,nullptr,nullptr);
        auto& pending = w.registry().ctx().get<ecs::AbilityObjectRequests>().pending;
        check("ability object: self placement uses caster, facing and offset",
              pending.size() == 1 && pending[0].caster == caster && pending[0].position == glm::vec3(6,1.25f,0));
        pending.clear();
        def.speed = 10; def.range = 5; def.targeting = ecs::AbilityTargeting::AreaAtAim;
        ecs::register_ability_def(def);
        ecs::ability_detail::fire(w,caster,def,0,in,nullptr,nullptr);
        check("ability object: flight waits for impact", pending.empty());
        ecs::WorldRayFn wall = [](const auto&, const auto&, float, float& t, glm::vec3& n) {
            t = 1; n = glm::vec3(-1,0,0); return true;
        };
        ecs::tick_ability_shots(w,.2f,&wall,nullptr);
        ecs::tick_ability_shots(w,.2f,&wall,nullptr);
        check("ability object: one impact queues exactly one instance", pending.size() == 1 && pending[0].position == glm::vec3(3,.25f,0));
        pending.clear();
        w.registry().ctx().emplace<ecs::DamageAuthority>().authoritative = false;
        ecs::queue_ability_object(w,caster,def,in.origin,in.aim);
        check("ability object: predicting a guest cast has no physical side effects", pending.empty());
    }

    // C5: casting -- cast time, channel, targeting, the bar, abilities as data.
    {
        ecs::register_items_text(
            "ability c5_bolt\n  name Bolt\n  cost Mana 20\n  cooldown 3\n  cast 0.5\n  target aimed\n  range 30\n"
            "  damage 25 fire\n  vfx bolt\nend\n"
            "ability c5_nova\n  cost Mana 10\n  target area\n  radius 4\n  damage 10\n  effect Speed -2 3\n  self Mana 5\nend\n"
            "ability c5_beam\n  channel 2 0.5\n  target aimed\n  damage 5\n  cooldown 1\nend\n"
            "ability c5_heal\n  cast 1\n  still\n  self Health 30\n  target self\nend\n"
            "ability c5_blast\n  target area_at_aim\n  range 12\n  radius 2\n  damage 50\nend\n");
        ecs::World w;
        ecs::GameplayEventBus bus;
        std::vector<std::string> seen;
        for (const char* n : {"ability.cast", "ability.fire", "ability.hit", "ability.interrupted", "ability.end"})
            bus.subscribe(n, [&seen](const ecs::GameplayEvent& ev) { seen.push_back(ev.name + ":" + ev.param); });
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        w.add<ecs::AttributeSet>(me, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(me).define("Mana", 100, 0, 100);
        w.get<ecs::AttributeSet>(me).define("Health", 50, 0, 100);
        auto foe = [&](glm::vec3 pos) {
            const ecs::Entity e = w.create();
            ecs::Transform tf; tf.position = pos;
            w.add<ecs::Transform>(e, tf);
            w.add<ecs::CombatActor>(e, ecs::CombatActor{});
            w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
            w.get<ecs::AttributeSet>(e).define("Health", 100, 0, 100);
            w.get<ecs::AttributeSet>(e).define("Speed", 5, 0, 10);
            return e;
        };
        const ecs::Entity ahead = foe(glm::vec3(0, 0, -10));
        const ecs::Entity near1 = foe(glm::vec3(2, 0, 1));
        const ecs::Entity far1 = foe(glm::vec3(30, 0, 0));
        const ecs::Entity at_aim = foe(glm::vec3(0, 0, -12) + glm::vec3(1, 0, 0));
        auto hp = [&](ecs::Entity e) { return w.get<ecs::AttributeSet>(e).get("Health"); };
        ecs::AbilityBar bar;
        bar.slots = {"c5_bolt", "c5_nova", "c5_beam", "c5_heal", "c5_blast"};
        const ecs::CombatActor ca{};
        ecs::AbilityCastInput in;
        in.origin = glm::vec3(0, ca.hurt_height, 0);
        in.aim = glm::vec3(0, 0, -1);
        float dt = 0.1f;
        auto frame = [&](int pressed, bool held, bool moving = false) {
            in.pressed = pressed; in.held = held; in.moving = moving;
            std::vector<ecs::AbilityFired> f;
            const int n = ecs::step_ability_bar(w, me, bar, in, nullptr, &bus, dt, &f);
            bus.flush();
            return n;
        };
        // A cast: nothing for 0.5 s, then it goes off at the one aimed at.
        int fired = frame(0, true);
        for (int i = 0; i < 3; ++i) fired += frame(-1, true);
        const bool waited = fired == 0 && hp(ahead) == 100.0f && bar.casting == 0;
        fired += frame(-1, true);
        check("cast: goes off after its cast time at the one aimed at, cost paid",
              waited && fired == 1 && hp(ahead) == 75.0f && w.get<ecs::AttributeSet>(me).get("Mana") == 80.0f);
        check("cast: then cools down", bar.cooldown[0] == 3.0f && !ecs::ability_slot_ready(w, me, bar, 0));
        // Area around the caster: those near, not those far; effects for a while; to the caster too.
        frame(1, true);
        check("area: reaches those near, not those far",
              hp(near1) == 90.0f && hp(far1) == 100.0f && hp(ahead) == 75.0f &&
              w.get<ecs::AttributeSet>(near1).get("Speed") == 3.0f &&
              w.get<ecs::AttributeSet>(me).get("Mana") == 75.0f);
        // Channel: a pulse at the start and every period while held, then cooldown.
        const float before = hp(ahead);
        dt = 0.125f;   // exact in binary: pulses land on their times
        int pulses = frame(2, true);
        for (int i = 0; i < 20; ++i) pulses += frame(-1, true);
        check("channel: pulses while held, for its time", pulses == 5 && hp(ahead) == before - 25.0f && bar.casting < 0 &&
                                                          bar.cooldown[2] > 0.0f);
        bar.cooldown[2] = 0.0f;
        pulses = frame(2, true);
        pulses += frame(-1, true);
        pulses += frame(-1, false);
        check("channel: letting go ends it", pulses == 1 && bar.casting < 0);
        // A cast that needs standing still: moving breaks it, no cooldown, no cost.
        seen.clear();
        frame(3, true);
        frame(-1, true, true);
        bool broke = bar.casting < 0 && bar.cooldown[3] == 0.0f && w.get<ecs::AttributeSet>(me).get("Health") == 50.0f;
        frame(3, true);
        for (int i = 0; i < 10; ++i) frame(-1, true);
        check("still: moving breaks the cast; standing it goes off on the caster",
              broke && w.get<ecs::AttributeSet>(me).get("Health") == 80.0f);
        // The blast intersects hurt spheres, including the actor at its edge.
        const float before_blast = hp(ahead);
        frame(4, true);
        check("area at the aim: intersects nearby hurt spheres but not distant actors", hp(at_aim) == 50.0f && hp(ahead) == std::max(0.0f, before_blast - 50.0f) && hp(far1) == 100.0f);
        // Out of mana: does not start.
        w.get<ecs::AttributeSet>(me).set("Mana", 5.0f);
        bar.cooldown[0] = 0.0f;
        frame(0, true);
        check("too little to pay: does not start", bar.casting < 0);
        bool has_cast = false, has_hit = false, has_int = false, has_end = false;
        for (const auto& s : seen) {
            has_cast |= s == "ability.cast:c5_heal"; has_hit |= s.rfind("ability.hit:", 0) == 0;
            has_int |= s == "ability.interrupted:c5_heal"; has_end |= s == "ability.end:c5_heal";
        }
        check("events: cast, interrupted, end, hit -- with the ability's id", has_cast && has_int && has_end && has_hit);
        // A wall stops an aimed ability.
        bar.cooldown[0] = 0.0f;
        w.get<ecs::AttributeSet>(me).set("Mana", 100.0f);
        const float hp_before = hp(ahead);
        ecs::WorldRayFn wall = [](const glm::vec3&, const glm::vec3&, float, float& t, glm::vec3& n) {
            t = 4.0f; n = glm::vec3(0, 0, 1); return true;
        };
        in.pressed = 0; in.held = true;
        std::vector<ecs::AbilityFired> fl;
        for (int i = 0; i < 6; ++i) { ecs::step_ability_bar(w, me, bar, in, &wall, &bus, dt, &fl); in.pressed = -1; }
        check("a wall stops an aimed ability, and it says where", hp(ahead) == hp_before && fl.size() == 1 &&
                                                                 std::fabs(fl[0].point.z + 4.0f) < 1e-3f && fl[0].vfx == "bolt");
        // Aimed at the sky, an area at the aim comes down on the ground below (a grenade).
        {
            ecs::World sky;
            const ecs::Entity thrower = sky.create();
            ecs::AbilityCastInput up;
            up.origin = glm::vec3(0.0f, 1.6f, 0.0f);
            up.aim = glm::normalize(glm::vec3(0.0f, 1.0f, -1.0f));
            const ecs::WorldRayFn ground = [](const glm::vec3& o, const glm::vec3& d, float max_t, float& t, glm::vec3& n) {
                if (d.y > -0.5f) return false;   // only the ground below
                t = o.y; n = glm::vec3(0.0f, 1.0f, 0.0f);
                return t <= max_t;
            };
            const ecs::AbilityFired f = ecs::ability_detail::fire(sky, thrower, *ecs::find_ability_def("c5_blast"), -1, up, &ground, nullptr);
            check("area at the aim, aimed at the sky: it comes down on the ground below",
                  std::fabs(f.point.y) < 1e-3f && f.point.z < -8.0f);
        }
        // The bar saves its slots.
        std::vector<uint8_t> buf;
        ecs::serialize_ability_bar(&bar, buf);
        ecs::AbilityBar b2;
        ecs::deserialize_ability_bar(&b2, buf.data(), buf.size());
        ecs::register_ability_cast_components();
        check("ability bar: saves its slots; authorable", b2.slots == bar.slots && b2.casting == -1 &&
                                                          ecs::find_authorable("Ability Bar") != nullptr);
        // Written back from the Items editor, an ability reads the same.
        const ecs::ItemsDoc doc = ecs::parse_items_doc(
            "ability c5_x\n  name X\n  cost Mana 3\n  cooldown 2\n  cast 0.25\n  still\n  channel 4 0.25\n"
            "  target area_at_aim\n  range 9\n  radius 1.5\n  damage 7 cold\n  self Mana 1 2\n  effect Speed -1\n"
            "  require a.b\n  block c.d\n  vfx frost\nend\n");
        const std::string t1 = ecs::ability_def_text(doc.entries.at(0).as<ecs::AbilityDef>());
        const ecs::ItemsDoc doc2 = ecs::parse_items_doc(t1);
        const auto& x = doc2.entries.at(0).as<ecs::AbilityDef>();
        check("ability data: every setting survives the Items editor",
              doc2.entries.size() == 1 && doc2.entries[0].is("ability") && ecs::ability_def_text(x) == t1 &&
              x.name == "X" && x.cost == 3.0f && x.cast_time == 0.25f && !x.cast_while_moving && x.channel_time == 4.0f &&
              x.channel_period == 0.25f && x.targeting == ecs::AbilityTargeting::AreaAtAim && x.range == 9.0f &&
              x.radius == 1.5f && x.damage_type == "cold" && x.self_effects.size() == 1 && x.self_effects[0].duration == 2.0f &&
              x.target_effects.size() == 1 && x.require_tags.size() == 1 && x.block_tags.size() == 1 && x.vfx == "frost");
    }

    // Abilities with charges: several uses in a row, given back one after another.
    {
        const char* text = "ability ch_dash\n  cooldown 2\n  charges 3\n  target self\n  labels quick\nend\n"
                           "ability ch_one\n  cooldown 2\n  target self\nend\n";
        ecs::register_items_text(text);
        const ecs::ItemsDoc doc = ecs::parse_items_doc(text);
        const std::string written = ecs::ability_def_text(doc.entries.at(0).as<ecs::AbilityDef>()) + ecs::ability_def_text(doc.entries.at(1).as<ecs::AbilityDef>());
        const auto again = ecs::parse_abilities_text(written);
        check("charges: read and written back; without the line one, and none is written",
              again.size() == 2 && again[0].charges == 3 && again[1].charges == 1 &&
                  written.find("charges") == written.rfind("charges"));

        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        w.add<ecs::AbilityBar>(me, ecs::AbilityBar{});
        auto& bar = w.get<ecs::AbilityBar>(me);
        bar.slots = {"ch_dash", "ch_one"};
        const auto bytes_of = [](const ecs::AbilityBar& b) { std::vector<uint8_t> out; ecs::serialize_ability_bar(&b, out); return out; };
        const std::vector<uint8_t> unused = bytes_of(bar);
        const auto step = [&](ecs::AbilityBar& b, int pressed, float dt) {
            ecs::AbilityCastInput in;
            in.pressed = pressed;
            return ecs::step_ability_bar(w, me, b, in, nullptr, nullptr, dt);
        };
        const auto left = [&](int slot) { return ecs::ability_charges_left(bar, slot); };

        // The one without: used once, then not until it has cooled down; and it is saved as it always was.
        const int once = step(bar, 1, 0.25f) + step(bar, 1, 0.25f);
        check("charges: an ability without them is used once, and nothing of it is saved", once == 1 && left(1) == 0 && bytes_of(bar) == unused);

        int uses = 0;
        for (int i = 0; i < 4; ++i) uses += step(bar, 0, 0.25f);
        check("charges: three uses in a row, the fourth waits; the cooldown runs from the first",
              uses == 3 && left(0) == 0 && !ecs::ability_slot_ready(w, me, bar, 0) && bar.cooldown[0] == 1.25f);
        // A saved game (and a guest that joins) carries them: 0 left, 1.25 s to the next one.
        ecs::AbilityBar loaded;
        const std::vector<uint8_t> saved = bytes_of(bar);
        ecs::deserialize_ability_bar(&loaded, saved.data(), saved.size());
        check("charges: a saved game carries the ones that are missing and the time to the next",
              loaded.slots == bar.slots && ecs::ability_charges_left(loaded, 0) == 0 && loaded.cooldown[0] == 1.25f &&
                  ecs::ability_charges_left(loaded, 1) == 1);
        ecs::AbilityBar older;
        ecs::deserialize_ability_bar(&older, unused.data(), unused.size());
        check("charges: a saved game from before has them all", ecs::ability_charges_left(older, 0) == 3);
        const ecs::Prefab profile = ecs::capture_profile(w, me);
        check("charges: a profile starts the next mode with all of them",
              profile.components.size() == 1 && profile.components[0].second == unused);

        // One comes back at a time, 2 s each, in small steps as in one long one.
        ecs::AbilityBar slow = bar;
        step(bar, -1, 1.25f);
        const bool one = left(0) == 1 && ecs::ability_slot_ready(w, me, bar, 0) && bar.cooldown[0] == 2.0f;
        step(bar, -1, 1.75f);
        const bool still_one = left(0) == 1;
        step(bar, -1, 0.25f);
        const bool two = left(0) == 2;
        step(bar, -1, 2.0f);
        check("charges: they come back one at a time, a cooldown each", one && still_one && two && left(0) == 3 && bar.cooldown[0] == 0.0f);
        step(slow, -1, 3.5f);
        check("charges: a long frame gives what its time is worth", ecs::ability_charges_left(slow, 0) == 2 && slow.cooldown[0] == 1.75f);

        // Off the bar and on again it brings what it had; a perk's recharge brings the next one nearer.
        step(bar, 0, 0.25f);
        step(bar, 0, 0.25f);
        ecs::clear_ability_slot(w, me, 0);
        step(bar, -1, 0.25f);
        const bool back = ecs::equip_ability(w, me, "ch_dash", 0) && left(0) == 1 && bar.cooldown[0] == 1.5f;
        ecs::perk_detail::recharge(w, me, "quick", 100.0f);
        check("charges: kept while it rests off the bar, and recharged by a perk", back && left(0) == 2 && bar.cooldown[0] == 1.5f);
    }

    // G0: damage pipeline — data-driven types, resistance (attribute) + immunity
    // (tag), resolving to an instant effect on the health attribute.
    {
        ecs::World dw;
        const ecs::Entity mob = dw.create();
        dw.add<ecs::AttributeSet>(mob, ecs::AttributeSet{});
        auto& a = dw.get<ecs::AttributeSet>(mob);
        a.define("Health", 100, 0, 100);
        a.define("resist.fire", 0.5f, 0, 1);      // 50% fire resist (any type name works)

        float dealt = ecs::apply_damage(dw, mob, ecs::DamageInfo{40.0f, "fire"});
        check("typed damage reduced by resistance (40 -> 20)",
              dealt == 20.0f && a.get("Health") == 80.0f);

        float untyped = ecs::apply_damage(dw, mob, ecs::DamageInfo{30.0f, ""});
        check("untyped damage ignores resistance (full 30)",
              untyped == 30.0f && a.get("Health") == 50.0f);

        dw.add<ecs::GameplayTags>(mob, ecs::GameplayTags{});
        dw.get<ecs::GameplayTags>(mob).add("immune.fire");
        float blocked = ecs::apply_damage(dw, mob, ecs::DamageInfo{99.0f, "fire"});
        check("immunity tag nullifies typed damage (0, health unchanged)",
              blocked == 0.0f && a.get("Health") == 50.0f);
    }

    // G0: event bus — named + wildcard pub/sub, deferred flush, no re-entrancy.
    {
        ecs::GameplayEventBus bus;
        int dmg_count = 0; float dmg_total = 0.0f; int all_count = 0;
        bus.subscribe("damage.dealt", [&](const ecs::GameplayEvent& e) { ++dmg_count; dmg_total += e.value; });
        bus.subscribe("*",            [&](const ecs::GameplayEvent&)   { ++all_count; });

        ecs::GameplayEvent e1; e1.name = "damage.dealt"; e1.value = 10.0f;
        ecs::GameplayEvent e2; e2.name = "damage.dealt"; e2.value = 25.0f;
        ecs::GameplayEvent e3; e3.name = "item.pickup";
        bus.publish(e1); bus.publish(e2); bus.publish(e3);
        check("events queue until flush", bus.pending() == 3 && dmg_count == 0);
        bus.flush();
        check("named subscriber gets only matching events (2, sum 35)", dmg_count == 2 && dmg_total == 35.0f);
        check("wildcard subscriber gets all events (3)", all_count == 3);
        check("queue drained after flush", bus.pending() == 0);

        ecs::GameplayEventBus bus2;
        int fired = 0;
        bus2.subscribe("chain", [&](const ecs::GameplayEvent&) {
            if (fired == 0) { ecs::GameplayEvent n; n.name = "chain"; bus2.publish(n); }
            ++fired;
        });
        ecs::GameplayEvent c; c.name = "chain"; bus2.publish(c);
        bus2.flush();
        check("event re-published during dispatch is deferred (not re-entrant)", fired == 1 && bus2.pending() == 1);
        bus2.flush();
        check("deferred event dispatched on the next flush", fired == 2 && bus2.pending() == 0);
    }

    // G0: timer manager — one-shot after() + repeating every() + cancel.
    {
        ecs::TimerManager tm;
        int oneshot = 0;
        tm.after(1.0f, [&] { ++oneshot; });
        tm.tick(0.5f);
        check("one-shot timer does not fire early", oneshot == 0);
        tm.tick(0.6f);   // total 1.1
        check("one-shot fires after its delay + is removed", oneshot == 1 && tm.active() == 0);

        int reps = 0;
        const auto id = tm.every(0.5f, [&] { ++reps; });
        tm.tick(1.25f);   // catches up: fires at 0.5 and 1.0
        check("repeating timer fires each interval (2)", reps == 2);
        tm.cancel(id);
        tm.tick(1.0f);
        check("cancelled timer stops firing", reps == 2 && tm.active() == 0);
    }

    // G0: trigger volumes — actor enter/exit publishes events on the bus.
    {
        ecs::World tw;
        ecs::GameplayEventBus bus;
        std::string last_event; ecs::Entity last_actor = ecs::null_entity;
        bus.subscribe("*", [&](const ecs::GameplayEvent& e) { last_event = e.name; last_actor = e.instigator; });

        const ecs::Entity vol = tw.create();
        tw.add<ecs::Transform>(vol, ecs::Transform{});   // volume at origin
        ecs::TriggerVolume tv;
        tv.shape = 1; tv.radius = 2.0f; tv.enter_event = "zone.enter"; tv.exit_event = "zone.exit";
        tw.add<ecs::TriggerVolume>(vol, tv);

        const ecs::Entity actor = tw.create();
        ecs::Transform at; at.position = glm::vec3(10.0f, 0.0f, 0.0f);   // far away
        tw.add<ecs::Transform>(actor, at);
        tw.add<ecs::TriggerActor>(actor, ecs::TriggerActor{});

        ecs::tick_triggers(tw, bus); bus.flush();
        check("no event while actor is outside the volume", last_event.empty());

        tw.get<ecs::Transform>(actor).position = glm::vec3(1.0f, 0.0f, 0.0f);   // inside r=2
        ecs::tick_triggers(tw, bus); bus.flush();
        check("enter event fires when the actor enters", last_event == "zone.enter" && last_actor == actor);

        last_event.clear();
        ecs::tick_triggers(tw, bus); bus.flush();
        check("no repeat enter while still inside", last_event.empty());

        tw.get<ecs::Transform>(actor).position = glm::vec3(10.0f, 0.0f, 0.0f);   // leave
        ecs::tick_triggers(tw, bus); bus.flush();
        check("exit event fires when the actor leaves", last_event == "zone.exit" && last_actor == actor);

        ecs::register_trigger_components();
        const ecs::AuthorableComponent* tvc = ecs::find_authorable("Trigger Volume");
        check("Trigger Volume is authorable via custom hooks", tvc && tvc->serialize && tvc->deserialize);
        if (tvc) {
            const auto bytes = ecs::serialize_authorable(*tvc, &tv);
            ecs::TriggerVolume tv2;
            ecs::deserialize_authorable(*tvc, &tv2, bytes.data(), bytes.size());
            check("Trigger Volume serialize round-trips (shape/size/events)",
                  tv2.shape == 1 && tv2.radius == 2.0f &&
                  tv2.enter_event == "zone.enter" && tv2.exit_event == "zone.exit");
        }
    }

    // G1: gameplay state machine — a player-like FSM (idle/move/dodge/dead).
    // States grant tags; transitions fire on events + are tag-gated; dodge times
    // out back to idle. All data. Enter/exit broadcast on the bus.
    {
        ecs::World sw;
        ecs::GameplayEventBus bus;
        std::string entered;
        bus.subscribe("state.entered", [&](const ecs::GameplayEvent& e) { entered = e.param; });

        const ecs::Entity p = sw.create();
        ecs::StateMachine sm;
        sm.states = {
            {"idle",  {"state.idle"},               0.0f, ""},
            {"move",  {"state.move"},               0.0f, ""},
            {"dodge", {"state.dodge", "state.iframe"}, 0.4f, "dodge.end"},   // times out
            {"dead",  {"state.dead"},               0.0f, ""},
        };
        sm.transitions = {
            {"idle",  "move",  "input.move",  {}, {}},
            {"move",  "idle",  "input.stop",  {}, {}},
            {"",      "dodge", "input.dodge", {}, {"state.dodge"}},  // from any, not while dodging
            {"dodge", "idle",  "dodge.end",   {}, {}},               // fired by the timeout
            {"",      "dead",  "died",        {}, {}},               // from any
        };
        sm.initial = "idle";
        sw.add<ecs::StateMachine>(p, sm);

        ecs::tick_state_machines(sw, &bus, 0.016f);   // first tick starts the machine
        bus.flush();
        auto& live = sw.get<ecs::StateMachine>(p);
        check("FSM starts in the initial state + grants its tags",
              live.current == "idle" && entered == "idle" &&
              sw.has<ecs::GameplayTags>(p) && sw.get<ecs::GameplayTags>(p).has("state.idle"));

        ecs::send_state_event(sw, p, live, "input.move", &bus);
        check("event transition swaps state + tags (idle->move)",
              live.current == "move" &&
              sw.get<ecs::GameplayTags>(p).has("state.move") &&
              !sw.get<ecs::GameplayTags>(p).has("state.idle"));

        ecs::send_state_event(sw, p, live, "input.dodge", &bus);
        check("from-any transition works (move->dodge) + grants iframe",
              live.current == "dodge" && sw.get<ecs::GameplayTags>(p).has("state.iframe"));

        const bool blocked = ecs::send_state_event(sw, p, live, "input.dodge", &bus);
        check("block-tag gate prevents re-dodge while dodging", !blocked && live.current == "dodge");

        ecs::tick_state_machines(sw, &bus, 0.5f);   // dodge (0.4s) times out -> dodge.end -> idle
        check("state times out and auto-transitions (dodge->idle)",
              live.current == "idle" && !sw.get<ecs::GameplayTags>(p).has("state.iframe"));

        ecs::send_state_event(sw, p, live, "died", &bus);
        check("global 'died' transition reaches dead from any state", live.current == "dead");

        ecs::register_state_machine_component();
        const ecs::AuthorableComponent* smc = ecs::find_authorable("State Machine");
        check("State Machine is authorable via custom hooks", smc && smc->serialize && smc->deserialize);
        if (smc) {
            const auto bytes = ecs::serialize_authorable(*smc, &sm);
            ecs::StateMachine sm2;
            ecs::deserialize_authorable(*smc, &sm2, bytes.data(), bytes.size());
            check("State Machine serialize round-trips (states + transitions + initial)",
                  sm2.states.size() == 4 && sm2.transitions.size() == 5 && sm2.initial == "idle" &&
                  sm2.states[2].name == "dodge" && sm2.states[2].tags.size() == 2 &&
                  sm2.states[2].duration == 0.4f && sm2.transitions[2].block_tags.size() == 1);
        }
    }

    // G2: ECS melee combat — frame-data hitboxes resolved through G0 (damage,
    // resist, status), poise/stagger, i-frames, parry, events + FSM drive.
    {
        // basic hit: damage through G0, single-hit dedup, event, drives target FSM.
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt);
        ecs::StateMachine sm;
        sm.states = { {"idle", {}, 0.0f, ""}, {"stagger", {"state.stagger"}, 0.0f, ""} };
        sm.transitions = { {"", "stagger", "hit", {}, {}} };
        sm.initial = "idle";
        w.add<ecs::StateMachine>(tgt, sm);

        ecs::GameplayEventBus bus;
        int hits = 0; float last_dmg = 0.0f;
        bus.subscribe("combat.hit", [&](const ecs::GameplayEvent& e) { ++hits; last_dmg = e.value; });

        ecs::tick_state_machines(w, &bus, 0.0f); bus.flush();   // start the FSM in idle
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        bus.flush();
        check("melee hit routes damage through G0 (100 -> 75)", w.get<ecs::AttributeSet>(tgt).get("Health") == 75.0f);
        check("single-hit attack lands exactly once (dedup)", hits == 1 && last_dmg == 25.0f);
        check("combat hit drives the target FSM (-> stagger)", w.get<ecs::StateMachine>(tgt).current == "stagger");
    }
    {   // i-frames (dodge) make the hit whiff
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt);
        ecs::GameplayEventBus bus;
        ecs::combat_start_dodge(w.get<ecs::CombatActor>(tgt), 100);
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        check("i-frames make the hit whiff (no damage)", w.get<ecs::AttributeSet>(tgt).get("Health") == 100.0f);
    }
    {   // parry: no damage + the attacker is punished (staggered)
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt);
        ecs::GameplayEventBus bus;
        ecs::combat_start_parry(w.get<ecs::CombatActor>(tgt), 100);
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        check("parry deals no damage + staggers the attacker",
              w.get<ecs::AttributeSet>(tgt).get("Health") == 100.0f &&
              w.get<ecs::CombatActor>(atk).state == ecs::CombatState::Hitstun);
    }
    {   // poise break staggers the target
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt, /*max_poise=*/20.0f);
        ecs::GameplayEventBus bus;
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});   // poise_damage 30 > 20
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        check("poise break staggers the target (Hitstun)", w.get<ecs::CombatActor>(tgt).state == ecs::CombatState::Hitstun);
    }
    {   // on-hit GameplayEffect (bleed DoT) applies a G0 status to the target
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt);
        ecs::GameplayEventBus bus;
        w.get<ecs::CombatActor>(atk).on_hit_effects.push_back(ecs::make_dot("Bleed", "Health", -2.0f, 1.0f, 3.0f));
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        check("on-hit effect applies a G0 status (bleed active)",
              w.has<ecs::ActiveEffects>(tgt) && !w.get<ecs::ActiveEffects>(tgt).effects.empty());
    }
    {   // combat damage honours G0 resistance by damage type
        ecs::World w; ecs::Entity atk, tgt; setup_combat_pair(w, atk, tgt);
        w.get<ecs::AttributeSet>(tgt).define("resist.physical", 0.5f, 0.0f, 1.0f);
        ecs::GameplayEventBus bus;
        ecs::combat_start_attack(w.get<ecs::CombatActor>(atk), ecs::AttackFrameData{});
        for (int i = 0; i < 14; ++i) ecs::tick_combat(w, bus);
        check("combat damage respects G0 resistance (25 -> 12.5; 100 -> 87.5)",
              w.get<ecs::AttributeSet>(tgt).get("Health") == 87.5f);
    }
    {   // authorable + custom serialize round-trip of the config
        ecs::register_combat_component();
        const ecs::AuthorableComponent* cc = ecs::find_authorable("Combat Actor");
        check("Combat Actor is authorable via custom hooks", cc && cc->serialize && cc->deserialize);
        if (cc) {
            ecs::CombatActor a; a.max_poise = 55.0f; a.hurt_radius = 0.9f; a.hurt_height = 1.4f; a.damage_type = "fire";
            const auto bytes = ecs::serialize_authorable(*cc, &a);
            ecs::CombatActor a2;
            ecs::deserialize_authorable(*cc, &a2, bytes.data(), bytes.size());
            check("Combat Actor serialize round-trips (config + poise reset)",
                  a2.max_poise == 55.0f && a2.hurt_radius == 0.9f && a2.hurt_height == 1.4f &&
                  a2.damage_type == "fire" && a2.poise == 55.0f);
        }
    }

    // G3: derived stats — MaxHealth from Vitality, AttackPower from Strength.
    {
        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        auto& a = w.get<ecs::AttributeSet>(e);
        a.define("Vitality", 10, 0, 100);
        a.define("Strength", 5,  0, 100);
        ecs::DerivedStats ds;
        ds.stats.push_back({"Health", 50.0f, {{"Vitality", 10.0f}}, /*set_max=*/true});
        ds.stats.push_back({"AttackPower", 0.0f, {{"Strength", 2.0f}}, false});
        w.add<ecs::DerivedStats>(e, ds);
        ecs::recompute_derived(w, e);
        check("derived MaxHealth = 50 + 10*Vitality (=150)", a.get("Health") == 150.0f && a.find("Health")->max == 150.0f);
        check("derived AttackPower = 2*Strength (=10)", a.get("AttackPower") == 10.0f);
        a.set("Vitality", 20); ecs::recompute_derived(w, e);
        check("derived recompute tracks source change (Health max -> 250)", a.find("Health")->max == 250.0f);
    }
    // G3: resource regeneration over time.
    {
        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(e).define("Stamina", 100, 0, 100);
        w.get<ecs::AttributeSet>(e).set("Stamina", 40);
        ecs::Regeneration r; r.entries.push_back({"Stamina", 20.0f});   // 20/s
        w.add<ecs::Regeneration>(e, r);
        ecs::tick_regen(w, 1.0f);
        check("regen adds rate*dt (40 -> 60)", w.get<ecs::AttributeSet>(e).get("Stamina") == 60.0f);
        ecs::tick_regen(w, 10.0f);
        check("regen clamps at the attribute max (100)", w.get<ecs::AttributeSet>(e).get("Stamina") == 100.0f);
    }
    // G3: leveling — XP curve, level-up, points, per-level growth, event.
    {
        ecs::World w; ecs::GameplayEventBus bus;
        const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(e).define("Strength", 5, 0, 999);
        ecs::Progression prog;
        prog.curve = {100.0f, 0.0f, 0.0f};        // flat 100 XP per level
        prog.points_per_level = 2;
        prog.per_level_growth.push_back({"Strength", 1.0f});
        w.add<ecs::Progression>(e, prog);
        int levelups = 0;
        bus.subscribe("level.up", [&](const ecs::GameplayEvent&) { ++levelups; });

        int gained = ecs::grant_xp(w, e, 250.0f, &bus);   // 100+100 -> 2 levels, 50 banked
        bus.flush();
        auto& p = w.get<ecs::Progression>(e);
        check("XP grants the right number of levels (2)", gained == 2 && p.level == 3);
        check("leftover XP is banked (50)", p.xp == 50.0f);
        check("skill points accrue per level (4)", p.skill_points == 4);
        check("per-level growth raised the attribute (Str 5 -> 7)", w.get<ecs::AttributeSet>(e).get("Strength") == 7.0f);
        check("level.up event fired per level (2)", levelups == 2);
    }
    // G3: skill tree — cost/prereq gate, permanent grants, respec reverts exactly.
    {
        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(e).define("Strength", 10, 0, 999);
        ecs::Progression prog; prog.skill_points = 3; w.add<ecs::Progression>(e, prog);
        ecs::SkillTree tree;
        tree.nodes.push_back({"might1", "Might I",  1, {},           {{"Strength", 5.0f}}, {}});
        tree.nodes.push_back({"might2", "Might II", 2, {"might1"},   {{"Strength", 5.0f}}, {"ability.power_strike"}});
        w.add<ecs::SkillTree>(e, tree);
        w.add<ecs::UnlockedSkills>(e, ecs::UnlockedSkills{});

        check("cannot unlock a node behind an unmet prerequisite", !ecs::can_unlock(w, e, "might2"));
        check("unlock spends points + applies the grant (Str 10 -> 15)",
              ecs::unlock_skill(w, e, "might1") && w.get<ecs::AttributeSet>(e).get("Strength") == 15.0f &&
              w.get<ecs::Progression>(e).skill_points == 2);
        check("prerequisite now met -> unlock grants tag + stat (Str -> 20)",
              ecs::unlock_skill(w, e, "might2") && w.get<ecs::AttributeSet>(e).get("Strength") == 20.0f &&
              w.get<ecs::GameplayTags>(e).has("ability.power_strike"));

        const int refunded = ecs::respec(w, e);
        check("respec reverts every grant + tag and refunds points",
              refunded == 3 && w.get<ecs::AttributeSet>(e).get("Strength") == 10.0f &&
              w.get<ecs::Progression>(e).skill_points == 3 &&
              w.get<ecs::UnlockedSkills>(e).unlocked.empty() &&
              !w.get<ecs::GameplayTags>(e).has("ability.power_strike"));
    }
    // G3: authorable + serialize round-trips for the new components.
    {
        ecs::register_progression_components();
        ecs::register_skill_components();
        const ecs::AuthorableComponent* pc = ecs::find_authorable("Progression");
        const ecs::AuthorableComponent* tc = ecs::find_authorable("Skill Tree");
        check("Progression + Skill Tree are authorable", pc && pc->serialize && tc && tc->serialize);
        if (pc && tc) {
            ecs::Progression p; p.level = 7; p.xp = 33.0f; p.skill_points = 4;
            p.curve = {120.0f, 40.0f, 5.0f}; p.per_level_growth.push_back({"Vitality", 2.0f});
            auto pb = ecs::serialize_authorable(*pc, &p);
            ecs::Progression p2; ecs::deserialize_authorable(*pc, &p2, pb.data(), pb.size());
            check("Progression serialize round-trips",
                  p2.level == 7 && p2.xp == 33.0f && p2.skill_points == 4 &&
                  p2.curve.quadratic == 5.0f && p2.per_level_growth.size() == 1 &&
                  p2.per_level_growth[0].attribute == "Vitality");

            ecs::SkillTree t;
            t.nodes.push_back({"n1", "Node", 3, {"root"}, {{"Strength", 8.0f}}, {"tag.a", "tag.b"}});
            auto tb = ecs::serialize_authorable(*tc, &t);
            ecs::SkillTree t2; ecs::deserialize_authorable(*tc, &t2, tb.data(), tb.size());
            check("Skill Tree serialize round-trips",
                  t2.nodes.size() == 1 && t2.nodes[0].id == "n1" && t2.nodes[0].cost == 3 &&
                  t2.nodes[0].prerequisites.size() == 1 && t2.nodes[0].grants.size() == 1 &&
                  t2.nodes[0].grants[0].amount == 8.0f && t2.nodes[0].granted_tags.size() == 2);
        }
    }

    // G4: items — registry, stacking inventory, procedural rolls, loot, equip
    // (modifiers/tags through G0), set bonuses, consumables, serialize.
    {
        // seed a small item catalog
        ecs::ItemDef potion; potion.id = "potion_hp"; potion.name = "Health Potion";
        potion.kind = ecs::ItemKind::Consumable; potion.max_stack = 10; potion.weight = 0.1f;
        potion.on_use.push_back(ecs::make_instant("Heal", "Health", +40.0f));
        ecs::register_item(potion);

        ecs::ItemDef sword; sword.id = "sword_iron"; sword.name = "Iron Sword";
        sword.kind = ecs::ItemKind::Weapon; sword.equip_slot = "weapon"; sword.weight = 3.0f;
        sword.modifiers.push_back({"AttackPower", 12.0f});
        sword.affix_pool.push_back({"of Might", "AttackPower", 3.0f, 5.0f});
        ecs::register_item(sword);

        ecs::ItemDef helm; helm.id = "helm_set"; helm.name = "Guardian Helm";
        helm.kind = ecs::ItemKind::Armor; helm.equip_slot = "head"; helm.weight = 2.0f;
        helm.modifiers.push_back({"Armor", 5.0f}); helm.set_id = "guardian";
        ecs::register_item(helm);
        ecs::ItemDef chest; chest.id = "chest_set"; chest.name = "Guardian Chest";
        chest.kind = ecs::ItemKind::Armor; chest.equip_slot = "chest"; chest.weight = 6.0f;
        chest.modifiers.push_back({"Armor", 10.0f}); chest.set_id = "guardian";
        ecs::register_item(chest);
        ecs::register_set_bonus({"guardian", 2, {{"Armor", 20.0f}}, {"set.guardian"}});

        check("item registry stores + finds defs", ecs::find_item("sword_iron") != nullptr &&
              ecs::find_item("sword_iron")->name == "Iron Sword");

        // stacking inventory
        ecs::Inventory inv; inv.max_slots = 5;
        int leftover = ecs::inventory_add(inv, ecs::ItemInstance{"potion_hp", 7, 0, {}});
        leftover += ecs::inventory_add(inv, ecs::ItemInstance{"potion_hp", 5, 0, {}});
        check("stackable items stack up to max_stack (12 -> stacks of 10+2)",
              leftover == 0 && ecs::inventory_count(inv, "potion_hp") == 12 && inv.items.size() == 2);
        check("inventory removal spans stacks", ecs::inventory_remove(inv, "potion_hp", 11) == 11 &&
              ecs::inventory_count(inv, "potion_hp") == 1);

        // slot cap
        ecs::Inventory small; small.max_slots = 1;
        int lo = ecs::inventory_add(small, ecs::ItemInstance{"sword_iron", 3, 0, {}});  // not stackable
        check("slot cap rejects overflow (max_stack 1, 1 slot)", small.items.size() == 1 && lo == 2);

        // procedural roll (deterministic RNG)
        ecs::Rng rng(12345);
        ecs::ItemInstance rolled = ecs::roll_item("sword_iron", 1, rng);
        check("procedural roll adds an affix + bumps rarity",
              rolled.affixes.size() == 1 && rolled.affixes[0].attribute == "AttackPower" &&
              rolled.affixes[0].amount >= 3.0f && rolled.affixes[0].amount <= 5.0f && rolled.rarity == sword.rarity + 1);
        auto mods = ecs::item_modifiers(rolled);
        check("rolled item modifiers = base + affix (2 entries)", mods.size() == 2);

        // loot table (deterministic + repeatable)
        ecs::DropTable table; table.rolls = 3;
        table.entries.push_back({"potion_hp", 1.0f, 1.0f, 1, 3, 0});
        table.entries.push_back({"sword_iron", 1.0f, 1.0f, 1, 1, 1});
        ecs::Rng r1(999), r2(999);
        auto loot1 = ecs::roll_loot(table, r1);
        auto loot2 = ecs::roll_loot(table, r2);
        check("loot table drops items", !loot1.empty() && loot1.size() <= 3);
        check("loot rolls are deterministic for a fixed seed",
              loot1.size() == loot2.size() && (loot1.empty() || loot1[0].def_id == loot2[0].def_id));

        // equip -> modifiers + tags flow to G0; set bonus at 2 pieces
        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        auto& a = w.get<ecs::AttributeSet>(e);
        a.define("AttackPower", 0, 0, 999);
        a.define("Armor", 0, 0, 999);
        ecs::equip_item(w, e, ecs::ItemInstance{"sword_iron", 1, 0, {}});
        check("equip applies item modifier to G0 attribute (AttackPower +12)", a.get("AttackPower") == 12.0f);
        auto has_tag = [&](const char* t) { return w.has<ecs::GameplayTags>(e) && w.get<ecs::GameplayTags>(e).has(t); };
        ecs::equip_item(w, e, ecs::ItemInstance{"helm_set", 1, 0, {}});
        check("one set piece: no set bonus yet (Armor 5)", a.get("Armor") == 5.0f && !has_tag("set.guardian"));
        ecs::equip_item(w, e, ecs::ItemInstance{"chest_set", 1, 0, {}});
        check("two set pieces: set bonus applies (Armor 5+10+20) + tag",
              a.get("Armor") == 35.0f && has_tag("set.guardian"));
        ecs::unequip_slot(w, e, "chest");
        check("unequip reverts exactly (set bonus lost -> Armor 5, tag gone)",
              a.get("Armor") == 5.0f && !has_tag("set.guardian"));
        ecs::unequip_slot(w, e, "weapon");
        check("unequip weapon reverts its modifier (AttackPower -> 0)", a.get("AttackPower") == 0.0f);

        // consumable use applies on-use effect + decrements
        ecs::Inventory cinv; ecs::inventory_add(cinv, ecs::ItemInstance{"potion_hp", 2, 0, {}});
        w.get<ecs::AttributeSet>(e).define("Health", 100, 0, 100);
        w.get<ecs::AttributeSet>(e).set("Health", 50);
        check("consumable use heals via G0 + decrements stack",
              ecs::use_item(w, e, cinv, 0) && w.get<ecs::AttributeSet>(e).get("Health") == 90.0f &&
              ecs::inventory_count(cinv, "potion_hp") == 1);

        // authorable + serialize round-trip
        ecs::register_inventory_components();
        const ecs::AuthorableComponent* ic = ecs::find_authorable("Inventory");
        const ecs::AuthorableComponent* ec = ecs::find_authorable("Equipment");
        check("Inventory + Equipment are authorable", ic && ic->serialize && ec && ec->serialize);
        if (ic) {
            ecs::Inventory s; s.max_slots = 8; s.max_weight = 50.0f;
            s.items.push_back({"sword_iron", 1, 2, {{"AttackPower", 4.5f, "of Might"}}});
            s.items.push_back({"potion_hp", 5, 0, {}});
            auto b = ecs::serialize_authorable(*ic, &s);
            ecs::Inventory s2; ecs::deserialize_authorable(*ic, &s2, b.data(), b.size());
            check("Inventory serialize round-trips (items + affixes)",
                  s2.max_slots == 8 && s2.max_weight == 50.0f && s2.items.size() == 2 &&
                  s2.items[0].affixes.size() == 1 && s2.items[0].affixes[0].amount == 4.5f &&
                  s2.items[1].quantity == 5);
        }
    }

    // F5: .items data-file parsing -> item catalog (author items as data).
    {
        const std::string text =
            "# demo items\n"
            "item file_potion\n"
            "  name File Potion\n"
            "  kind consumable\n"
            "  max_stack 20\n"
            "  weight 0.2\n"
            "  on_use Health 55\n"
            "end\n"
            "item file_axe\n"
            "  name Iron Axe\n"
            "  kind weapon\n"
            "  slot weapon\n"
            "  weight 4\n"
            "  mod AttackPower 18\n"
            "  tag weapon.axe\n"
            "  affix AttackPower 2 6 of Fury\n"
            "  set berserker\n"
            "end\n";
        const auto defs = ecs::parse_items_text(text);
        check("parse .items reads all blocks (2)", defs.size() == 2);
        const int n = ecs::register_items_text(text);
        check("register_items_text registers into the catalog", n == 2 && ecs::find_item("file_axe") != nullptr);
        const ecs::ItemDef* axe = ecs::find_item("file_axe");
        check("parsed weapon fields are correct",
              axe && axe->name == "Iron Axe" && axe->kind == ecs::ItemKind::Weapon &&
              axe->equip_slot == "weapon" && axe->weight == 4.0f &&
              axe->modifiers.size() == 1 && axe->modifiers[0].amount == 18.0f &&
              axe->granted_tags.size() == 1 && axe->set_id == "berserker");
        check("parsed affix (attribute min max name...)",
              axe->affix_pool.size() == 1 && axe->affix_pool[0].attribute == "AttackPower" &&
              axe->affix_pool[0].min_roll == 2.0f && axe->affix_pool[0].max_roll == 6.0f &&
              axe->affix_pool[0].name == "of Fury");
        const ecs::ItemDef* pot = ecs::find_item("file_potion");
        check("parsed consumable on_use effect",
              pot && pot->kind == ecs::ItemKind::Consumable && pot->max_stack == 20 &&
              pot->on_use.size() == 1 && pot->on_use[0].modifiers.size() == 1 &&
              pot->on_use[0].modifiers[0].attribute == "Health" && pot->on_use[0].modifiers[0].magnitude == 55.0f);
        // a data-file item is usable end-to-end (equip flows through G0)
        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(e).define("AttackPower", 0, 0, 999);
        ecs::equip_item(w, e, ecs::ItemInstance{"file_axe", 1, 0, {}});
        check("data-file item equips + applies its modifier (AttackPower 18)",
              w.get<ecs::AttributeSet>(e).get("AttackPower") == 18.0f);
    }

    // G5: crafting + salvage — recipes over G4 inventory, station/skill gated.
    {
        ecs::register_item(ecs::ItemDef{"g5_ore", "Ore", ecs::ItemKind::Material, 0, 50, 0.5f, 3.0f, "", {}, {}, {}, {}, ""});
        ecs::register_item(ecs::ItemDef{"g5_ingot", "Ingot", ecs::ItemKind::Material, 0, 50, 0.6f, 8.0f, "", {}, {}, {}, {}, ""});
        ecs::register_item(ecs::ItemDef{"g5_blade", "Blade", ecs::ItemKind::Weapon, 0, 1, 3.0f, 60.0f, "weapon", {{"AttackPower", 12.0f}}, {}, {}, {}, ""});
        ecs::register_recipe({"g5_smelt", "Smelt", {{"g5_ore", 2}}, {{"g5_ingot", 1}}, "", "", ""});
        ecs::register_recipe({"g5_forge", "Forge", {{"g5_ingot", 3}}, {{"g5_blade", 1}}, "station.forge", "", ""});
        ecs::register_recipe({"g5_melt", "Melt", {{"g5_blade", 1}}, {{"g5_ingot", 1}}, "", "", ""});

        ecs::World w; const ecs::Entity e = w.create();
        w.add<ecs::Inventory>(e, ecs::Inventory{});
        auto& inv = w.get<ecs::Inventory>(e);
        ecs::inventory_add(inv, ecs::ItemInstance{"g5_ore", 4, 0, {}});

        check("recipe registry finds a recipe", ecs::find_recipe("g5_smelt") != nullptr);
        check("craft consumes inputs + produces outputs (4 ore -> 2 ingot, 0 ore)",
              ecs::craft(w, e, "g5_smelt") && ecs::craft(w, e, "g5_smelt") &&
              ecs::inventory_count(inv, "g5_ingot") == 2 && ecs::inventory_count(inv, "g5_ore") == 0);
        check("craft fails without enough inputs", !ecs::craft(w, e, "g5_smelt"));

        // station-gated recipe: needs the forge tag
        ecs::inventory_add(inv, ecs::ItemInstance{"g5_ingot", 1, 0, {}});   // now 3 ingots
        check("station-gated recipe blocked without the station tag", !ecs::craft(w, e, "g5_forge"));
        w.add<ecs::GameplayTags>(e, ecs::GameplayTags{});
        w.get<ecs::GameplayTags>(e).add("station.forge");
        check("station-gated recipe crafts with the station tag (3 ingot -> 1 blade)",
              ecs::craft(w, e, "g5_forge") && ecs::inventory_count(inv, "g5_blade") == 1 &&
              ecs::inventory_count(inv, "g5_ingot") == 0);
        check("taking apart is a recipe too (blade -> 1 ingot)",
              ecs::craft(w, e, "g5_melt") && ecs::inventory_count(inv, "g5_blade") == 0 &&
              ecs::inventory_count(inv, "g5_ingot") == 1);
        ecs::inventory_add(inv, ecs::ItemInstance{"g5_ore", 3, 0, {}});
        inv.max_slots = 2;                       // ore and ingots: a blade has no place
        ecs::inventory_add(inv, ecs::ItemInstance{"g5_ingot", 3, 0, {}});
        check("nothing is used when there is no room for what it makes",
              !ecs::craft(w, e, "g5_forge") && ecs::inventory_count(inv, "g5_ingot") == 4);

        // A station, used as the player uses it.
        ecs::World w2; const ecs::Entity p = w2.create(), forge = w2.create();
        w2.add<ecs::Inventory>(p, ecs::Inventory{});
        ecs::inventory_add(w2.get<ecs::Inventory>(p), ecs::ItemInstance{"g5_ingot", 3, 0, {}});
        w2.add<ecs::CraftingStation>(forge, ecs::CraftingStation{"station.forge"});
        w2.add<ecs::Interactable>(forge, ecs::Interactable{});
        const bool before = ecs::craft(w2, p, "g5_forge");
        ecs::interact(w2, p, forge);
        check("a recipe with a place is made at a station of that kind", !before && ecs::craft(w2, p, "g5_forge"));
    }

    // G5: economy — wallet, vendor buy/sell, transfer, harvest.
    {
        ecs::World w;
        ecs::GameplayEventBus bus;
        const ecs::Entity shop  = w.create();
        const ecs::Entity buyer = w.create();

        ecs::Vendor vend;
        vend.entries.push_back({"g5_ingot", 10.0f, 5});   // 10 gold each, 5 in stock
        vend.sell_ratio = 0.5f;
        w.add<ecs::Vendor>(shop, vend);

        w.add<ecs::AttributeSet>(buyer, ecs::AttributeSet{});
        ecs::wallet_add(w, buyer, 100.0f);   // 100 gold
        check("wallet balance reflects deposits", ecs::wallet_balance(w, buyer) == 100.0f);

        check("cannot buy more than affordable", !ecs::vendor_buy(w, shop, buyer, "g5_ingot", 20));
        check("vendor_buy deducts gold + gives item + decrements stock (buy 3 = 30g)",
              ecs::vendor_buy(w, shop, buyer, "g5_ingot", 3, &bus) &&
              ecs::wallet_balance(w, buyer) == 70.0f &&
              ecs::inventory_count(w.get<ecs::Inventory>(buyer), "g5_ingot") == 3 &&
              w.get<ecs::Vendor>(shop).entries[0].stock == 2);
        check("vendor_sell removes item + pays value*ratio (sell 1 ingot: value 8 * 0.5 = 4)",
              ecs::vendor_sell(w, shop, buyer, "g5_ingot", 1, &bus) &&
              ecs::wallet_balance(w, buyer) == 74.0f &&
              ecs::inventory_count(w.get<ecs::Inventory>(buyer), "g5_ingot") == 2);

        // A shop file: the vendor takes its goods from there, and keeps what is left itself.
        ecs::shop_registry() = ecs::parse_shops_text("shop smith\n  name The Smith\n  sells g5_ingot price 12 stock 2\n  sells g5_ore\n  sells g5_blade stock 1\n  buys 0.25\nend\n");
        const ecs::Entity smith = w.create();
        { ecs::Vendor v; v.shop = "smith"; w.add<ecs::Vendor>(smith, v); }
        const auto* goods = ecs::open_vendor(w, smith);
        check("a shop file is read: a price of its own, or what the item is worth",
              goods && goods->entries.size() == 3 && ecs::price_of(goods->entries[0]) == 12.0f && goods->entries[0].stock == 2 &&
              ecs::price_of(goods->entries[1]) == 3.0f && goods->entries[1].stock == -1 && ecs::price_of(goods->entries[2]) == 60.0f &&
              goods->entries[2].stock == 1 && ecs::pays_for(*goods, "g5_ingot") == 2.0f);
        const bool bought = ecs::vendor_buy(w, smith, buyer, "g5_ingot", 2, &bus);
        check("sold out is sold out", bought && !ecs::vendor_buy(w, smith, buyer, "g5_ingot", 1, &bus) && ecs::wallet_balance(w, buyer) == 50.0f);
        ecs::vendor_sell(w, smith, buyer, "g5_ingot", 2, &bus);

        // transfer between inventories (container/trade basis)
        const ecs::Entity chest = w.create();
        const int moved = ecs::transfer_item(w, buyer, chest, "g5_ingot", 5);   // only has 2
        check("transfer_item moves what it can between inventories",
              moved == 2 && ecs::inventory_count(w.get<ecs::Inventory>(buyer), "g5_ingot") == 0 &&
              ecs::inventory_count(w.get<ecs::Inventory>(chest), "g5_ingot") == 2);

        // harvest node with respawn cooldown
        const ecs::Entity node = w.create();
        w.add<ecs::HarvestNode>(node, ecs::HarvestNode{"g5_ore", 3, 3, 5.0f, 0.0f});
        check("harvest yields items + then goes on cooldown",
              ecs::harvest(w, node, buyer, &bus) &&
              ecs::inventory_count(w.get<ecs::Inventory>(buyer), "g5_ore") == 3 &&
              w.get<ecs::HarvestNode>(node).cooldown == 5.0f);
        check("cannot harvest again while depleted", !ecs::harvest(w, node, buyer, &bus));
        ecs::tick_harvest(w, 5.0f);
        check("harvest node respawns after its cooldown",
              w.get<ecs::HarvestNode>(node).cooldown == 0.0f && ecs::harvest(w, node, buyer, &bus));

        // authorable + serialize round-trip
        ecs::register_economy_components();
        const ecs::AuthorableComponent* vc = ecs::find_authorable("Vendor");
        check("Vendor is authorable", vc && vc->serialize && vc->deserialize);
        if (vc) {
            const auto b = ecs::serialize_authorable(*vc, &vend);
            ecs::Vendor v2; ecs::deserialize_authorable(*vc, &v2, b.data(), b.size());
            check("Vendor serialize round-trips",
                  v2.entries.size() == 1 && v2.entries[0].item_id == "g5_ingot" &&
                  v2.entries[0].price == 10.0f && v2.sell_ratio == 0.5f && v2.currency == "Gold");
        }
    }

    // G7: world interaction — proximity, pickups, container transfer, events.
    {
        ecs::register_item(ecs::ItemDef{"g7_potion", "Potion", ecs::ItemKind::Consumable, 0, 10, 0.1f, 5.0f, "", {}, {}, {}, {}, ""});
        ecs::World w;
        ecs::GameplayEventBus bus;
        ecs::Entity pickup_src = ecs::null_entity, prompt_src = ecs::null_entity;
        bus.subscribe("pickup", [&](const ecs::GameplayEvent& e) { pickup_src = e.instigator; });
        bus.subscribe("pickup.potion", [&](const ecs::GameplayEvent& e) { prompt_src = e.instigator; });

        const ecs::Entity player = w.create();
        w.add<ecs::Transform>(player, ecs::Transform{});   // at origin

        // a ground pickup 1.5m away (in range), consumed on use
        const ecs::Entity pot = w.create();
        ecs::Transform pt; pt.position = glm::vec3(1.5f, 0.0f, 0.0f);
        w.add<ecs::Transform>(pot, pt);
        w.add<ecs::Interactable>(pot, ecs::Interactable{"Pick up", "pickup.potion", 2.0f, true, true});
        w.add<ecs::Pickup>(pot, ecs::Pickup{"g7_potion", 2});

        // a lever far away (out of range)
        const ecs::Entity lever = w.create();
        ecs::Transform lt; lt.position = glm::vec3(20.0f, 0.0f, 0.0f);
        w.add<ecs::Transform>(lever, lt);
        w.add<ecs::Interactable>(lever, ecs::Interactable{"Pull", "lever.pull", 2.0f, true, false});

        check("nearest_interactable finds the in-range one, ignores the far one",
              ecs::nearest_interactable(w, glm::vec3(0)) == pot);

        check("interact grants the pickup + fires events + consumes",
              ecs::try_interact(w, player, &bus) &&
              w.has<ecs::Inventory>(player) &&
              ecs::inventory_count(w.get<ecs::Inventory>(player), "g7_potion") == 2 &&
              !w.get<ecs::Interactable>(pot).enabled);
        bus.flush();
        check("both pickup and authored interaction events were published", pickup_src == player && prompt_src == player);

        check("consumed interactable is no longer the nearest",
              ecs::nearest_interactable(w, glm::vec3(0)) == ecs::null_entity);
        check("nothing to interact with in range -> false", !ecs::try_interact(w, player, &bus));

        {   // Mover: there and back, by itself, by who is near, and its place from where it stands
            using ecs::Mover;
            const auto run = [](Mover& m, ecs::MoverInput in, float seconds) {
                int opened = 0, closed = 0;
                for (int i = 0; i < static_cast<int>(seconds * 60.0f + 0.5f); ++i) {
                    const auto s = ecs::step_mover(m, in, 1.0f / 60.0f);
                    opened += s.opened; closed += s.closed;
                    in.set_off = false;
                }
                return std::pair{opened, closed};
            };
            Mover door = ecs::mover_like(ecs::MoverKind::SwingDoor);
            const auto went = run(door, {true, false}, 1.1f);
            const bool stays = run(door, {}, 5.0f) == std::pair{0, 0} && door.at == 1.0f;
            run(door, {true, false}, 0.5f);
            const float half = door.at;
            run(door, {true, false}, 0.25f);                       // turned round on its way
            check("a door opens once when it is used, stays, and turns round on its way",
                  went == std::pair{1, 0} && stays && std::fabs(half - 0.5f) < 0.03f && std::fabs(door.at - 0.75f) < 0.05f);
            Mover glass = ecs::mover_like(ecs::MoverKind::AutomaticDoor);
            const bool open = run(glass, {false, true}, 3.0f) == std::pair{1, 0} && glass.at == 1.0f;
            const bool shut = run(glass, {}, 3.0f) == std::pair{0, 1} && glass.at == 0.0f;
            Mover lift = ecs::mover_like(ecs::MoverKind::Lift);
            run(lift, {false, true}, 20.0f);
            const bool waits = lift.at == 1.0f;                     // while somebody stands on it
            run(lift, {}, 7.0f);
            Mover ferry = ecs::mover_like(ecs::MoverKind::Platform);
            const auto trips = run(ferry, {}, 20.5f);              // 1 s, 4 s there, 1 s, 4 s back
            check("an automatic door shuts behind you, a lift waits for you and comes back, a platform goes on",
                  open && shut && waits && lift.at == 0.0f && trips == std::pair{2, 2});
            // A cube of 1 x 2 x 0.1 turned by its left edge: that edge stays where it is.
            Mover m = ecs::mover_like(ecs::MoverKind::SwingDoor);
            const glm::vec3 size(1.0f, 2.0f, 0.1f), at(5.0f, 1.0f, -3.0f);
            const glm::quat turned = glm::angleAxis(0.7f, glm::vec3(0, 1, 0));
            const auto edge = [&](const glm::vec3& p, const glm::quat& q) { return p + q * (glm::vec3(-0.5f, 0.0f, 0.0f) * size); };
            ecs::mover_stands(m, size, at, turned);
            m.at = 0.4f;
            glm::vec3 p; glm::quat q;
            ecs::mover_place(m, size, p, q);
            Mover again = m;                                        // as from a saved game: only `at`, and where it stands
            ecs::mover_stands(again, size, p, q);
            check("it turns about its hinge, and knows its closed place from where it stands",
                  glm::distance(edge(p, q), edge(at, turned)) < 1e-4f && glm::distance(p, at) > 0.1f && glm::distance(again.closed_position, at) < 1e-4f);
            ecs::register_mover_component();
            const auto* type = ecs::find_authorable("Mover");
            m.event = "lever";
            Mover back;
            const auto bytes = ecs::serialize_authorable(*type, &m);
            ecs::deserialize_authorable(*type, &back, bytes.data(), bytes.size());
            check("a Mover is saved with how far it is", back.event == "lever" && back.at == 0.4f && back.hinge == m.hinge && back.open == m.open);
        }

        {   // Hit Parts: the head counts double, between arm and body a shot goes past, without a pose the one sphere counts
            ecs::World g;
            ecs::WeaponDef gun; gun.id = "check_gun"; gun.damage = 10.0f; gun.range = 100.0f; gun.spread_deg = 0.0f;
            ecs::register_weapon(gun);
            const ecs::Entity me = g.create(), who = g.create();
            g.add<ecs::Transform>(me, ecs::Transform{});
            ecs::Transform there; there.position = {0.0f, 0.0f, -10.0f};
            g.add<ecs::Transform>(who, there);
            ecs::CombatActor body; body.hurt_height = 1.0f; body.hurt_radius = 1.2f;
            g.add<ecs::CombatActor>(who, body);
            ecs::HitParts parts;
            parts.parts = {{"head", "", {}, 0.12f, 2.0f}, {"hips", "neck", {}, 0.18f, 1.0f}, {"upperarm", "hand", {}, 0.06f, 0.5f}};
            g.add<ecs::HitParts>(who, parts);
            const auto shot = [&](const glm::vec3& at) {
                ecs::AttributeSet life; life.define("Health", 100.0f, 0.0f, 100.0f);
                if (g.has<ecs::AttributeSet>(who)) g.get<ecs::AttributeSet>(who) = life; else g.add<ecs::AttributeSet>(who, life);
                ecs::WeaponState ws; ws.weapon_id = "check_gun"; ws.ammo_in_mag = 10;
                ecs::fire_weapon(g, me, glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(at - glm::vec3(0.0f, 1.0f, 0.0f)), ws);
                return 100.0f - g.get<ecs::AttributeSet>(who).get("Health");
            };
            const float sphere = shot({0.6f, 1.2f, -10.0f});
            auto& h = g.get<ecs::HitParts>(who);
            h.placed = {{{0.0f, 1.7f, -10.0f}, {0.0f, 1.7f, -10.0f}, 0.12f}, {{0.0f, 0.9f, -10.0f}, {0.0f, 1.45f, -10.0f}, 0.18f}, {{0.45f, 1.4f, -10.0f}, {0.45f, 0.9f, -10.0f}, 0.06f}};
            h.bound();
            const float head = shot({0.0f, 1.72f, -10.0f}), chest = shot({0.05f, 1.2f, -10.0f}), arm = shot({0.45f, 1.1f, -10.0f}), past = shot({0.3f, 1.1f, -10.0f});
            check("a shot in the head counts double, in the arm half, and between arm and body it goes past",
                  sphere == chest && chest > 0.0f && head == 2.0f * chest && arm == 0.5f * chest && past == 0.0f);
            const auto thrown = [&](float x) {      // past it within one step
                g.get<ecs::AttributeSet>(who).set("Health", 100.0f);
                const ecs::Entity ball = g.create();
                ecs::Transform t; t.position = {x, 1.72f, 0.0f};
                g.add<ecs::Transform>(ball, t);
                ecs::Projectile p; p.velocity = {0.0f, 0.0f, -400.0f}; p.damage = 10.0f; p.radius = 0.05f; p.lifetime = 5.0f; p.owner = static_cast<uint32_t>(me);
                g.add<ecs::Projectile>(ball, p);
                ecs::tick_projectiles(g, 0.05f);
                return 100.0f - g.get<ecs::AttributeSet>(who).get("Health");
            };
            check("a fast projectile does not fly through a head, and one beside it misses", thrown(0.0f) == 20.0f && thrown(0.3f) == 0.0f);
            {   // two in one line, the one behind made first: the one in front is hit
                ecs::World two;
                ecs::Entity made[2];
                for (int i = 0; i < 2; ++i) {
                    made[i] = two.create();
                    ecs::Transform t; t.position = {0.0f, 0.0f, i == 0 ? -20.0f : -10.0f};
                    two.add<ecs::Transform>(made[i], t);
                    two.add<ecs::CombatActor>(made[i], body);
                    ecs::AttributeSet life; life.define("Health", 100.0f, 0.0f, 100.0f);
                    two.add<ecs::AttributeSet>(made[i], life);
                }
                const ecs::Entity ball = two.create();
                ecs::Transform t; t.position = {0.0f, 1.0f, 0.0f};
                two.add<ecs::Transform>(ball, t);
                ecs::Projectile p; p.velocity = {0.0f, 0.0f, -600.0f}; p.damage = 10.0f; p.lifetime = 5.0f;
                two.add<ecs::Projectile>(ball, p);
                ecs::tick_projectiles(two, 0.05f);
                check("of two in its way a projectile hits the first",
                      two.get<ecs::AttributeSet>(made[0]).get("Health") == 100.0f && two.get<ecs::AttributeSet>(made[1]).get("Health") == 90.0f);
            }
            ecs::register_hit_parts_component();
            const auto* type = ecs::find_authorable("Hit Parts");
            const auto bytes = ecs::serialize_authorable(*type, &h);
            ecs::HitParts back;
            ecs::deserialize_authorable(*type, &back, bytes.data(), bytes.size());
            check("Hit Parts are saved as they are, without where they were", back.parts == h.parts && back.placed.empty());
        }

        // container: an entity with an Inventory + an Interactable; transfer works
        const ecs::Entity chest = w.create();
        w.add<ecs::Transform>(chest, ecs::Transform{});
        w.add<ecs::Interactable>(chest, ecs::Interactable{"Open", "container.open", 2.0f, true, false});
        w.add<ecs::Inventory>(chest, ecs::Inventory{});
        ecs::inventory_add(w.get<ecs::Inventory>(chest), ecs::ItemInstance{"g7_potion", 3, 0, {}});
        check("interact with a container fires its open event",
              ecs::interact(w, player, chest, &bus));
        bus.flush();
        const int moved = ecs::transfer_item(w, chest, player, "g7_potion", 3);
        check("loot the container via transfer_item (chest 3 -> player)",
              moved == 3 && ecs::inventory_count(w.get<ecs::Inventory>(player), "g7_potion") == 5 &&
              ecs::inventory_count(w.get<ecs::Inventory>(chest), "g7_potion") == 0);

        // authorable + serialize round-trip
        ecs::register_interaction_components();
        const ecs::AuthorableComponent* ic = ecs::find_authorable("Interactable");
        check("Interactable is authorable", ic && ic->serialize && ic->deserialize);
        if (ic) {
            ecs::Interactable src{"Talk", "npc.talk", 3.5f, true, false};
            const auto b = ecs::serialize_authorable(*ic, &src);
            ecs::Interactable dst; ecs::deserialize_authorable(*ic, &dst, b.data(), b.size());
            check("Interactable serialize round-trips",
                  dst.prompt == "Talk" && dst.event == "npc.talk" && dst.range == 3.5f &&
                  dst.enabled && !dst.consume_on_use);
        }
    }

    // G6: quests — event-driven objectives, stages, rewards, journal.
    {
        ecs::register_item(ecs::ItemDef{"g6_reward", "Reward", ecs::ItemKind::Misc, 0, 10, 0.0f, 0.0f, "", {}, {}, {}, {}, ""});
        ecs::quest_registry() = ecs::parse_quests_text(
            "quest hunt\n  name Hunt\n  goal Kill 3 wolves\n    on combat.hit\n    of wolf\n    count 3\n"
            "  goal Pick up 2 pelts\n    step 2\n    on pickup\n    of pelt\n    count 2\n"
            "  reward g6_reward 1\n  xp 100\n  money 50\n  tag quest.hunt.done\n  next tell\nend\n"
            "quest tell\n  needs hunt\n  goal Kill the leader\n    on died\n    of wolf.leader\nend\n");
        check("a quest file is read", ecs::quest_registry().size() == 2 && ecs::quest_registry()[0].steps().size() == 2 &&
              ecs::quest_registry()[0].money == 50.0f && ecs::quest_registry()[0].goals[1].count == 2 && ecs::quest_registry()[1].needs == "hunt");

        ecs::World w; ecs::GameplayEventBus bus;
        const ecs::Entity player = w.create();
        w.add<ecs::AttributeSet>(player, ecs::AttributeSet{});
        w.add<ecs::Progression>(player, ecs::Progression{});
        bus.subscribe("*", [&](const ecs::GameplayEvent& ev) { ecs::advance_quests(w, ev, &bus); });

        check("a quest that needs another waits for it", !ecs::start_quest(w, player, "tell", &bus));
        ecs::start_quest(w, player, "hunt", &bus);
        check("quest starts + is in the active log", w.has<ecs::QuestLog>(player) &&
              ecs::find_progress(w.get<ecs::QuestLog>(player), "hunt") != nullptr);

        auto hit_wolf = [&] { ecs::GameplayEvent e; e.name = "combat.hit"; e.instigator = player; e.param = "wolf"; bus.publish(e); bus.flush(); };
        hit_wolf(); hit_wolf();
        check("objective counts matching events (2/3)",
              ecs::find_progress(w.get<ecs::QuestLog>(player), "hunt")->counts[0] == 2);
        { ecs::GameplayEvent e; e.name = "combat.hit"; e.instigator = player; e.param = "rat"; bus.publish(e); bus.flush(); }
        check("objective ignores non-matching param (still 2/3)",
              ecs::find_progress(w.get<ecs::QuestLog>(player), "hunt")->counts[0] == 2);
        hit_wolf();   // 3/3 -> advance to stage 2
        check("completing a stage advances to the next",
              ecs::find_progress(w.get<ecs::QuestLog>(player), "hunt")->stage == 1);

        auto pick_pelt = [&] { ecs::GameplayEvent e; e.name = "pickup"; e.instigator = player; e.param = "pelt"; bus.publish(e); bus.flush(); };
        pick_pelt(); pick_pelt();   // 2/2 -> quest complete + reward
        auto& log = w.get<ecs::QuestLog>(player);
        check("finishing the last stage completes the quest, and the next one begins",
              log.active.size() == 1 && log.active[0].quest_id == "tell" && log.completed.size() == 1 && log.completed[0] == "hunt");
        check("quest reward granted (item + XP + currency + tag)",
              ecs::inventory_count(w.get<ecs::Inventory>(player), "g6_reward") == 1 &&
              w.get<ecs::Progression>(player).xp == 100.0f &&
              ecs::wallet_balance(w, player) == 50.0f &&
              w.get<ecs::GameplayTags>(player).has("quest.hunt.done"));

        // Who killed it stands with the dead one; one that died by itself does not count.
        const auto die = [&](ecs::Entity by) {
            const ecs::Entity wolf = w.create();
            w.add<ecs::GameplayTags>(wolf, ecs::GameplayTags{});
            w.get<ecs::GameplayTags>(wolf).add("wolf.leader");
            ecs::DamageLog hurt; hurt.last_by = by;
            w.add<ecs::DamageLog>(wolf, hurt);
            ecs::GameplayEvent e; e.name = "died"; e.target = wolf; e.param = "team.enemy"; bus.publish(e); bus.flush();
            return ecs::quest_done(w.get<ecs::QuestLog>(player), "tell");
        };
        const bool others = die(ecs::null_entity);
        check("a kill counts for the one who did it", !others && die(player));

        // A reward with no room for it waits.
        ecs::QuestLog full; full.owed.push_back({"g6_reward", 1});
        ecs::register_quest_component();
        const ecs::AuthorableComponent* qc = ecs::find_authorable("Quest Log");
        const auto bytes = ecs::serialize_authorable(*qc, &full);
        ecs::QuestLog back; ecs::deserialize_authorable(*qc, &back, bytes.data(), bytes.size());
        w.get<ecs::QuestLog>(player).owed = back.owed;
        auto& bag = w.get<ecs::Inventory>(player);
        bag.items.clear(); bag.max_slots = 1; ecs::inventory_add(bag, ecs::ItemInstance{"pelt", 1, 0, {}});
        hit_wolf();
        const bool waits = w.get<ecs::QuestLog>(player).owed.size() == 1;
        ecs::inventory_remove(w.get<ecs::Inventory>(player), "pelt", 1);
        hit_wolf();
        check("a reward that has no room waits, and comes when there is some",
              waits && w.get<ecs::QuestLog>(player).owed.empty() && ecs::inventory_count(w.get<ecs::Inventory>(player), "g6_reward") == 1);
    }

    // G8: NPCs — factions, reputation, aggro/threat, spawners.
    {
        ecs::set_faction_standing("bandits", "town", ecs::Standing::Hostile);
        ecs::World w; ecs::GameplayEventBus bus;
        const ecs::Entity guard  = w.create();  w.add<ecs::Faction>(guard,  ecs::Faction{"town"});
        const ecs::Entity bandit = w.create();  w.add<ecs::Faction>(bandit, ecs::Faction{"bandits"});
        const ecs::Entity friend_ = w.create(); w.add<ecs::Faction>(friend_, ecs::Faction{"town"});
        check("hostile factions are hostile", ecs::are_hostile(w, guard, bandit));
        check("same faction is not hostile", !ecs::are_hostile(w, guard, friend_) &&
              ecs::standing_between(w, guard, friend_) == ecs::Standing::Friendly);

        ecs::adjust_reputation(w, guard, "town", 25.0f);
        ecs::adjust_reputation(w, guard, "town", -5.0f);
        check("reputation accumulates per faction", ecs::reputation(w, guard, "town") == 20.0f);

        w.add<ecs::Aggro>(bandit, ecs::Aggro{});
        ecs::add_threat(w, bandit, guard, 10.0f);
        ecs::add_threat(w, bandit, friend_, 25.0f);
        check("aggro targets the highest-threat source", ecs::aggro_target(w, bandit) == friend_);
        ecs::add_threat(w, bandit, guard, 30.0f);   // guard now 40 > 25
        check("aggro retargets when threat shifts", ecs::aggro_target(w, bandit) == guard);
        // Files: who is whose enemy, and what a reputation does to somebody of no faction.
        for (const auto& d : ecs::parse_factions_text("faction g8_wolves\n name Wolves\n others hostile\n killed -5\n killed_for g8_folk 30\nend\n"
                                                      "faction g8_folk\n hostile g8_wolves\n killed -100\n likes_above 50\nend\n"))
            ecs::register_faction(d);
        const ecs::Entity wolf = w.create(), folk = w.create(), hero = w.create();
        w.add<ecs::Faction>(wolf, ecs::Faction{"g8_wolves"}); w.add<ecs::Faction>(folk, ecs::Faction{"g8_folk"});
        w.add<ecs::AttributeSet>(hero, ecs::AttributeSet{});
        check("a faction's file says who its enemies are, from both sides", ecs::are_hostile(w, wolf, folk) && ecs::are_hostile(w, folk, wolf) &&
              ecs::are_hostile(w, wolf, hero) && ecs::standing(w, hero, folk) == ecs::Standing::Neutral);
        ecs::reputation_for_kill(w, wolf, hero); ecs::reputation_for_kill(w, wolf, hero);
        check("killing its enemies makes a friend", ecs::reputation(w, hero, "g8_folk") == 60.0f && ecs::reputation(w, hero, "g8_wolves") == -10.0f && ecs::on_side_of(w, hero, folk));
        ecs::reputation_for_kill(w, folk, hero); ecs::reputation_for_kill(w, folk, hero);
        check("and killing its people an enemy", ecs::are_hostile(w, folk, hero));
        {
            ecs::GameplayTags red; red.add("team.g8"); w.add<ecs::GameplayTags>(folk, red); w.add<ecs::GameplayTags>(hero, red);
            check("one team is one team, whatever the factions say", ecs::on_side_of(w, folk, hero));
        }
        w.get<ecs::Aggro>(bandit).calms = 10.0f;
        for (int i = 0; i < 26; ++i) ecs::tick_aggro(w, 0.1f);
        check("threat fades", ecs::aggro_target(w, bandit) == guard && w.get<ecs::Aggro>(bandit).table.size() == 1);
        ecs::clear_threat(w, bandit);
        check("clearing threat drops the target", ecs::aggro_target(w, bandit) == ecs::null_entity);

        // spawner: request every interval up to max_alive, resumes after a death
        const ecs::Entity spawner = w.create();
        w.add<ecs::Spawner>(spawner, ecs::Spawner{"g8_wolf", 2, 1.0f, 5.0f, 0.0f, 0});
        int requests = 0;
        bus.subscribe("spawn.request", [&](const ecs::GameplayEvent&) { ++requests; });
        ecs::tick_spawners(w, 1.0f, &bus); bus.flush();   // alive 0->1, request
        ecs::tick_spawners(w, 1.0f, &bus); bus.flush();   // alive 1->2, request
        ecs::tick_spawners(w, 1.0f, &bus); bus.flush();   // at max -> no request
        check("spawner requests up to max_alive then stops", requests == 2 &&
              w.get<ecs::Spawner>(spawner).alive == 2);
        ecs::spawner_report_death(w, spawner);
        ecs::tick_spawners(w, 1.0f, &bus); bus.flush();   // one died -> request again
        check("spawner resumes after a reported death", requests == 3);
    }

    // G9: persistence — SaveGame captures/restores gameplay state by SaveId.
    {
        ecs::register_persistence_components();
        ecs::register_attribute_component();

        ecs::World src;
        const ecs::Entity p = src.create();
        src.add<ecs::SaveId>(p, ecs::SaveId{1001});
        src.add<ecs::AttributeSet>(p, ecs::AttributeSet{});
        src.get<ecs::AttributeSet>(p).define("Health", 100, 0, 100);
        src.get<ecs::AttributeSet>(p).set("Health", 42);
        src.add<ecs::Inventory>(p, ecs::Inventory{});
        ecs::inventory_add(src.get<ecs::Inventory>(p), ecs::ItemInstance{"g6_reward", 3, 0, {}});

        const std::string text = ecs::SaveGame::capture(src).to_text();
        check("SaveGame captures SaveId'd entities", ecs::SaveGame::from_text(text).entries.size() == 1);

        // restore into a FRESH world (no entities): apply creates + keys them
        ecs::World dst;
        ecs::SaveGame::from_text(text).apply(dst);
        ecs::Entity restored = ecs::null_entity;
        dst.each<ecs::SaveId>([&](ecs::Entity e, ecs::SaveId& s) { if (s.value == 1001) restored = e; });
        check("SaveGame restores an entity by its SaveId", restored != ecs::null_entity);
        check("restored gameplay state matches (Health 42 + 3 items)",
              restored != ecs::null_entity &&
              dst.get<ecs::AttributeSet>(restored).get("Health") == 42.0f &&
              dst.has<ecs::Inventory>(restored) &&
              ecs::inventory_count(dst.get<ecs::Inventory>(restored), "g6_reward") == 3);

        // A scene's .gameplay file: its entries are the objects of the scene, whatever
        // Save Id they have, and it is written back as one.
        ecs::World made;
        const ecs::Entity o = made.create();
        made.add<ecs::AttributeSet>(o, ecs::AttributeSet{});
        made.add<ecs::SaveId>(o, ecs::SaveId{ecs::kSaveKeyPlayer});
        std::string parts = ecs::Prefab::capture(made, o, "Object").to_text();
        parts.erase(0, parts.find('\n') + 1);
        const std::string by_id = "# The gameplay components of a scene's objects, by their permanent ID\nGAMEPLAY_VERSION=2\nOBJECT x9876543210\n" + parts +
                                  "OBJECT x12 off\n" + parts + "OBJECT x2\n" + parts;
        const std::string by_place = "# GameWorldshaper gameplay components (entity-index keyed)\nENTITY 0\n" + parts + "ENTITY 1 off\n" + parts + "ENTITY 7\n" + parts;
        for (const std::string& file : {by_id, by_place}) {
            const ecs::SaveGame start = ecs::SaveGame::from_text(file);
            ecs::World scn;
            start.apply(scn);
            size_t objects = 0;
            scn.each<ecs::SceneObject>([&](ecs::Entity e, ecs::SceneObject& s) {
                objects += scn.has<ecs::AttributeSet>(e) && scn.get<ecs::SaveId>(e).value == ecs::kSaveKeyPlayer && s.value != 12 && s.value != 1;
            });
            const bool ids = file == by_id;
            check(ids ? "a scene's gameplay file is read by its objects' permanent IDs, without what is switched off" : "one of an older version by their places",
                  objects == 2 && start.entries.size() == 3 && start.entries[1].off && start.entries[0].key == (ids ? 9876543210ull : 0ull));
            check("and written back as it was", start.after(ecs::SaveGame::capture(scn, start.by)).to_text() == file);
            std::vector<ecs::Entity> gone;
            scn.each<ecs::SceneObject>([&](ecs::Entity e, ecs::SceneObject& s) { if (s.value == start.entries[0].key) gone.push_back(e); });
            for (ecs::Entity e : gone) scn.destroy(e);
            const std::string left = start.after(ecs::SaveGame::capture(scn, start.by)).to_text();
            check("an object that is gone in the run is not in it", gone.size() == 1 && ecs::SaveGame::from_text(left).entries.size() == 2);
        }

        // world flags
        ecs::WorldFlags wf;
        ecs::set_world_flag(wf, "boss.dragon.killed", 1);
        ecs::set_world_flag(wf, "chests.opened", 3);
        ecs::set_world_flag(wf, "chests.opened", 4);   // overwrite
        check("world flags set/get + overwrite",
              ecs::world_flag(wf, "boss.dragon.killed") == 1 && ecs::world_flag(wf, "chests.opened") == 4 &&
              ecs::world_flag(wf, "missing") == 0 && wf.flags.size() == 2);
    }

    // gws project: one thing in a file changes, and one line of it (ecs/gameplay_text.h).
    {
        const ecs::AuthorableComponent& health = *ecs::find_authorable("Health");
        const ecs::AuthorableComponent& ability = *ecs::find_authorable("Ability State");
        const std::string full = ecs::to_hex(ecs::default_component_bytes(health)), idle = ecs::to_hex(ecs::default_component_bytes(ability));
        const auto lines = [](const std::string& t) {
            std::vector<std::string> v;
            std::istringstream in(t);
            for (std::string l; std::getline(in, l);) v.push_back(l);
            return v;
        };
        for (const std::string nl : {"\n", "\r\n"}) {
            const auto file = [&](std::string t) {
                for (size_t at = 0; (at = t.find('\n', at)) != std::string::npos; at += nl.size()) t.replace(at, 1, nl);
                return t;
            };
            // A component nobody here knows, and Health with a field more than here.
            const std::string scene = file("# The gameplay components\nGAMEPLAY_VERSION=2\nOBJECT x70\nHealth\t" + full + "ff00\nWeather Sense\t0011\nOBJECT x9876543210 off\nAbility State\t" + idle + "\n");
            ecs::GameplayText t(scene);
            check("a gameplay file as text: its objects and what they have, and unchanged when nothing is changed",
                  t.text() == scene && t.objects().size() == 2 && t.objects()[1].key == 9876543210ull && t.objects()[1].off && !t.objects()[0].off &&
                      t.components(t.objects()[0]) == std::vector<std::string>{"Health", "Weather Sense"} && t.permanent_ids() && !t.saved_game() && t.problem().empty());

            std::vector<uint8_t> bytes;
            std::string why;
            const bool set = t.read(70, "Health", bytes) && ecs::set_component_field(health, bytes, "current", "42.5", why);
            t.write(70, "Health", bytes);
            const auto before = lines(scene), after = lines(t.text());
            size_t different = 0;
            for (size_t i = 0; i < before.size() && before.size() == after.size(); ++i) different += before[i] != after[i];
            ecs::Health now;
            ecs::deserialize_authorable(health, &now, bytes.data(), bytes.size());
            check("setting a field changes one line, and in it what it has to", set && before.size() == after.size() && different == 1 && now.current == 42.5f && now.max == 100.0f && now.regen == 0.0f);
            check("what a newer version has added to the component stays", bytes.size() == ecs::default_component_bytes(health).size() + 2 && bytes.back() == 0 && bytes[bytes.size() - 2] == 0xff);

            // Numbers of every kind; and what is none, or no field, changes nothing.
            ecs::AbilityState state;
            t.read(9876543210ull, "Ability State", bytes);
            bool all = true;
            for (const auto& [field, value] : {std::pair{"ability", "-3"}, {"cooldown", "1.25"}, {"charges", "4000000000"}, {"flags", "1"}})
                all = all && ecs::set_component_field(ability, bytes, field, value, why);
            ecs::deserialize_authorable(ability, &state, bytes.data(), bytes.size());
            check("whole numbers are set as whole numbers", all && state.ability == -3 && state.cooldown == 1.25f && state.charges == 4000000000u && state.flags == 1);
            const auto kept = bytes;
            bool refused = true;
            for (const auto& [field, value] : {std::pair{"ability", "many"}, {"cooldown", "1.5s"}, {"charges", ""}, {"mana", "5"}}) {
                why.clear();
                refused = refused && !ecs::set_component_field(ability, bytes, field, value, why) && !why.empty();
            }
            check("a value that does not fit and a field that is not there are refused, with the reason", refused && bytes == kept && why.find("cooldown") != std::string::npos);

            // Added and removed again. An object without any gets its place in the scene's order.
            ecs::GameplayText u(scene);
            u.write(70, "Ability State", ecs::default_component_bytes(ability));
            const auto with = u.components(u.objects()[0]);
            const bool added = u.remove(70, "Ability State") && u.text() == scene;
            check("an added component stands where the editor writes it, and removed again leaves nothing behind", with == std::vector<std::string>{"Health", "Ability State", "Weather Sense"} && added);
            u.add_object(5, false, {70, 71, 9876543210ull});
            u.add_object(71, true, {9876543210ull});
            u.add_object(8, false, {});
            for (uint64_t k : {5, 71, 8}) u.write(k, "Health", ecs::default_component_bytes(health));
            std::vector<uint64_t> order;
            for (const auto& o : u.objects()) order.push_back(o.key);
            check("so does an object that had none", order == std::vector<uint64_t>{5, 70, 71, 9876543210ull, 8} && u.find(71)->off && !u.find(8)->off &&
                                                         u.text().find("OBJECT x71 off" + nl + "Health\t" + full + nl + "OBJECT x9876543210 off" + nl) != std::string::npos);
            for (uint64_t k : {5, 71, 8}) u.remove(k, "Health");
            check("and it goes with its last component", u.text() == scene);
            check("a file of a newer version is left alone, and one with an open merge conflict",
                  !ecs::GameplayText(file("GAMEPLAY_VERSION=3\nOBJECT x1\n")).problem().empty() && !ecs::GameplayText(file("GAMEPLAY_VERSION=2\n<<<<<<< HEAD\nOBJECT x1\n")).problem().empty());

            const std::string saved = file("SAVEGAME 1\nENTITY 500\nPREFAB Save\nHealth\t" + full + "\n");
            ecs::GameplayText s(saved);
            s.write(500, "Ability State", ecs::default_component_bytes(ability));
            check("a saved game goes by its Save Ids", s.saved_game() && !s.permanent_ids() && ecs::SaveGame::from_text(s.text()).by == ecs::SaveGame::By::SaveId &&
                                                           s.text() == saved + "Ability State\t" + idle + nl);
        }
    }

    // Behaviours: the tree that is every agent's, and what a file can say.
    {
        using Do = ecs::AgentWish::Do;
        check("the default behaviour has no mistake in it", ecs::behavior_problems(ecs::default_behavior()).empty());
        ecs::AgentMind mind;
        ecs::AgentSenses s;
        s.leash = 50.0f; s.home = true;
        const auto run = [&](float dt = 0.1f) { return mind.think(ecs::default_behavior(), 1, s, dt); };
        check("calm, it patrols", run().doing == Do::Patrol);
        s.senses = s.sees = s.alarmed = s.target = true; s.distance = 10.0f; s.home = false; s.from_home = 10.0f;
        check("what it notices it chases at once", run().doing == Do::Chase && mind.at() == "fight");
        s.senses = s.sees = false;
        check("out of sight it follows the trail", run().doing == Do::Chase && mind.at() == "hunt");
        s.trail_ends = true;
        check("where that ends it looks about", run().doing == Do::Search);
        float sought = 0.0f;
        for (; run().doing == Do::Search && sought < 20.0f; sought += 0.1f) {}
        check("for some seconds, then it goes home", sought > 3.5f && sought < 6.5f && run().doing == Do::GoHome);
        s.senses = true;
        check("and turns round when it notices something", run().doing == Do::Chase);
        s.senses = false;
        run(); run();
        s.home = true;
        ecs::AgentWish w;
        for (int i = 0; i < 90 && !w.calm; ++i) w = run();
        check("at home it is calm again", w.calm);
        s.alarmed = false;
        check("and patrols", run().doing == Do::Patrol);
        s.alarmed = s.senses = true; s.home = false; s.from_home = 60.0f;
        w = run();
        check("beyond its leash it gives up and forgets for a while", w.doing == Do::GoHome && w.forget == 4.0f);
        check("once", run().forget < 0.0f);

        const auto boss = ecs::parse_behaviors_text(
            "behavior boss\n  step rage\n    if health below 30\n    does ability slam, event boss.angry\n"
            "  step dance\n    if sees\n    runs in_order\n"
            "  step wait\n    under dance\n    does stand 1\n  step hit\n    under dance\n    does attack\n"
            "  step guard\n    does walk_to Old Gate 2, stand\nend\n");
        check("a file with steps under a step", boss.size() == 1 && boss[0].steps.size() == 5 && boss[0].steps[1].runs == ecs::BehaviorStep::InOrder && ecs::behavior_problems(boss[0]).empty());
        ecs::World world;
        ecs::GameplayEventBus bus;
        int angry = 0;
        bus.subscribe("boss.angry", [&](const ecs::GameplayEvent&) { ++angry; });
        ecs::AgentMind two;
        ecs::AgentSenses b;
        b.world = &world; b.self = world.create(); b.bus = &bus;
        float gate = 8.0f;
        b.far_to = [&](const std::string& name) { return name == "Old Gate" ? gate : 1e9f; };
        const auto think = [&] { const auto o = two.think(boss[0], 1, b, 0.1f); bus.flush(); return o; };
        check("it walks to an object by its name", think().doing == Do::WalkTo && two.think(boss[0], 1, b, 0.1f).object == "Old Gate");
        gate = 1.0f;
        check("and stands there", think().doing == Do::Stand);
        b.sees = true;
        check("one after the other: it waits ...", think().doing == Do::Stand && two.at() == "wait");
        for (int i = 0; i < 12; ++i) think();
        check("... then hits", think().doing == Do::Attack && two.at() == "hit");
        b.health = 20.0f;
        const auto raging = think();
        check("below 30 percent another attack, and nothing else stops for it", raging.ability == "slam" && raging.doing == Do::Attack);
        think(); think();
        check("the event comes once", angry == 1);
        b.health = 100.0f; think(); b.health = 20.0f; think();
        check("and again the next time", angry == 2);
        const auto bad = ecs::parse_behaviors_text("behavior b\n  step a\n    under c\n    if smells\n    does dance\n  step d\n    under d\n    does chase\nend\n");
        check("what a file gets wrong is said", bad.size() == 1 && ecs::behavior_problems(bad[0]).size() >= 4);
    }
    std::printf("== GAM-7: map, notices, comparing ==\n");
    {
        const ecs::MapView north{{10.0f, 20.0f}, 50.0f, 0.0f};
        const glm::vec2 up = ecs::to_map(north, {10.0f, -30.0f});
        check("what is 50 m north is at the map's upper edge",
              std::abs(up.x) < 1e-4f && std::abs(up.y + 1.0f) < 1e-4f);
        const ecs::MapView east{{0.0f, 0.0f}, 10.0f, ecs::map_heading({1.0f, 0.0f, 0.0f})};
        const glm::vec2 ahead = ecs::to_map(east, {10.0f, 0.0f});
        check("on a turning map what lies ahead is up",
              std::abs(ahead.x) < 1e-4f && std::abs(ahead.y + 1.0f) < 1e-4f);
        const glm::vec2 back = ecs::from_map(east, ecs::to_map(east, {3.0f, -7.0f}));
        check("a click on the map is the place it shows",
              glm::length(back - glm::vec2(3.0f, -7.0f)) < 1e-3f);
        glm::vec2 far(3.0f, 4.0f), near_by(0.2f, 0.1f);
        check("a marker far off sits on the round edge",
              ecs::pull_onto_map(far, {1.0f, 1.0f}, true) && std::abs(glm::length(far) - 1.0f) < 1e-4f && !ecs::pull_onto_map(near_by, {1.0f, 1.0f}, true));

        ecs::register_items_text("item g7_cap\n  name Cap\n  kind armor\n  slot head\n  mod Armor 5\n  mod Speed 1\nend\n"
                                 "item g7_helm\n  name Helmet\n  kind armor\n  slot head\n  mod Armor 12\nend\n");
        const ecs::ItemInstance cap{"g7_cap", 1, 0, {}}, helm{"g7_helm", 1, 0, {}};
        const auto diff = ecs::compare_items(helm, &cap);
        check("a helmet against the cap that is worn: +7 armor, -1 speed",
              diff.size() == 2 && diff[0].what == "Armor" && diff[0].by == 7.0f && diff[0].better && diff[1].by == -1.0f && !diff[1].better);

        ecs::World w;
        const auto e = w.create();
        auto& bag = w.add<ecs::Inventory>(e);
        bag.items.push_back(cap);
        const auto before = ecs::everything_of(w, e);
        ecs::Equipment worn;
        worn.slots.push_back({"head", cap});
        w.add<ecs::Equipment>(e, worn);
        bag.items.clear();
        check("putting something on is no news",
              ecs::gained(before, ecs::everything_of(w, e)).empty());
        bag.items.push_back(helm);
        const auto news = ecs::gained(before, ecs::everything_of(w, e));
        check("something new in the bag is",
              news.size() == 1 && news[0].first == "g7_helm" && news[0].second == 1);
        check("without a Game HUD a card is as it was",
              ecs::compare_line(w, e, helm).empty());
        w.add<ecs::GameHud>(e);
        check("with one it says what would change",
              ecs::compare_line(w, e, helm).find("Instead of Cap") == 0);

        std::vector<std::uint8_t> bytes;
        ecs::MapMarker m{"Mill", "icons/mill.png", 0.1f, 0.2f, 0.3f, false, 25.0f}, again;
        ecs::serialize_map_marker(&m, bytes);
        ecs::deserialize_map_marker(&again, bytes.data(), bytes.size());
        check("a marker is saved whole",
              again.name == "Mill" && again.icon == m.icon && !again.at_edge && again.within == 25.0f && again.b == 0.3f);
    }
    // Dialogue: what somebody says, what can be answered, and what comes of it.
    {
        using namespace schizo;
        const auto defs = ecs::parse_dialogues_text(
            "dialogue dlg_farmer\n  name Old farmer\n"
            "  line back\n    if flag dlg.helped\n    says Thank you!\n"
            "  line hello\n    says Will you help?\n    sound assets/audio/hello.wav\n"
            "  choice hello\n    says I will.\n    if not flag dlg.helped\n    does flag dlg.helped, give dlg_bread 2, tag guild.friend\n    to none thanks\n"
            "  choice hello\n    says Here is a coin.\n    does take dlg_coin 2\n    grey\n"
            "  choice hello\n    says Secret.\n    if tag guild.thief\n"
            "  line none\n    if level 99\n    says No.\n"
            "  line thanks\n    says Good.\n    to end_of_it\n"
            "  line end_of_it\n    says Goodbye.\n    does event dlg.over a b\n"
            "end\n");
        check("dialogue: file read", defs.size() == 1 && defs[0].lines.size() == 5 && defs[0].choices.size() == 3 && defs[0].lines[1].sound == "assets/audio/hello.wav" && defs[0].choices[1].grey);
        if (defs.size() == 1) {
            ecs::World w;
            ecs::GameplayEventBus bus;
            std::vector<std::string> heard;
            bus.subscribe("dlg.over", [&](const ecs::GameplayEvent& ev) { heard.push_back(ev.param); });
            auto kept = ecs::dialogue_registry();
            ecs::dialogue_registry() = defs;
            const auto who = w.create(), other = w.create();
            w.add<ecs::Inventory>(who, ecs::Inventory{});
            w.add<ecs::Talker>(other, ecs::Talker{"dlg_farmer"});
            const auto line = [&] { const auto* t = w.try_get<ecs::Talking>(who); return t ? t->line : std::string("-"); };
            check("dialogue: begins with the first line that can be said", ecs::start_talk(w, who, other, {}, &bus) && line() == "hello");
            const auto open = w.get<ecs::Talking>(who).answers;
            check("dialogue: an answer that cannot be paid is grey, a closed one is not there",
                  open.size() == 2 && open[0] == ecs::DialogueAnswer{0, true} && open[1] == ecs::DialogueAnswer{1, false});
            check("dialogue: neither can be chosen, and it does not go on without an answer",
                  !ecs::talk_answer(w, who, 1, &bus) && !ecs::talk_answer(w, who, 2, &bus) && !ecs::talk_answer(w, who, -1, &bus) && line() == "hello");
            check("dialogue: an answer does what it says and goes to the first line that can be said", ecs::talk_answer(w, who, 0, &bus) && line() == "thanks" &&
                  ecs::inventory_count(w.get<ecs::Inventory>(who), "dlg_bread") == 2 && w.get<ecs::GameplayTags>(who).has("guild.friend"));
            check("dialogue: goes on by itself, and ends", ecs::talk_answer(w, who, -1, &bus) && line() == "end_of_it" && ecs::talk_answer(w, who, -1, &bus) && line() == "-");
            bus.flush();
            check("dialogue: an event with its words", heard == std::vector<std::string>{"a b"});
            check("dialogue: the next time the flag counts", ecs::start_talk(w, who, other, {}, &bus) && line() == "back");
            std::vector<uint8_t> sent;
            ecs::serialize_talking(&w.get<ecs::Talking>(who), sent);
            ecs::Talking seen;
            ecs::deserialize_talking(&seen, sent.data(), sent.size());
            check("dialogue: a guest sees the same", seen.line == "back" && seen.answers == w.get<ecs::Talking>(who).answers && seen.turn == w.get<ecs::Talking>(who).turn);
            w.destroy(other);
            ecs::tick_talks(w, &bus);
            check("dialogue: over when the other one is gone", line() == "-");
            ecs::DialogueDef bad = defs[0];
            bad.choices[0].to = "nowhere"; bad.choices[1].does = "tkae dlg_coin"; bad.lines[1].when = "";
            const auto wrong = ecs::dialogue_problems(bad);
            check("dialogue: what is wrong with it is said", std::any_of(wrong.begin(), wrong.end(), [](const std::string& s) { return s.find("'nowhere'") != std::string::npos; }) &&
                  std::any_of(wrong.begin(), wrong.end(), [](const std::string& s) { return s.find("'tkae'") != std::string::npos; }));
            ecs::dialogue_registry() = std::move(kept);
        }
    }

    // G10: players among themselves -- names, parties, guilds, chat, trade, leaderboards.
    [&] {
        using namespace ecs;
        World w; SocialState s; GameplayEventBus bus;
        auto mk=[&](float x){Entity e=w.create(); LocalToWorld l; l.value=glm::mat4(1); l.value[3]=glm::vec4(x,0,0,1); w.add<LocalToWorld>(e,l); w.add<Inventory>(e,Inventory{}); w.add<AttributeSet>(e,AttributeSet{}); return e;};
        Entity a=mk(0),b=mk(3),c=mk(60);
        std::vector<PlayerBody> here={{1,a,"Mia"},{2,b,"Mia"},{3,c,"<b>Tom</b> {player.x}"}};
        auto tick=[&]{social_tick(w,s,0.1f,here);}; tick();
        check("players: names", s.players.size()==3&&s.players[1].name=="Mia 2"&&s.players[2].name.find('<')==std::string::npos&&s.players[2].name.find('{')==std::string::npos);
        check("players: invite", social_do(w,s,1,"party_invite","2",&bus)&&s.asked.size()==1); check("players: accept", social_do(w,s,2,"accept","0",&bus)&&party_of(s,2)&&party_of(s,1)==party_of(s,2)); tick();
        check("players: tag", party_tag(w,a)==party_tag(w,b)&&!party_tag(w,a).empty()&&party_tag(w,c).empty());
        check("players: only the leader", !social_do(w,s,2,"party_kick","1")&&!social_do(w,s,2,"party_invite","3"));
        check("players: near", chat_recipients(w,s,1,ChatChannel::Near,0).size()==2); check("players: say", social_do(w,s,1,"say","/p hello <3 {x}",&bus)&&s.chat.back().to.size()==2&&s.chat.back().text=="hello <3 (x)");
        check("players: whisper", social_do(w,s,1,"say","/w Mia 2 psst")&&s.chat.back().text=="psst"&&s.chat.back().to==std::vector<PlayerId>({1,2}));
        check("players: no guild", !social_do(w,s,1,"say","/g x")); 
        int n=0; for(int i=0;i<20;++i) n+=social_do(w,s,3,"say","hey"); check("players: flood", n>=5&&n<=7);
        check("players: found", social_do(w,s,1,"guild_found","Wolves")); tick(); check("players: guild invite", social_do(w,s,1,"guild_invite","2")&&social_do(w,s,2,"accept","0")); tick();
        check("players: rank", !social_do(w,s,2,"guild_kick","1")&&social_do(w,s,1,"guild_rank","2")&&w.get<GuildMember>(b).rank==1);
        check("players: leader leaves", social_do(w,s,1,"guild_leave","")&&w.get<GuildMember>(b).rank==2&&!w.has<GuildMember>(a)); tick();
        register_item(ItemDef{"g10_gem","Gem",ItemKind::Material,0,99,0.0f,100.0f,"",{},{},{},{},""});
        inventory_add(w.get<Inventory>(a),ItemInstance{"g10_gem",5,0,{}}); wallet_add(w,b,500);
        check("players: too far", !social_do(w,s,1,"trade","3")); check("players: trade", social_do(w,s,1,"trade","2")&&social_do(w,s,2,"accept","0")&&trade_of(s,1));
        check("players: one", social_do(w,s,1,"trade_one","0:g10_gem")&&social_do(w,s,1,"trade_one","0:g10_gem")&&trade_of(s,1)->side[0].items[0].quantity==2);
        check("players: not more than there is", social_do(w,s,1,"trade_put","0:g10_gem")&&trade_of(s,1)->side[0].items[0].quantity==5&&!social_do(w,s,1,"trade_one","0:g10_gem"));
        check("players: money", social_do(w,s,2,"trade_money","9999")&&trade_of(s,1)->side[1].money==500.0f&&social_do(w,s,2,"trade_money","300"));
        auto v=view_for(s,2); SocialState g; check("players: view", read_view(g,v)&&g.me==2&&g.players.size()==3&&trade_of(g,2)->side[0].items[0].def_id=="g10_gem"&&!g.chat.empty());
        auto v3=view_for(s,3); check("players: others see no trade", read_view(g,v3)&&g.trades.empty()&&std::none_of(g.chat.begin(),g.chat.end(),[](auto&l){return l.text=="psst";}));
        for(size_t k=0;k<v.size();++k){auto cut=v;cut.resize(k);SocialState x;if(read_view(x,cut)){check("players: cut view",false);break;}}
        check("players: agree", social_do(w,s,1,"trade_agree","")&&inventory_count(w.get<Inventory>(b),"g10_gem")==0&&social_do(w,s,2,"trade_money","200")&&!trade_of(s,1)->side[0].agreed);
        social_do(w,s,1,"trade_agree",""); social_do(w,s,2,"trade_agree","");
        check("players: done", !trade_of(s,1)&&inventory_count(w.get<Inventory>(b),"g10_gem")==5&&wallet_balance(w,a)==200&&wallet_balance(w,b)==300);
        for(auto&d:parse_boards_text("board g10_lap\n best lowest\n shows time\n keep 3\n lap yard\nend\n")) board_registry().push_back(d);
        GameplayEvent ev; ev.name="race.lap"; ev.instigator=a; ev.param="yard"; ev.value=61.5f; boards_hear(s,ev); ev.value=70; boards_hear(s,ev);
        submit_score(s,"g10_lap","B",50); submit_score(s,"g10_lap","C",80); check("players: board", submit_score(s,"g10_lap","D",90)==0&&submit_score(s,"g10_lap","E",10)==1&&scores_of(s,"g10_lap")->scores.size()==3&&scores_of(s,"g10_lap")->scores[2].name=="Mia"&&shown_score(find_board("g10_lap"),61.5f)=="1:01.500");
        SocialState r; read_boards_text(r,boards_text(s)); check("players: file", scores_of(r,"g10_lap")&&scores_of(r,"g10_lap")->scores.size()==3&&scores_of(r,"g10_lap")->scores[0].value==10);
        here.erase(here.begin()); tick(); check("players: gone", !party_of(s,2)&&party_tag(w,b).empty()&&s.players.size()==2);
    }();

    // G12: shooter — hitscan + projectiles resolved through G0/G2, ammo, reload.
    {
        ecs::WeaponDef rifle; rifle.id = "g12_rifle"; rifle.name = "Rifle"; rifle.damage = 25.0f;
        rifle.damage_type = "kinetic"; rifle.rpm = 600.0f; rifle.mag_size = 5; rifle.spread_deg = 0.0f; rifle.range = 100.0f;
        ecs::register_weapon(rifle);
        ecs::WeaponDef rocket; rocket.id = "g12_rocket"; rocket.name = "Launcher"; rocket.damage = 60.0f;
        rocket.damage_type = "explosive"; rocket.rpm = 60.0f; rocket.mag_size = 1; rocket.projectile_speed = 20.0f; rocket.range = 100.0f;
        ecs::register_weapon(rocket);

        ecs::World w; ecs::GameplayEventBus bus;
        const ecs::Entity shooter = w.create();
        w.add<ecs::Transform>(shooter, ecs::Transform{});                 // at origin
        const ecs::Entity target = w.create();
        ecs::Transform tt; tt.position = glm::vec3(0.0f, 0.0f, 10.0f);     // 10m down +Z
        w.add<ecs::Transform>(target, tt);
        w.add<ecs::CombatActor>(target, ecs::CombatActor{});              // hurtbox at (0,1,10) r=0.6
        w.add<ecs::AttributeSet>(target, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(target).define("Health", 100, 0, 100);

        ecs::WeaponState ws; ws.weapon_id = "g12_rifle"; ws.ammo_in_mag = 5; ws.reserve = 10;
        w.add<ecs::WeaponState>(shooter, ws);
        const glm::vec3 origin(0, 1, 0), aim(0, 0, 1);

        int hits = 0;
        bus.subscribe("weapon.hit", [&](const ecs::GameplayEvent&) { ++hits; });
        auto& live = w.get<ecs::WeaponState>(shooter);
        check("hitscan shot hits the target + damages via G0 (100 -> 75) + spends ammo",
              ecs::fire_weapon(w, shooter, origin, aim, live, &bus) && (bus.flush(), true) &&
              w.get<ecs::AttributeSet>(target).get("Health") == 75.0f && hits == 1 && live.ammo_in_mag == 4);
        check("cannot fire again while on cooldown", !ecs::fire_weapon(w, shooter, origin, aim, live, &bus));
        ecs::tick_weapons(w, 0.2f);   // 600 rpm -> 0.1s cooldown, cleared
        check("fires again after the cooldown elapses", ecs::fire_weapon(w, shooter, origin, aim, live, &bus));

        // empty the mag, then reload from reserve
        live.ammo_in_mag = 0;
        check("cannot fire on an empty magazine", !ecs::fire_weapon(w, shooter, origin, aim, live, &bus));
        ecs::reload_weapon(live);
        check("reload starts", live.reloading > 0.0f);
        ecs::tick_weapons(w, rifle.reload_time + 0.1f);
        check("reload refills the magazine from reserve (mag 5, reserve 5)",
              live.ammo_in_mag == 5 && live.reserve == 5);

        // projectile weapon: spawns a projectile that travels + hits
        w.get<ecs::AttributeSet>(target).set("Health", 100.0f);
        ecs::WeaponState pw; pw.weapon_id = "g12_rocket"; pw.ammo_in_mag = 1;
        const ecs::Entity gunner = w.create();
        w.add<ecs::Transform>(gunner, ecs::Transform{});
        w.add<ecs::WeaponState>(gunner, pw);
        auto& plive = w.get<ecs::WeaponState>(gunner);
        ecs::fire_weapon(w, gunner, origin, aim, plive, &bus);
        check("projectile weapon spawns a projectile", w.count<ecs::Projectile>() == 1);
        ecs::tick_projectiles(w, 0.5f, &bus);   // 20 m/s * 0.5 = 10 m -> reaches the target
        check("projectile travels + hits + applies damage + despawns (100 -> 40)",
              w.get<ecs::AttributeSet>(target).get("Health") == 40.0f && w.count<ecs::Projectile>() == 0);

        // authorable + serialize
        ecs::register_weapon_components();
        const ecs::AuthorableComponent* wc = ecs::find_authorable("Weapon");
        check("Weapon is authorable", wc && wc->serialize && wc->deserialize);
        if (wc) {
            ecs::WeaponState src; src.weapon_id = "g12_rifle"; src.ammo_in_mag = 3; src.reserve = 7;
            const auto b = ecs::serialize_authorable(*wc, &src);
            ecs::WeaponState dst; ecs::deserialize_authorable(*wc, &dst, b.data(), b.size());
            check("Weapon serialize round-trips",
                  dst.weapon_id == "g12_rifle" && dst.ammo_in_mag == 3 && dst.reserve == 7);
        }
    }

    // ---- C3: guns that feel like guns ----
    {
        const char* data =
            "weapon c3_ar\n  name Test Rifle\n  fire auto\n  damage 10 kinetic\n  rpm 600\n  magazine 30\n"
            "  spread 0.5\n  bloom 0.4 3 6\n  recoil 1.0 0.5\n  aim 0.7 0.25 0.2\n  range 100\n  tracer 3\n  impact 0.1\n  flash\nend\n"
            "item c3_ammo\n  name Rounds\n  max_stack 99\nend\n"
            "weapon c3_burst\n  fire burst\n  burst 3\n  rpm 900\n  magazine 7\nend\n";
        const int n = ecs::register_items_text(data);
        const ecs::WeaponDef* ar = ecs::find_weapon("c3_ar");
        check("a .items file registers weapons beside items (3 definitions)", n == 3 && ar && ecs::find_item("c3_ammo"));
        check("every weapon field is read from the file",
              ar && ar->name == "Test Rifle" && ar->fire_mode == ecs::FireMode::Auto && ar->damage == 10.0f && ar->mag_size == 30 &&
                  ar->spread_deg == 0.5f && ar->spread_bloom == 0.4f && ar->spread_max == 3.0f && ar->bloom_recovery == 6.0f &&
                  ar->recoil_pitch == 1.0f && ar->recoil_yaw == 0.5f && ar->ads_fov_scale == 0.7f && ar->ads_spread == 0.25f &&
                  ar->ads_time == 0.2f && ar->tracer_every == 3 && ar->impact_size == 0.1f && ar->muzzle_flash);
        check("an item block after a weapon block is still an item, not swallowed", ecs::find_item("c3_ammo") != nullptr);

        ecs::World w;
        ecs::GameplayEventBus bus;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        ecs::WeaponState ws; ws.weapon_id = "c3_ar"; ws.ammo_in_mag = 30;
        w.add<ecs::WeaponState>(me, ws);
        auto& s = w.get<ecs::WeaponState>(me);
        const glm::vec3 o(0, 1, 0), fwd(0, 0, 1);

        // Spread blooms with each shot, up to its maximum, and settles back.
        const float rest = ecs::current_spread(*ar, s);
        for (int i = 0; i < 20; ++i) { ecs::fire_weapon(w, me, o, fwd, s, &bus, 10 + i); s.cooldown = 0.0f; }
        const float hot = ecs::current_spread(*ar, s);
        ecs::tick_weapons(w, 1.0f);
        check("spread blooms while firing (0.5 -> 3.0 degrees, no further) and settles back",
              rest == 0.5f && std::fabs(hot - 3.0f) < 1e-4f && ecs::current_spread(*ar, s) == 0.5f);

        // Recoil goes to the view, once.
        float kp = 0, ky = 0;
        ecs::take_recoil(s, kp, ky);
        float kp2 = 0, ky2 = 0;
        ecs::take_recoil(s, kp2, ky2);
        check("twenty rounds kick the view up 20 degrees, with some sideways, and taking it clears it",
              std::fabs(kp - 20.0f) < 1e-3f && std::fabs(ky) > 1e-4f && std::fabs(ky) < 10.0f && kp2 == 0.0f && ky2 == 0.0f);

        // Aiming down the sights narrows the spread and takes time.
        s.aiming = true;
        ecs::tick_weapons(w, 0.1f);
        const float half = s.aim;
        ecs::tick_weapons(w, 0.2f);
        check("raising the sights takes the aim time, and narrows the spread to a quarter",
              std::fabs(half - 0.5f) < 1e-4f && s.aim == 1.0f && std::fabs(ecs::current_spread(*ar, s) - 0.125f) < 1e-5f);
        s.reloading = 1.0f;
        ecs::tick_weapons(w, 0.25f);
        check("the sights come down to reload", s.aim == 0.0f);
        s.reloading = 0.0f; s.aiming = false;

        // A wall stops a hitscan round before the target behind it.
        const ecs::Entity target = w.create();
        ecs::Transform tt; tt.position = glm::vec3(0, 0, 20);
        w.add<ecs::Transform>(target, tt);
        w.add<ecs::CombatActor>(target, ecs::CombatActor{});
        w.add<ecs::AttributeSet>(target, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(target).define("Health", 100, 0, 100);
        const ecs::WorldRayFn wall = [](const glm::vec3& ro, const glm::vec3& d, float max_t, float& tt2, glm::vec3& nrm) {
            if (d.z <= 0.0f) return false;
            tt2 = (10.0f - ro.z) / d.z;   // a wall across z = 10
            nrm = glm::vec3(0, 0, -1);
            return tt2 >= 0.0f && tt2 <= max_t;
        };
        std::vector<ecs::ShotTrace> shots;
        s.bloom = 0.0f; s.cooldown = 0.0f;
        ecs::fire_weapon(w, me, o, fwd, s, &bus, 99, &wall, &shots);
        check("a wall stops the round: no damage behind it, the shot ends on the wall with the wall's normal",
              shots.size() == 1 && shots[0].hit == ecs::ShotTrace::Hit::World && std::fabs(shots[0].end.z - 10.0f) < 0.05f &&
                  shots[0].normal.z == -1.0f && w.get<ecs::AttributeSet>(target).get("Health") == 100.0f);
        shots.clear(); s.cooldown = 0.0f;
        ecs::fire_weapon(w, me, o, fwd, s, &bus, 99, nullptr, &shots);
        check("without the wall the same round hits the target and says so",
              shots.size() == 1 && shots[0].hit == ecs::ShotTrace::Hit::Actor && shots[0].target == target &&
                  w.get<ecs::AttributeSet>(target).get("Health") == 90.0f);

        // A tracer every third round.
        int tracers = 0;
        for (int i = 0; i < 9; ++i) {
            shots.clear(); s.cooldown = 0.0f;
            ecs::fire_weapon(w, me, o, glm::vec3(0, 1, 0), s, &bus, 200 + i, nullptr, &shots);
            tracers += !shots.empty() && shots[0].tracer ? 1 : 0;
        }
        check("every third round is a tracer", tracers == 3);

        // Trigger modes.
        ecs::WeaponState b; b.weapon_id = "c3_burst"; b.ammo_in_mag = 7;
        int fired = 0;
        fired += ecs::trigger_weapon(w, me, o, fwd, b, true, true);   // press: a burst starts
        for (int f = 0; f < 20; ++f) { ecs::tick_weapons(w, 0.0f); b.cooldown = 0.0f; fired += ecs::trigger_weapon(w, me, o, fwd, b, false, false); }
        check("one press of a burst weapon fires exactly its burst, even with the button let go", fired == 3 && b.ammo_in_mag == 4);
        ecs::WeaponState semi; semi.weapon_id = "g12_rifle"; semi.ammo_in_mag = 5;
        int sf = ecs::trigger_weapon(w, me, o, fwd, semi, true, true);
        semi.cooldown = 0.0f;
        sf += ecs::trigger_weapon(w, me, o, fwd, semi, false, true);   // held, no new press
        check("a semi-automatic fires once per press, not while held", sf == 1);
        s.ammo_in_mag = 30;   // the earlier checks emptied it
        int af = 0;
        for (int f = 0; f < 5; ++f) { s.cooldown = 0.0f; af += ecs::trigger_weapon(w, me, o, glm::vec3(0, 1, 0), s, false, true); }
        check("an automatic keeps firing while held", af == 5);

        // Ammunition carried as an item: a reload takes rounds out of the inventory.
        ecs::register_items_text("item c3_rounds\n  max_stack 999\nend\nweapon c3_pistol\n  magazine 8\n  reload 0.5\n  ammo c3_rounds\nend\n");
        ecs::Inventory inv;
        ecs::ItemInstance rounds; rounds.def_id = "c3_rounds"; rounds.quantity = 20;
        ecs::inventory_add(inv, rounds);
        ecs::WeaponState p; p.weapon_id = "c3_pistol"; p.ammo_in_mag = 0;
        w.add<ecs::WeaponState>(me, p);
        auto& pl = w.get<ecs::WeaponState>(me);
        ecs::sync_ammo_with_inventory(pl, inv);
        const bool reads = pl.reserve == 20;
        ecs::reload_weapon(pl);
        ecs::tick_weapons(w, 0.6f);
        ecs::sync_ammo_with_inventory(pl, inv);
        check("ammunition is an inventory item: the reserve is what is carried, and a reload takes from it",
              reads && pl.ammo_in_mag == 8 && pl.reserve == 12 && ecs::inventory_count(inv, "c3_rounds") == 12);
        ecs::inventory_add(inv, rounds);
        ecs::sync_ammo_with_inventory(pl, inv);
        check("rounds picked up count at once", pl.reserve == 32);

        // The Items editor: a .items file as a document, written back.
        {
            const std::string src = std::string("# My items\n# for the test\n\n") + ecs::item_file_template() +
                "\nweapon shotgun\n  fire semi\n  damage 9 pellet\n  rpm 70\n  magazine 6\n  pellets 8\n  reload 0.55\n"
                "  spread 6.5\n  tracer 1 0.2 0.9 1\n  projectile 120\n  ammo shells\nend\n";
            const ecs::ItemsDoc d1 = ecs::parse_items_doc(src);
            const std::string t1 = ecs::items_doc_to_text(d1);
            const ecs::ItemsDoc d2 = ecs::parse_items_doc(t1);
            const std::string t2 = ecs::items_doc_to_text(d2);
            check("items doc: blocks in file order, comments above them kept",
                  d1.entries.size() == 5 && d1.entries[0].is("item") && d1.entries[1].is("weapon") &&
                  d1.entries[2].is("ability") && d1.entries[3].id() == "my_sword" && d1.entries[4].id() == "shotgun" &&
                  d1.entries[0].gap == "# My items\n# for the test\n\n# Item definitions (.items). One 'item <id>' block per item; the editor\n"
                               "# loads every .items file under the project at startup / on reload.\n\n");
            check("items doc: written back and read again is the same file", t1 == src && t2 == src);
            const auto& r = d2.entries[1].as<ecs::WeaponDef>();
            const auto& sg = d2.entries[4].as<ecs::WeaponDef>();
            const auto& sw = d2.entries[3].as<ecs::ItemDef>();
            const auto& po = d2.entries[0].as<ecs::ItemDef>();
            check("items doc: every weapon setting survives",
                  r.fire_mode == ecs::FireMode::Auto && r.damage == 20.0f && r.rpm == 600.0f && r.mag_size == 30 &&
                  r.spread_deg == 0.6f && r.spread_bloom == 0.35f && r.spread_max == 5.0f && r.recoil_pitch == 0.8f &&
                  r.recoil_yaw == 0.4f && r.ads_fov_scale == 0.75f && r.ads_spread == 0.3f && r.tracer_every == 3 &&
                  r.impact_size == 0.12f && r.muzzle_flash &&
                  sg.pellets == 8 && sg.reload_time == 0.55f && sg.damage_type == "pellet" && sg.projectile_speed == 120.0f &&
                  sg.tracer_color == glm::vec3(0.2f, 0.9f, 1.0f) && sg.ammo_item == "shells" && sg.name == "shotgun");
            check("items doc: every item setting survives",
                  po.kind == ecs::ItemKind::Consumable && po.max_stack == 10 && po.weight == 0.1f && po.on_use.size() == 1 &&
                  po.on_use[0].modifiers[0].attribute == "Health" && po.on_use[0].modifiers[0].magnitude == 25.0f &&
                  sw.kind == ecs::ItemKind::Weapon && sw.equip_slot == "weapon" && sw.modifiers.size() == 1 &&
                  sw.affix_pool.size() == 1 && sw.affix_pool[0].name == "of Power" && sw.affix_pool[0].max_roll == 4.0f);
        }
    }

    // G13: vehicles & racing — arcade drive model + checkpoints/laps/ranking.
    {
        ecs::VehicleDef car; car.id = "g13_car"; car.name = "Car"; car.max_speed = 40.0f; car.accel = 20.0f;
        car.turn_rate = 90.0f; car.drag = 5.0f; car.boost_mult = 1.5f; car.boost_accel = 30.0f;
        ecs::register_vehicle(car);

        ecs::World w; ecs::GameplayEventBus bus;
        const ecs::Entity v = w.create();
        w.add<ecs::Transform>(v, ecs::Transform{});
        w.add<ecs::Vehicle>(v, ecs::Vehicle{"g13_car", 0, 0, 100, 100});
        auto& veh = w.get<ecs::Vehicle>(v);

        // accelerate straight (+Z at heading 0)
        for (int i = 0; i < 60; ++i) ecs::drive_vehicle(w, v, {1.0f, 0.0f, false, false}, 1.0f / 60.0f);
        check("throttle accelerates + moves the vehicle forward (+Z)",
              veh.speed > 15.0f && w.get<ecs::Transform>(v).position.z > 5.0f &&
              std::abs(w.get<ecs::Transform>(v).position.x) < 0.01f);
        const float cruise = veh.speed;

        // boost goes faster + drains the nitro
        ecs::drive_vehicle(w, v, {1.0f, 0.0f, false, true}, 0.1f);
        check("boost accelerates harder + consumes nitro", veh.speed > cruise && veh.boost < 100.0f);

        // steering turns the heading (only while moving)
        const float h0 = veh.heading;
        ecs::drive_vehicle(w, v, {1.0f, 1.0f, false, false}, 0.2f);
        check("steering changes heading while moving", veh.heading != h0);

        // braking sheds speed
        const float pre_brake = veh.speed;
        ecs::drive_vehicle(w, v, {0.0f, 0.0f, true, false}, 0.5f);
        check("braking reduces speed", veh.speed < pre_brake);

        // a parked vehicle can't steer
        ecs::Vehicle parked{"g13_car", 0, 0, 100, 100};
        const ecs::Entity pk = w.create();
        w.add<ecs::Transform>(pk, ecs::Transform{});
        w.add<ecs::Vehicle>(pk, parked);
        ecs::drive_vehicle(w, pk, {0.0f, 1.0f, false, false}, 0.5f);
        check("a stationary vehicle does not turn", w.get<ecs::Vehicle>(pk).heading == 0.0f);

        // racing: two gates, two laps; who drives through the first one begins
        ecs::RaceTrack trk; trk.id = "g13_track"; trk.laps = 2;
        ecs::register_track(trk);
        const auto stand = [&](ecs::Entity x, float z) {
            ecs::LocalToWorld at; at.value = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, z));
            if (w.has<ecs::LocalToWorld>(x)) w.get<ecs::LocalToWorld>(x) = at; else w.add<ecs::LocalToWorld>(x, at);
        };
        for (int n = 1; n <= 2; ++n) {
            const ecs::Entity gate = w.create();
            stand(gate, n == 1 ? 0.0f : 40.0f);
            w.add<ecs::RaceGate>(gate, ecs::RaceGate{"g13_track", n, 3.0f});
        }
        const ecs::Entity racer = w.create(), other = w.create(), car1 = w.create(), car2 = w.create();
        for (const auto x : {racer, other}) stand(x, -100.0f);
        for (const auto x : {car1, car2}) { stand(x, -20.0f); w.add<ecs::Vehicle>(x, ecs::Vehicle{"g13_car"}); }
        check("a vehicle has one driver", ecs::enter_vehicle(w, racer, car1, &bus) && !ecs::enter_vehicle(w, other, car1, &bus) && ecs::enter_vehicle(w, other, car2, &bus) &&
              ecs::vehicle_of(w, racer) == car1 && ecs::vehicle_of(w, other) == car2);
        int laps = 0; bool finished = false;
        bus.subscribe("race.lap", [&](const ecs::GameplayEvent&) { ++laps; });
        bus.subscribe("race.finish", [&](const ecs::GameplayEvent&) { finished = true; });
        const auto drive = [&](ecs::Entity x, float z) { stand(x, z); ecs::tick_race(w, 0.1f, &bus); bus.flush(); };
        drive(car1, -20.0f);
        check("no race before the first gate", !w.has<ecs::RaceProgress>(racer));
        drive(car1, 0.0f); drive(car2, 0.0f);
        check("driving through gate 1 begins the race", w.has<ecs::RaceProgress>(racer) && ecs::racing(w.get<ecs::RaceProgress>(racer)) && w.get<ecs::RaceProgress>(racer).next_checkpoint == 1);
        drive(car1, 20.0f); drive(car1, 40.0f);
        check("the next gate is the first again", w.get<ecs::RaceProgress>(racer).next_checkpoint == 0 && laps == 0);
        const std::vector<ecs::Entity> field = ecs::racers_of(w, "g13_track");
        check("race_rank orders by progress", field.size() == 2 && ecs::race_rank(w, racer, field) == 1 && ecs::race_rank(w, other, field) == 2);
        drive(car1, 0.0f); drive(car1, 20.0f); drive(car1, 40.0f); drive(car1, 0.0f);
        const auto& done = w.get<ecs::RaceProgress>(racer);
        check("two laps, and the race is over", laps == 2 && finished && done.finished && done.best_lap > 0.0f && done.records.size() == 1 && done.records[0].whole > done.records[0].lap);
        drive(car1, 0.0f);
        check("standing in the finish begins no new race", w.get<ecs::RaceProgress>(racer).finished);
        drive(car1, 20.0f); drive(car1, 0.0f);
        check("coming back does, and the records stay", ecs::racing(w.get<ecs::RaceProgress>(racer)) && w.get<ecs::RaceProgress>(racer).records.size() == 1);
        ecs::leave_vehicle(w, racer, &bus);
        check("and the vehicle is free again", ecs::enter_vehicle(w, other, car1, &bus) && w.get<ecs::Vehicle>(car2).driver == ecs::null_entity);

        // authorable serialize
        ecs::register_vehicle_components();
        const ecs::AuthorableComponent* vc = ecs::find_authorable("Vehicle");
        check("Vehicle is authorable", vc && vc->serialize);
        if (vc) {
            ecs::Vehicle src{"g13_car", 10, 1.5f, 40, 80};
            const auto b = ecs::serialize_authorable(*vc, &src);
            ecs::Vehicle dst; ecs::deserialize_authorable(*vc, &dst, b.data(), b.size());
            check("Vehicle serialize round-trips (id + max_boost, runtime reset)",
                  dst.vehicle_id == "g13_car" && dst.max_boost == 80.0f && dst.speed == 0.0f && dst.boost == 80.0f);
        }
    }

    // G14: building & automation — extractor -> conveyor -> machine, power-gated.
    {
        ecs::register_item(ecs::ItemDef{"g14_ore", "Ore", ecs::ItemKind::Material, 0, 999, 0.0f, 0.0f, "", {}, {}, {}, {}, ""});
        ecs::register_item(ecs::ItemDef{"g14_ingot", "Ingot", ecs::ItemKind::Material, 0, 999, 0.0f, 0.0f, "", {}, {}, {}, {}, ""});
        ecs::register_item(ecs::ItemDef{"g14_plate", "Plate", ecs::ItemKind::Material, 0, 999, 0.0f, 0.0f, "", {}, {}, {}, {}, ""});
        ecs::register_recipe({"g14_smelt", "Smelt", {{"g14_ore", 1}}, {{"g14_ingot", 1}}, "machine", "", "", 2.0f});
        for (const auto& d : ecs::parse_buildings_text("building g14_smelter\n name Smelter\n prefab assets/prefabs/smelter.prefab\n costs g14_plate 3\n gives_back 0.7\n grid 2\nend\n"))
            ecs::register_buildable(d);

        ecs::World w; ecs::GameplayEventBus bus;

        // extractor mines ore into its own buffer
        const ecs::Entity miner = w.create();
        w.add<ecs::Inventory>(miner, ecs::Inventory{});
        w.add<ecs::Extractor>(miner, ecs::Extractor{"g14_ore", 2.0f, 0.0f});
        ecs::tick_factory(w, 1.0f, &bus);
        check("extractor mines items into its buffer (2 ore/s)",
              ecs::inventory_count(w.get<ecs::Inventory>(miner), "g14_ore") == 2);

        // conveyor moves ore from the miner to a smelter
        const ecs::Entity smelter = w.create();
        w.add<ecs::Inventory>(smelter, ecs::Inventory{});
        w.add<ecs::Machine>(smelter, ecs::Machine{"g14_smelt", 0.0f, false, 10});
        const ecs::Entity belt = w.create();
        w.add<ecs::Conveyor>(belt, ecs::Conveyor{static_cast<uint32_t>(miner), static_cast<uint32_t>(smelter), "g14_ore", 5.0f, 0.0f});
        ecs::tick_factory(w, 1.0f, &bus);   // miner +2 (now 4 total mined, 2 moved), belt moves 2 available
        check("conveyor moves items between building buffers",
              ecs::inventory_count(w.get<ecs::Inventory>(smelter), "g14_ore") >= 1);

        // machine won't run without power
        ecs::tick_factory(w, 3.0f, &bus);
        check("machine idle while unpowered (power < 0)", !ecs::factory_powered(w) &&
              ecs::inventory_count(w.get<ecs::Inventory>(smelter), "g14_ingot") == 0);

        // add a generator -> powered -> machine smelts ore into ingots
        const ecs::Entity gen = w.create();
        w.add<ecs::Generator>(gen, ecs::Generator{20});
        check("adding a generator powers the factory", ecs::factory_powered(w));
        ecs::tick_factory(w, 2.5f, &bus);   // consumes 1 ore, 2s recipe -> 1 ingot
        check("powered machine consumes inputs + produces outputs",
              ecs::inventory_count(w.get<ecs::Inventory>(smelter), "g14_ingot") >= 1);

        // build cost: place a smelter from the builder's inventory
        const ecs::Entity builder = w.create();
        w.add<ecs::Inventory>(builder, ecs::Inventory{});
        ecs::inventory_add(w.get<ecs::Inventory>(builder), ecs::ItemInstance{"g14_plate", 5, 0, {}});
        check("can build when the cost is affordable (5 plates >= 3)", ecs::can_build(w, builder, "g14_smelter"));
        check("a building is paid for from the bag", ecs::pay_for_building(w, builder, "g14_smelter") &&
              ecs::inventory_count(w.get<ecs::Inventory>(builder), "g14_plate") == 2);
        check("cannot build once resources run out, and nothing is taken", !ecs::pay_for_building(w, builder, "g14_smelter") &&
              ecs::inventory_count(w.get<ecs::Inventory>(builder), "g14_plate") == 2);
        const ecs::Entity placed = w.create();
        w.add<ecs::Building>(placed, ecs::Building{"g14_smelter"});
        w.add<ecs::Inventory>(placed, ecs::Inventory{});
        ecs::inventory_add(w.get<ecs::Inventory>(placed), ecs::ItemInstance{"g14_ore", 7, 0, {}});
        const auto left = ecs::take_down_building(w, builder, placed);
        check("taking it down gives back its share (2 of 3) and what lay in it", left.empty() &&
              ecs::inventory_count(w.get<ecs::Inventory>(builder), "g14_plate") == 4 && ecs::inventory_count(w.get<ecs::Inventory>(builder), "g14_ore") == 7);

        {
            ecs::World b;
            ecs::GameplayEventBus heard;
            int told = 0;
            const ecs::Entity who = b.create(), house = b.create();
            heard.subscribe("building.placed", [&](const ecs::GameplayEvent& ev) { told += ev.instigator == who && ev.target == house && ev.param == "g14_smelter" ? 1 : 100; });
            b.add<ecs::Building>(house, ecs::Building{"g14_smelter", who});
            for (int i = 0; i < 3; ++i) { ecs::tick_factory(b, 0.1f, &heard); heard.flush(); }
            check("what was built is told once, with who built it", told == 1);
        }

        // A line of things that find each other: miner, belt, belt, smelter, belt, chest.
        {
            ecs::World f;
            const auto stand = [&](float z) {
                const ecs::Entity e = f.create();
                ecs::LocalToWorld at; at.value = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, z));
                f.add<ecs::LocalToWorld>(e, at);
                return e;
            };
            f.add<ecs::Extractor>(stand(0), ecs::Extractor{"g14_ore", 2.0f, 0.0f});
            f.add<ecs::Conveyor>(stand(1), ecs::Conveyor{});
            f.add<ecs::Conveyor>(stand(2), ecs::Conveyor{});
            const ecs::Entity melts = stand(3), chest = stand(5);
            f.add<ecs::Machine>(melts, ecs::Machine{"g14_smelt", 0.0f, false, 10});
            f.add<ecs::Conveyor>(stand(4), ecs::Conveyor{});
            f.add<ecs::Storage>(chest, ecs::Storage{});
            f.add<ecs::Generator>(stand(20), ecs::Generator{20});
            for (int i = 0; i < 60 * 30; ++i) ecs::tick_factory(f, 1.0f / 60.0f);
            const int ingots = ecs::inventory_count(f.get<ecs::Inventory>(chest), "g14_ingot"), ore = ecs::inventory_count(f.get<ecs::Inventory>(chest), "g14_ore");
            check(("conveyors find what they join: in 30 s " + std::to_string(ingots) + " ingots and " + std::to_string(ore) + " ore in the chest").c_str(), ingots >= 11 && ingots <= 15 && ore == 0);
        }

        // authorable serialize
        ecs::register_building_components();
        const ecs::AuthorableComponent* mc = ecs::find_authorable("Machine");
        check("Machine is authorable", mc && mc->serialize);
        if (mc) {
            ecs::Machine src{"g14_smelt", 1.0f, true, 25};
            const auto b = ecs::serialize_authorable(*mc, &src);
            ecs::Machine dst; ecs::deserialize_authorable(*mc, &dst, b.data(), b.size());
            check("Machine serialize round-trips, with what it is at (its ore is used already)",
                  dst.recipe_id == "g14_smelt" && dst.power_use == 25 && dst.progress == 1.0f && dst.crafting);
        }
    }

    // G15: survival & horror — needs decay, sanity in dark/light/fear, flashlight.
    {
        ecs::World w; ecs::GameplayEventBus bus;

        // needs: hunger drains + fires a critical event at the threshold
        const ecs::Entity survivor = w.create();
        w.add<ecs::Transform>(survivor, ecs::Transform{});
        w.add<ecs::AttributeSet>(survivor, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(survivor).define("Hunger", 100, 0, 100);
        ecs::Needs needs; needs.needs.push_back({"Hunger", 10.0f, 15.0f, "hunger.critical", false});
        w.add<ecs::Needs>(survivor, needs);
        std::string crit;
        bus.subscribe("hunger.critical", [&](const ecs::GameplayEvent&) { crit = "fired"; });

        ecs::tick_survival(w, 5.0f, &bus);   // Hunger 100 -> 50
        check("needs decay over time (Hunger 100 -> 50)", w.get<ecs::AttributeSet>(survivor).get("Hunger") == 50.0f);
        ecs::tick_survival(w, 4.0f, &bus); bus.flush();   // -> 10, crosses critical 15
        check("need fires its critical event at the threshold",
              w.get<ecs::AttributeSet>(survivor).get("Hunger") == 10.0f && crit == "fired");
        // eat: restore hunger via an instant effect (as a food item would)
        ecs::apply_effect(w, survivor, ecs::make_instant("Eat", "Hunger", +60.0f));
        check("consuming food restores the need (10 -> 70)", w.get<ecs::AttributeSet>(survivor).get("Hunger") == 70.0f);

        // sanity: drains in darkness, regenerates in light
        w.add<ecs::Sanity>(survivor, ecs::Sanity{100, 100, 10.0f, 5.0f, false});
        ecs::tick_survival(w, 2.0f, &bus);   // no light -> dark drain 10/s * 2 = 20
        check("sanity drains in darkness (100 -> 80)", w.get<ecs::Sanity>(survivor).value == 80.0f);
        const ecs::Entity lamp = w.create();
        w.add<ecs::Transform>(lamp, ecs::Transform{});         // at origin, near the survivor
        w.add<ecs::LightSource>(lamp, ecs::LightSource{10.0f});
        ecs::tick_survival(w, 2.0f, &bus);   // in light -> regen 5/s * 2 = 10
        check("sanity regenerates in light (80 -> 90)", w.get<ecs::Sanity>(survivor).value == 90.0f);

        // fear source drains sanity even in light
        const ecs::Entity ghost = w.create();
        w.add<ecs::Transform>(ghost, ecs::Transform{});
        w.add<ecs::FearSource>(ghost, ecs::FearSource{10.0f, 30.0f});
        int low = 0;
        bus.subscribe("sanity.low", [&](const ecs::GameplayEvent&) { ++low; });
        ecs::tick_survival(w, 3.0f, &bus); bus.flush();   // fear 30/s * 3 = 90 -> below 20 -> sanity.low
        check("a fear source drains sanity + fires sanity.low",
              w.get<ecs::Sanity>(survivor).value == 0.0f && low == 1);

        // flashlight: on -> battery drains; provides its own light; toggle
        const ecs::Entity explorer = w.create();
        w.add<ecs::Transform>(explorer, ecs::Transform{glm::vec3(100, 0, 0)});   // far from any light
        w.add<ecs::Sanity>(explorer, ecs::Sanity{100, 100, 10.0f, 5.0f, false});
        w.add<ecs::Flashlight>(explorer, ecs::Flashlight{20.0f, 100.0f, 10.0f, true, 6.0f});
        ecs::tick_survival(w, 1.0f, &bus);   // flashlight on -> in own light -> regen; battery 20 -> 10
        check("flashlight lights the holder (sanity regens) + drains battery",
              w.get<ecs::Sanity>(explorer).value == 100.0f && w.get<ecs::Flashlight>(explorer).battery == 10.0f);
        ecs::tick_survival(w, 2.0f, &bus);   // battery hits 0 -> off -> now in the dark
        check("flashlight dies when the battery empties",
              w.get<ecs::Flashlight>(explorer).battery == 0.0f && !w.get<ecs::Flashlight>(explorer).on);
        check("toggle_flashlight refuses a dead battery", !ecs::toggle_flashlight(w, explorer));

        // authorable serialize
        ecs::register_survival_components();
        const ecs::AuthorableComponent* sc = ecs::find_authorable("Sanity");
        check("Sanity is authorable", sc && sc->serialize);
        if (sc) {
            ecs::Sanity src{60, 120, 8, 4, false};
            const auto b = ecs::serialize_authorable(*sc, &src);
            ecs::Sanity dst; ecs::deserialize_authorable(*sc, &dst, b.data(), b.size());
            check("Sanity serialize round-trips",
                  dst.value == 60.0f && dst.max == 120.0f && dst.dark_drain == 8.0f && dst.light_regen == 4.0f);
        }
    }

    // G16: stealth & detection — vision cones, awareness states, hearing.
    {
        ecs::World w; ecs::GameplayEventBus bus;
        // a guard at origin facing +Z (identity rotation)
        const ecs::Entity guard = w.create();
        w.add<ecs::Transform>(guard, ecs::Transform{});
        w.add<ecs::VisionCone>(guard, ecs::VisionCone{90.0f, 15.0f});
        w.add<ecs::Awareness>(guard, ecs::Awareness{0, ecs::Alertness::Unaware, 0xFFFFFFFFu, 1.0f, 0.5f});
        w.add<ecs::Hearing>(guard, ecs::Hearing{20.0f});

        // vision geometry
        check("target in front + in range is visible",
              ecs::can_see(glm::vec3(0), glm::vec3(0, 0, 1), 90.0f, 15.0f, glm::vec3(0, 0, 5)));
        check("target behind is not visible",
              !ecs::can_see(glm::vec3(0), glm::vec3(0, 0, 1), 90.0f, 15.0f, glm::vec3(0, 0, -5)));
        check("target beyond range is not visible",
              !ecs::can_see(glm::vec3(0), glm::vec3(0, 0, 1), 90.0f, 15.0f, glm::vec3(0, 0, 40)));

        // a normal-detectability intruder in the cone -> awareness rises to Alert
        const ecs::Entity intruder = w.create();
        w.add<ecs::Transform>(intruder, ecs::Transform{glm::vec3(0, 0, 4)});
        w.add<ecs::Stealth>(intruder, ecs::Stealth{1.0f});
        std::string ev;
        bus.subscribe("stealth.suspicious", [&](const ecs::GameplayEvent&) { ev = "suspicious"; });
        bus.subscribe("stealth.alert", [&](const ecs::GameplayEvent& e) { ev = "alert"; });

        ecs::tick_stealth(w, 0.2f, &bus); bus.flush();
        check("seeing an intruder raises awareness + targets them",
              w.get<ecs::Awareness>(guard).level > 0.0f && w.get<ecs::Awareness>(guard).target == static_cast<uint32_t>(intruder));
        for (int i = 0; i < 20; ++i) { ecs::tick_stealth(w, 0.2f, &bus); bus.flush(); }
        check("sustained sight escalates to ALERT (+ event)",
              w.get<ecs::Awareness>(guard).state == ecs::Alertness::Alert && ev == "alert");

        // intruder leaves the cone -> awareness decays back down
        w.get<ecs::Transform>(intruder).position = glm::vec3(0, 0, -10);   // behind the guard
        for (int i = 0; i < 20; ++i) ecs::tick_stealth(w, 0.2f, &bus);
        check("losing sight decays awareness back to unaware",
              w.get<ecs::Awareness>(guard).state == ecs::Alertness::Unaware);

        // a crouched (low-detectability) target raises awareness slower than a normal one
        auto rise_for = [&](float det) {
            ecs::World ww; const ecs::Entity g = ww.create();
            ww.add<ecs::Transform>(g, ecs::Transform{});
            ww.add<ecs::VisionCone>(g, ecs::VisionCone{90.0f, 15.0f});
            ww.add<ecs::Awareness>(g, ecs::Awareness{0, ecs::Alertness::Unaware, 0xFFFFFFFFu, 1.0f, 0.5f});
            const ecs::Entity tg = ww.create();
            ww.add<ecs::Transform>(tg, ecs::Transform{glm::vec3(0, 0, 4)});
            ww.add<ecs::Stealth>(tg, ecs::Stealth{det});
            ecs::tick_stealth(ww, 0.5f, nullptr);
            return ww.get<ecs::Awareness>(g).level;
        };
        check("lower detectability raises awareness more slowly", rise_for(0.25f) < rise_for(1.0f));

        // hearing: a noise near the guard bumps its awareness even if it can't see
        ecs::Awareness& ga = w.get<ecs::Awareness>(guard);
        ga.level = 0.0f; ga.state = ecs::Alertness::Unaware;
        int heard = 0;
        bus.subscribe("stealth.noise", [&](const ecs::GameplayEvent&) { ++heard; });
        ecs::emit_noise(w, glm::vec3(0, 0, 2), 25.0f, &bus);   // within the guard's hearing radius
        bus.flush();
        check("a nearby noise is heard + bumps awareness", heard == 1 && ga.level > 0.0f);
        ecs::emit_noise(w, glm::vec3(0, 0, 500), 25.0f, &bus);   // far away
        bus.flush();
        check("a distant noise is not heard", heard == 1);

        // authorable serialize
        ecs::register_stealth_components();
        const ecs::AuthorableComponent* vc = ecs::find_authorable("Vision Cone");
        check("Vision Cone is authorable", vc && vc->serialize);
        if (vc) {
            ecs::VisionCone src{110.0f, 22.0f};
            const auto b = ecs::serialize_authorable(*vc, &src);
            ecs::VisionCone dst; ecs::deserialize_authorable(*vc, &dst, b.data(), b.size());
            check("Vision Cone serialize round-trips", dst.fov_deg == 110.0f && dst.range == 22.0f);
        }
    }

    // Ability slots and known abilities, bonus stats (passives), movement
    // abilities, a skill's about and place in a drawn tree.
    {
        ecs::register_items_text(
            "ability s51_a\n  name A\n  cooldown 10\n  about Does A things, well.\nend\n"
            "ability s51_b\n  name B\n  cooldown 4\nend\n"
            "ability s51_c\n  name C\n  cooldown 6\n  move dash 12\nend\n"
            "ability s51_d\n  name D\n  move leap 9 7\nend\n"
            "ability s51_e\n  name E\n  target aimed\n  damage 20\n  move blink 10\nend\n"
            "ability s51_haste\n  name Haste\n  self MoveSpeed 40 5\nend\n"
            "skill s51_root\n  name Swift\n  tree s51\n  cost 0\n  grant MoveSpeed 15\n  grant CooldownReduction 20\n"
            "  about Faster, and abilities cool down sooner.\n  pos 2 0\nend\n"
            "skill s51_leaf\n  name Leaf\n  tree s51\n  cost 1\n  requires s51_root\nend\n");
        const ecs::AbilityDef* da = ecs::find_ability_def("s51_a");
        const ecs::AbilityDef* dc = ecs::find_ability_def("s51_c");
        const ecs::AbilityDef* dd = ecs::find_ability_def("s51_d");
        const ecs::AbilityDef* de = ecs::find_ability_def("s51_e");
        check("ability data: about (the rest of the line) and move blink / dash / leap",
              da && dc && dd && de && da->about == "Does A things, well." && dc->move == ecs::AbilityDef::Move::Dash &&
              dc->move_a == 12.0f && dd->move == ecs::AbilityDef::Move::Leap && dd->move_a == 9.0f && dd->move_b == 7.0f &&
              de->move == ecs::AbilityDef::Move::Blink && de->move_a == 10.0f);
        {
            // Written back from the Items editor: the same.
            const auto back = ecs::parse_abilities_text(ecs::ability_def_text(*dd) + ecs::ability_def_text(*da));
            check("ability data: about and move are written back by the Items editor",
                  back.size() == 2 && back[0].move == ecs::AbilityDef::Move::Leap && back[0].move_b == 7.0f &&
                  back[1].about == da->about);
        }
        const ecs::SkillTree st = ecs::skill_tree_named("s51");
        check("skill data: about and pos (its place in a drawn tree)",
              st.nodes.size() == 2 && st.nodes[0].about == "Faster, and abilities cool down sooner." && st.nodes[0].col == 2.0f &&
              st.nodes[0].row == 0.0f && st.nodes[1].col < 0.0f);
        {
            std::vector<uint8_t> buf;
            ecs::serialize_skill_tree(&st, buf);
            ecs::SkillTree back;
            ecs::deserialize_skill_tree(&back, buf.data(), buf.size());
            check("skill tree: saves each node's about and place",
                  back.nodes.size() == 2 && back.nodes[0].about == st.nodes[0].about && back.nodes[0].col == 2.0f &&
                  back.nodes[1].row < 0.0f && back.id == "s51");
        }

        // Three slots: abilities past them are known, to equip.
        ecs::World w;
        ecs::GameplayEventBus b51;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        w.add<ecs::AttributeSet>(me, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(me).define("Health", 50, 0, 100);
        ecs::AbilityBar start;
        start.max_slots = 3;
        w.add<ecs::AbilityBar>(me, start);
        for (const char* id : {"s51_a", "s51_b", "s51_c", "s51_d", "s51_e"}) ecs::give_ability(w, me, id);
        auto& bar = w.get<ecs::AbilityBar>(me);
        check("slots: 3 at most; the rest known, not on the bar",
              ecs::ability_slot_count(bar) == 3 && bar.slots.size() == 3 && bar.slots[2] == "s51_c" &&
              ecs::known_abilities(bar).size() == 5 && ecs::known_abilities(bar)[4] == "s51_e");
        bar.cooldown.assign(3, 0.0f);
        bar.cooldown[0] = 5.0f;   // A cooling down
        const bool in = ecs::equip_ability(w, me, "s51_e", 0);
        const bool rests = bar.slots[0] == "s51_e" && bar.cooldown[0] == 0.0f && bar.resting_cooldown.size() == 1;
        ecs::AbilityCastInput idle;
        ecs::step_ability_bar(w, me, bar, idle, nullptr, &b51, 1.0f);
        const bool back_in = ecs::equip_ability(w, me, "s51_a", 1);   // A back on: its cooldown ran on off the bar
        const bool kept = bar.slots[1] == "s51_a" && std::fabs(bar.cooldown[1] - 4.0f) < 1e-4f;
        const bool swap = ecs::equip_ability(w, me, "s51_e", 1) && bar.slots[0] == "s51_a" && bar.slots[1] == "s51_e" &&
                          std::fabs(bar.cooldown[0] - 4.0f) < 1e-4f;
        const bool refused = !ecs::equip_ability(w, me, "s51_haste", 0) && !ecs::equip_ability(w, me, "s51_b", 3);
        check("equip: into a slot; what it pushes out keeps cooling down; two on the bar change places; "
              "not unknown ones, not past the slots",
              in && rests && back_in && kept && swap && refused);
        {
            // Emptied: the slot is empty, what was in it known still, resting with its
            // cooldown (put back, it brings it); not past the slots.
            const size_t resting_before = bar.resting_cooldown.size();
            const bool cleared = ecs::clear_ability_slot(w, me, 0) && bar.slots[0].empty() && bar.cooldown[0] == 0.0f;
            const auto kn = ecs::known_abilities(bar);
            const bool still_known = std::find(kn.begin(), kn.end(), "s51_a") != kn.end() &&
                                     bar.resting_cooldown.size() == resting_before + 1;
            const bool back = ecs::equip_ability(w, me, "s51_a", 0) && std::fabs(bar.cooldown[0] - 4.0f) < 1e-4f;
            check("empty a slot: the ability off the bar, known still and cooling down; not past the slots",
                  cleared && still_known && back && !ecs::clear_ability_slot(w, me, 3));
        }
        {
            std::vector<uint8_t> buf;
            ecs::serialize_ability_bar(&bar, buf);
            ecs::AbilityBar back;
            ecs::deserialize_ability_bar(&back, buf.data(), buf.size());
            check("ability bar: saves its slot count and what it knows",
                  back.max_slots == 3 && back.slots == bar.slots && back.known == bar.known);
        }

        // Passives: a skill's grant adds a bonus stat the entity did not have.
        ecs::set_skill_tree(w, me, "s51");
        const bool learned = ecs::learn_skill(w, me, "s51_root");
        const auto* as = &w.get<ecs::AttributeSet>(me);
        check("bonus stats: a skill's grant adds them (MoveSpeed 15, CooldownReduction 20)",
              learned && ecs::bonus_stat(as, "MoveSpeed") == 15.0f && ecs::bonus_stat(as, "CooldownReduction") == 20.0f &&
              ecs::bonus_stat(as, "Damage") == 0.0f && ecs::bonus_stat(nullptr, "Damage") == 0.0f);
        // CooldownReduction: B's 4 s cooldown is 3.2 s.
        bar.slots[2] = "s51_b";
        bar.cooldown[2] = 0.0f;
        ecs::AbilityCastInput press;
        press.pressed = 2;
        ecs::step_ability_bar(w, me, bar, press, nullptr, &b51, 0.1f);
        check("CooldownReduction: 20% shorter cooldowns", std::fabs(bar.cooldown[2] - 3.2f) < 1e-4f);
        // A buff: Haste adds 40 MoveSpeed for 5 s, then it is gone again.
        ecs::AbilityFired hf = ecs::ability_detail::fire(w, me, *ecs::find_ability_def("s51_haste"), -1, idle, nullptr, &b51);
        const float hasted = ecs::bonus_stat(&w.get<ecs::AttributeSet>(me), "MoveSpeed");
        ecs::tick_effects(w, 5.5f);
        check("a buff on a bonus stat: MoveSpeed 15 -> 55 for its time, then 15",
              hf.move == ecs::AbilityDef::Move::None && hasted == 55.0f &&
              ecs::bonus_stat(&w.get<ecs::AttributeSet>(me), "MoveSpeed") == 15.0f);
        // HealthRegen: health a second, while alive.
        w.get<ecs::AttributeSet>(me).define("HealthRegen", 5, -1000, 1000);
        ecs::tick_regen(w, 2.0f);
        const bool regen = w.get<ecs::AttributeSet>(me).get("Health") == 60.0f;
        w.get<ecs::AttributeSet>(me).set("Health", 0.0f);
        ecs::tick_regen(w, 2.0f);
        check("HealthRegen: health a second while alive, not for the dead",
              regen && w.get<ecs::AttributeSet>(me).get("Health") == 0.0f);
        w.get<ecs::AttributeSet>(me).set("Health", 100.0f);

        // Damage: 50% more from an aimed ability; it hands out its move (a blink).
        const ecs::Entity foe = w.create();
        ecs::Transform ft; ft.position = glm::vec3(0.0f, 0.0f, -8.0f);
        w.add<ecs::Transform>(foe, ft);
        w.add<ecs::CombatActor>(foe, ecs::CombatActor{});
        w.add<ecs::AttributeSet>(foe, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(foe).define("Health", 100, 0, 100);
        w.get<ecs::AttributeSet>(me).define("Damage", 50, -1000, 1000);
        ecs::AbilityCastInput aim;
        aim.origin = glm::vec3(0.0f, ecs::CombatActor{}.hurt_height, 0.0f);
        aim.aim = glm::vec3(0.0f, 0.0f, -1.0f);
        const ecs::AbilityFired bf = ecs::ability_detail::fire(w, me, *de, -1, aim, nullptr, &b51);
        check("Damage: 50% more (20 -> 30); the blink handed out for the host",
              w.get<ecs::AttributeSet>(foe).get("Health") == 70.0f && bf.move == ecs::AbilityDef::Move::Blink &&
              bf.move_a == 10.0f);
        // ReloadSpeed: 100% faster, a 2 s reload in 1.
        ecs::WeaponDef gun;
        gun.id = "s51_gun"; gun.mag_size = 10; gun.reload_time = 2.0f;
        ecs::register_weapon(gun);
        ecs::WeaponState ws; ws.weapon_id = "s51_gun"; ws.ammo_in_mag = 0; ws.reserve = 30;
        w.add<ecs::WeaponState>(me, ws);
        w.get<ecs::AttributeSet>(me).define("ReloadSpeed", 100, -1000, 1000);
        ecs::reload_weapon(w.get<ecs::WeaponState>(me));
        ecs::tick_weapons(w, 1.05f);
        check("ReloadSpeed: 100% faster (a 2 s reload done in 1)", w.get<ecs::WeaponState>(me).ammo_in_mag == 10);
    }

    // A melee weapon (a sword): no rounds; one swing reaches those within its
    // reach in front, inside its arc -- not behind, not through a wall.
    {
        ecs::register_items_text("weapon s52_sword\n  name Sword\n  damage 40 physical\n  rpm 120\n  melee 2.5 100\n"
                                 "  hold melee\n  grip weapon_socket 0 0 0 90 0 180\n  model m/sword.glb\n"
                                 "  view 0.2 -0.2 0.3 -10 -20 25\nend\n");
        const ecs::WeaponDef* wd = ecs::find_weapon("s52_sword");
        check("weapon data: melee (reach, arc), hold, grip and view angles",
              wd && wd->melee && wd->mag_size == 0 && wd->melee_reach == 2.5f && wd->melee_arc == 100.0f && wd->hold == "melee" &&
              wd->grip_bone == "weapon_socket" && wd->grip_rot == glm::vec3(90, 0, 180) && wd->view_angles == glm::vec3(-10, -20, 25));
        if (wd) {
            const auto back = ecs::parse_weapons_text(ecs::weapon_def_text(*wd));
            check("weapon data: written back whole by the Items editor (model, view, grip, hold, melee)",
                  back.size() == 1 && back[0].melee && back[0].melee_reach == 2.5f && back[0].model == "m/sword.glb" &&
                  back[0].view_offset == wd->view_offset && back[0].view_angles == wd->view_angles && back[0].hold == "melee" &&
                  back[0].grip_rot == wd->grip_rot);
        }
        // 0.9.1: a blade fought with moves -- its moveset, its edge (hilt to tip), the view it asks for.
        ecs::register_items_text("weapon s91_blade\n  name Blade\n  damage 30\n  melee 2.4 110\n  moveset s91_moves\n"
                                 "  blade 0 0.12 0.02  0 0.82 0.178\n  camera orbit\nend\n");
        if (const ecs::WeaponDef* bd = ecs::find_weapon("s91_blade")) {
            const auto back = ecs::parse_weapons_text(ecs::weapon_def_text(*bd));
            check("weapon data: moveset, blade (hilt, tip) and camera read and written back",
                  bd->moveset == "s91_moves" && bd->blade_hilt == glm::vec3(0, 0.12f, 0.02f) && bd->blade_tip == glm::vec3(0, 0.82f, 0.178f) &&
                      bd->camera == "orbit" && back.size() == 1 && back[0].moveset == "s91_moves" && back[0].blade_hilt == bd->blade_hilt &&
                      back[0].blade_tip == bd->blade_tip && back[0].camera == "orbit");
        } else {
            check("weapon data: moveset, blade (hilt, tip) and camera read and written back", false);
        }
        ecs::World w;
        const ecs::Entity me = w.create();
        w.add<ecs::Transform>(me, ecs::Transform{});
        auto target = [&](glm::vec3 p) {
            const ecs::Entity e = w.create();
            ecs::Transform t; t.position = p;
            w.add<ecs::Transform>(e, t);
            w.add<ecs::CombatActor>(e, ecs::CombatActor{});
            w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
            w.get<ecs::AttributeSet>(e).define("Health", 100, 0, 100);
            return e;
        };
        const ecs::Entity ahead = target(glm::vec3(0, 0, -1.9f)), side = target(glm::vec3(-1.2f, 0, -1.3f)),
                          behind = target(glm::vec3(0, 0, 1.6f)), far_one = target(glm::vec3(0, 0, -5.0f));
        auto hp = [&](ecs::Entity e) { return w.get<ecs::AttributeSet>(e).get("Health"); };
        ecs::WeaponState ws; ws.weapon_id = "s52_sword";
        const glm::vec3 eye(0, ecs::CombatActor{}.hurt_height, 0), fwd(0, 0, -1);
        std::vector<ecs::ShotTrace> shots;
        const bool swung = ecs::fire_weapon(w, me, eye, fwd, ws, nullptr, 1, nullptr, &shots);
        check("melee: a swing with no rounds reaches those in front within reach and arc, not behind, not far",
              swung && hp(ahead) == 60.0f && hp(side) == 60.0f && hp(behind) == 100.0f && hp(far_one) == 100.0f && shots.size() == 2);
        check("melee: then a pause between swings (rpm)", !ecs::fire_weapon(w, me, eye, fwd, ws));
        ecs::reload_weapon(ws);
        check("melee: nothing to reload", ws.reloading == 0.0f);
        ws.cooldown = 0.0f;
        const ecs::WorldRayFn wall = [](const glm::vec3&, const glm::vec3&, float, float& t, glm::vec3& n) { t = 0.6f; n = glm::vec3(0, 0, 1); return true; };
        shots.clear();
        ecs::fire_weapon(w, me, eye, fwd, ws, nullptr, 1, &wall, &shots);
        check("melee: not through a wall (the blade meets it)", hp(ahead) == 60.0f && shots.size() == 1 &&
                                                                 shots[0].hit == ecs::ShotTrace::Hit::World);
        // A lunge (motion warping): the nearest one just out of reach, in front, standing, not behind a wall.
        {
            const ecs::WeaponDef* sword = ecs::find_weapon("s52_sword");
            ecs::World lw;
            const ecs::Entity lme = lw.create();
            lw.add<ecs::Transform>(lme, ecs::Transform{});
            auto put = [&](glm::vec3 p, float health) {
                const ecs::Entity e = lw.create();
                ecs::Transform t; t.position = p;
                lw.add<ecs::Transform>(e, t);
                lw.add<ecs::CombatActor>(e, ecs::CombatActor{});
                lw.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
                lw.get<ecs::AttributeSet>(e).define("Health", health, 0, 100);
                return e;
            };
            put(glm::vec3(0, 0, -5.4f), 100);        // out of reach and of the lunge
            put(glm::vec3(2.6f, 0, -2.6f), 100);     // 45 degrees off
            put(glm::vec3(0, 0, -3.4f), 0);          // dead
            glm::vec3 at(0.0f);
            float gap = 0.0f;
            check("lunge: none when no one is just out of reach (too far, too far round, dead)",
                  !ecs::melee_lunge_target(lw, lme, eye, fwd, *sword, nullptr, 1.8f, 30.0f, &at, &gap));
            put(glm::vec3(0.4f, 0, -3.6f), 100);     // just out of reach, a little to the side
            const bool found = ecs::melee_lunge_target(lw, lme, eye, fwd, *sword, nullptr, 1.8f, 30.0f, &at, &gap);
            check("lunge: onto the one just out of reach in front (its gap past the reach)",
                  found && std::abs(at.x - 0.4f) < 1e-3f && gap > sword->melee_reach && gap < sword->melee_reach + 1.8f);
            check("lunge: not through a wall", !ecs::melee_lunge_target(lw, lme, eye, fwd, *sword, &wall, 1.8f, 30.0f, &at, &gap));
            put(glm::vec3(0, 0, -1.5f), 100);
            ecs::melee_lunge_target(lw, lme, eye, fwd, *sword, nullptr, 1.8f, 30.0f, &at, &gap);
            check("lunge: one already in reach is no lunge target (the swing reaches it)", std::abs(at.z + 1.5f) > 0.5f);
        }
    }

    // 0.8.53: multipart boss damage, specializations and resource/cast correctness.
    {
        ecs::World w;
        auto me=w.create(), boss=w.create(), head=w.create(), body=w.create();
        w.add<ecs::AttributeSet>(me, ecs::AttributeSet{});
        auto& ma=w.get<ecs::AttributeSet>(me);
        ma.define("Health",100); ma.define("Mana",100); ma.define("ManaRegen",8,0,100);
        ma.define("Damage",10,0,1000); ma.define("WeaponDamage",40,0,1000); ma.define("AbilityDamage",20,0,1000);
        for (auto e : {boss,head,body}) {
            w.add<ecs::Transform>(e,ecs::Transform{}); w.add<ecs::CombatActor>(e,ecs::CombatActor{});
            w.add<ecs::AttributeSet>(e,ecs::AttributeSet{});w.get<ecs::AttributeSet>(e).define("Health",1000,0,1000);
        }
        w.get<ecs::AttributeSet>(boss).define("resist.kinetic",.5f,0,1);
        w.add<ecs::DamageReceiver>(head,ecs::DamageReceiver{boss,1.75f});w.add<ecs::DamageReceiver>(body,ecs::DamageReceiver{boss,1});
        auto hp=[&]{return w.get<ecs::AttributeSet>(boss).get("Health");};
        check("multipart: each pellet reaches the same health pool with one resistance pass",
              ecs::apply_damage(w,head,{20,"kinetic"})==17.5f && ecs::apply_damage(w,body,{20,"kinetic"})==10 && hp()==972.5f);
        ecs::AbilityDef area;area.id="multipart_test";area.targeting=ecs::AbilityTargeting::AreaAroundSelf;area.radius=4;area.damage=100;area.damage_type="kinetic";
        ecs::AbilityCastInput aim;
        const auto blast=ecs::ability_detail::fire(w,me,area,0,aim,nullptr,nullptr);
        check("multipart: area damage resolves one owner, with spell bonus and without point-hit weakspot multiplier",
              blast.targets==1 && std::abs(hp()-907.5f)<.01f);
        check("damage: negative and non-finite inputs cannot heal a target",ecs::apply_damage(w,boss,{-100,"kinetic"})==0 && hp()==907.5f);
        ecs::WeaponDef gun;gun.id="combat55_gun";gun.damage=20;gun.damage_type="kinetic";gun.mag_size=8;gun.projectile_speed=40;gun.range=100;
        ecs::register_weapon(gun);ecs::WeaponState ws;ws.weapon_id=gun.id;ws.ammo_in_mag=8;
        check("weapon: projectile uses generic and weapon-only bonuses",ecs::fire_weapon(w,me,{},glm::vec3(0,0,1),ws));
        float shot_damage=0;w.each<ecs::Projectile>([&](ecs::Entity,ecs::Projectile& p){shot_damage=p.damage;});
        check("weapon: projectile specialization is captured at launch",std::abs(shot_damage-30)<.01f);
        w.add<ecs::GameplayTags>(me,ecs::GameplayTags{});w.get<ecs::GameplayTags>(me).add("status.stunned");ws.cooldown=0;
        check("combat: stun prevents firing without spending ammunition",!ecs::fire_weapon(w,me,{},glm::vec3(0,0,1),ws)&&ws.ammo_in_mag==7);
        w.get<ecs::GameplayTags>(me).remove_exact("status.stunned");
        auto& mana=w.get<ecs::AttributeSet>(me);mana.set("Mana",20);ecs::tick_regen(w,2);
        check("resource: living caster regenerates Mana",mana.get("Mana")==36);
        mana.set("Health",0);ecs::tick_regen(w,2);
        check("resource: death stops passive Mana regeneration",mana.get("Mana")==36);
        check("combat: dead shooter cannot fire",!ecs::fire_weapon(w,me,{},glm::vec3(0,0,1),ws));mana.set("Health",100);
        auto buff=ecs::to_gameplay_effect({"Damage",30,5},"combat55_buff");
        ecs::apply_effect(w,me,buff);ecs::tick_effects(w,2);ecs::apply_effect(w,me,buff);
        check("ability: recasting a buff refreshes duration without stacking its bonus",mana.get("Damage")==40&&w.get<ecs::ActiveEffects>(me).effects.size()==1);
        ecs::tick_effects(w,5);check("ability: refreshed buff expires back to its original value",mana.get("Damage")==10);
        mana.define("MoveSpeed",990,-1000,1000);ecs::apply_effect(w,me,ecs::to_gameplay_effect({"MoveSpeed",40,1},"combat55_clamp"));ecs::tick_effects(w,1);
        check("effect: a clamped temporary bonus reverts its actual contribution",mana.get("MoveSpeed")==990);
        mana.set("Health",50);ecs::apply_effect(w,me,ecs::make_dot("combat55_period","Health",5,.5f,1));ecs::tick_effects(w,5);
        check("effect: long frame does not tick a periodic effect beyond its lifetime",mana.get("Health")==60);
        ecs::AbilityDef channel;channel.id="combat55_channel";channel.channel_time=3;channel.channel_period=.5f;channel.cooldown=10;channel.targeting=ecs::AbilityTargeting::Self;channel.cost_attribute="Mana";channel.cost=10;
        ecs::register_ability_def(channel);ecs::AbilityBar bar;bar.slots={channel.id};aim.pressed=0;aim.held=true;
        std::vector<ecs::AbilityFired> pulses;ecs::step_ability_bar(w,me,bar,aim,nullptr,nullptr,.01f,&pulses);
        check("channel: initial pulse pays resource exactly once",pulses.size()==1&&mana.get("Mana")==26);
        aim.pressed=-1;aim.held=false;ecs::step_ability_bar(w,me,bar,aim,nullptr,nullptr,.6f,&pulses);
        check("channel: released key emits no extra pulse and starts cooldown",pulses.size()==1&&bar.casting==-1&&bar.cooldown[0]==10);
        bar.cooldown[0]=0;aim.pressed=0;aim.held=true;ecs::step_ability_bar(w,me,bar,aim,nullptr,nullptr,.01f,&pulses);
        w.get<ecs::GameplayTags>(me).add("status.stunned");aim.pressed=-1;ecs::step_ability_bar(w,me,bar,aim,nullptr,nullptr,.6f,&pulses);
        check("channel: stun interrupts an active channel before another pulse",pulses.size()==2&&bar.casting==-1&&bar.cooldown[0]==10);
        w.destroy(boss);check("multipart: destroyed owners ignore late hits",ecs::apply_damage(w,head,{100,"kinetic"})==0);
    }
    // Resistance: a share of a damage type off; above 1 immune; below 0 a weakness.
    {
        ecs::World w;
        auto foe = [&](float resist) {
            const ecs::Entity e = w.create();
            w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
            w.get<ecs::AttributeSet>(e).define("Health", 100, 0, 100);
            w.get<ecs::AttributeSet>(e).define("resist.fire", resist, -10, 10);
            return e;
        };
        const ecs::Entity weak = foe(-0.5f), tough = foe(0.25f), immune = foe(1.5f);
        const float a = ecs::apply_damage(w, weak, ecs::DamageInfo{20.0f, "fire"});
        const float b = ecs::apply_damage(w, tough, ecs::DamageInfo{20.0f, "fire"});
        const float c = ecs::apply_damage(w, immune, ecs::DamageInfo{20.0f, "fire"});
        check("resistance: a share off (25% -> 15), immune above 1 (0), a weakness below 0 (-50% -> 30)",
              a == 30.0f && b == 15.0f && c == 0.0f);
    }

    // A player's profile (gameplay_profile.h): what is kept from one of a game's
    // modes to the next -- level, XP, points, skills, abilities, bag, gear, guns --
    // applied onto a player fresh from its scene, its bonuses rebuilt.
    {
        ecs::register_progression_components();
        ecs::register_skill_components();
        ecs::register_inventory_components();
        ecs::register_loadout_components();
        ecs::register_weapon_components();
        ecs::register_ability_cast_components();
        ecs::register_items_text("item pf_vest\n  name Vest\n  kind armor\n  slot chest\n  mod Health 30\nend\n"
                                 "item pf_potion\n  name Potion\n  max_stack 5\nend\n");
        auto make_player = [](ecs::World& w, float base_health) {
            const ecs::Entity e = w.create();
            w.add<ecs::Transform>(e, ecs::Transform{});
            w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
            w.get<ecs::AttributeSet>(e).define("Health", base_health, 0, base_health);
            ecs::Progression pr;
            pr.points_per_level = 2;
            pr.per_level_growth = {{"Health", 5.0f}};
            w.add<ecs::Progression>(e, pr);
            ecs::SkillTree tree;
            tree.nodes.push_back({"pf_tough", "Tough", 1, {}, {{"Health", 20.0f}}, {"skill.tough"}});
            w.add<ecs::SkillTree>(e, tree);
            w.add<ecs::UnlockedSkills>(e, ecs::UnlockedSkills{});
            w.add<ecs::Inventory>(e, ecs::Inventory{});
            w.add<ecs::Equipment>(e, ecs::Equipment{});
            return e;
        };
        ecs::World a;
        const ecs::Entity pa = make_player(a, 100.0f);
        const ecs::Progression& pr0 = a.get<ecs::Progression>(pa);
        ecs::grant_xp(a, pa, pr0.curve.threshold(2) + pr0.curve.threshold(3) + 12.0f);   // two levels and 12 XP
        ecs::unlock_skill(a, pa, "pf_tough");
        ecs::inventory_add(a.get<ecs::Inventory>(pa), ecs::ItemInstance{"pf_potion", 3, 4, {{"Strength", 7.5f, "Mighty"}, {"mod_a", 0.0f, "@socket"}}});
        ecs::equip_item(a, pa, ecs::ItemInstance{"pf_vest", 1, 0, {}});
        a.get<ecs::AttributeSet>(pa).find("Health")->current = 40.0f;   // hurt
        const float max_a = a.get<ecs::AttributeSet>(pa).find("Health")->max;
        check("profile: the player levelled twice, learned a skill, wears a vest (health 100 + 2x5 + 20 + 30 = 160)",
              a.get<ecs::Progression>(pa).level == 3 && std::abs(max_a - 160.0f) < 1e-3f);

        const ecs::Prefab saved = ecs::Prefab::from_text(ecs::capture_profile(a, pa).to_text());
        bool only_kept = !saved.components.empty();
        for (const auto& [name, bytes] : saved.components) {
            const auto& keep = ecs::profile_component_names();
            only_kept = only_kept && std::find(keep.begin(), keep.end(), name) != keep.end();
        }
        check("profile: it keeps its own components only (no transform, no attributes, no skill tree)", only_kept);

        ecs::World b;
        const ecs::Entity pb = make_player(b, 100.0f);
        ecs::apply_profile(b, pb, saved);
        const auto& prb = b.get<ecs::Progression>(pb);
        const auto* hb = b.get<ecs::AttributeSet>(pb).find("Health");
        check("profile: in the next mode -- level, XP and skill points as they were",
              prb.level == 3 && std::abs(prb.xp - 12.0f) < 1e-3f && prb.skill_points == a.get<ecs::Progression>(pa).skill_points);
        check("profile: its bonuses rebuilt (160) and at full health (not the 40 it was left at)",
              hb && std::abs(hb->max - 160.0f) < 1e-3f && std::abs(hb->current - 160.0f) < 1e-3f);
        const auto& unb = b.get<ecs::UnlockedSkills>(pb).unlocked;
        check("profile: the skill unlocked, its tag granted",
              unb.size() == 1 && unb[0] == "pf_tough" && b.has<ecs::GameplayTags>(pb) && b.get<ecs::GameplayTags>(pb).has("skill.tough"));
        const auto& eqb = b.get<ecs::Equipment>(pb);
        const auto& invb = b.get<ecs::Inventory>(pb);
        check("profile: the vest worn, the potions in the bag",
              eqb.slots.size() == 1 && eqb.slots[0].item.def_id == "pf_vest" && invb.items.size() == 1 &&
                  invb.items[0].def_id == "pf_potion" && invb.items[0].quantity == 3);
        check("profile: a bag item keeps its rolled rarity, stats and installed mods",
              invb.items.size() == 1 && invb.items[0].rarity == 4 && invb.items[0].affixes.size() == 2 &&
                  invb.items[0].affixes[0].attribute == "Strength" && std::abs(invb.items[0].affixes[0].amount - 7.5f) < 1e-4f &&
                  invb.items[0].affixes[0].name == "Mighty" && invb.items[0].affixes[1].name == "@socket" &&
                  invb.items[0].affixes[1].attribute == "mod_a");

        // The game rebalanced (base health 120 now): a saved player gets it too.
        ecs::World c;
        const ecs::Entity pc = make_player(c, 120.0f);
        ecs::apply_profile(c, pc, saved);
        check("profile: a change to the game's balance reaches a saved player (120 + 60 = 180)",
              std::abs(c.get<ecs::AttributeSet>(pc).find("Health")->max - 180.0f) < 1e-3f);
        // A skill the game no longer has is left out (not an error).
        ecs::World d;
        const ecs::Entity pd = make_player(d, 100.0f);
        d.get<ecs::SkillTree>(pd).nodes.clear();
        ecs::apply_profile(d, pd, saved);
        check("profile: a skill gone from the game's tree is dropped, the rest applied",
              d.get<ecs::UnlockedSkills>(pd).unlocked.empty() && d.get<ecs::Progression>(pd).level == 3 &&
                  std::abs(d.get<ecs::AttributeSet>(pd).find("Health")->max - 140.0f) < 1e-3f);

        // The ability bar's slot count is the game's (the scene's), not the save's: a game
        // that went from 3 slots to 4 gets its 4th slot with an old save, and one that
        // went down to 2 keeps what no longer fits known.
        {
            ecs::World s3;
            const ecs::Entity p3 = make_player(s3, 100.0f);
            ecs::AbilityBar old_bar;
            old_bar.max_slots = 3;
            old_bar.slots = {"pf_bolt", "pf_dash", "pf_heal"};
            old_bar.known = {"pf_bolt", "pf_dash", "pf_heal", "pf_wall"};
            s3.add<ecs::AbilityBar>(p3, old_bar);
            const ecs::Prefab old_save = ecs::Prefab::from_text(ecs::capture_profile(s3, p3).to_text());
            ecs::World s4;
            const ecs::Entity p4 = make_player(s4, 100.0f);
            ecs::AbilityBar four;
            four.max_slots = 4;
            s4.add<ecs::AbilityBar>(p4, four);
            ecs::apply_profile(s4, p4, old_save);
            const auto& b4 = s4.get<ecs::AbilityBar>(p4);
            check("profile: an old save's 3-slot bar on a game with 4 slots -- 4 slots, the 3 abilities in theirs",
                  ecs::ability_slot_count(b4) == 4 && b4.slots.size() == 3 && b4.slots[2] == "pf_heal" && b4.known.size() == 4);
            ecs::World s2;
            const ecs::Entity p2 = make_player(s2, 100.0f);
            ecs::AbilityBar two;
            two.max_slots = 2;
            s2.add<ecs::AbilityBar>(p2, two);
            ecs::apply_profile(s2, p2, old_save);
            const auto& b2 = s2.get<ecs::AbilityBar>(p2);
            const auto kn2 = ecs::known_abilities(b2);
            check("profile: on a game with 2 slots -- 2 slots, the third ability still known",
                  ecs::ability_slot_count(b2) == 2 && b2.slots.size() == 2 &&
                      std::find(kn2.begin(), kn2.end(), "pf_heal") != kn2.end());
        }
    }

    // Statuses (gameplay_status.h), ability zones and cones (gameplay_ability_cast.h),
    // perks (gameplay_perks.h) -- 0.8.68. The words (labels, attributes) are a game's own.
    {
        ecs::register_skill_components();
        ecs::register_ability_cast_components();
        ecs::register_perk_components();
        const char* data =
            "status pw_burn\n  name Burn\n  labels fire\n  stacks 5\n  duration 4\n  tick 0.5 2 fire\n  at 5 burst pw_flare\n  vfx pw_burn\nend\n"
            "ability pw_flare\n  target area\n  radius 4\n  damage 50 fire\nend\n"
            "status pw_chill\n  stacks 3\n  duration 5\n  mod MoveSpeed -10\n  at 3 apply pw_frozen\nend\n"
            "status pw_frozen\n  duration 2\n  tag status.stunned\n  taken 50\nend\n"
            "status pw_guard\n  duration 5\n  shield 40\nend\n"
            "status pw_weak\n  duration 5\n  taken 25\nend\n"
            "status pw_volatile\n  duration 5\n  hurt 20 damage 30 void\nend\n"
            "status pw_contagion\n  duration 5\n  death spread pw_weak 1 6\nend\n"
            "status pw_scald\n  duration 2\n  tick 0.5 25 fire\n  hurt 20 damage 100 void\nend\n"
            "ability pw_bomb\n  cooldown 10\n  target area\n  radius 5\n  damage 10 fire\n  inflict pw_burn 2\n  labels thrown fire\nend\n"
            "ability pw_palm\n  cooldown 6\n  target cone\n  radius 3\n  angle 90\n  damage 20\n  labels close\nend\n"
            "ability pw_rift\n  cooldown 20\n  target self\n  radius 4\n  zone 3 1\n  zone_hits allies\n  inflict pw_guard\nend\n"
            "ability pw_fire_zone\n  target area_at_aim\n  range 10\n  radius 3\n  damage 4 fire\n  zone 2 0.5\nend\n"
            "perk pw_hands\n  name Hands\n  labels major\n  mod CooldownReduction 10\n  tag perk.hands\n  when hit label close\n  do apply pw_burn 3\n  about Close hits burn.\nend\n"
            "perk pw_echo\n  when kill label thrown\n  if target pw_burn\n  do recharge thrown 50\nend\n"
            "perk pw_edge\n  mod Damage 5\nend\n"
            "perk pw_meter\n  when kill\n  do add Meter 20\n  when hit ability\n  do add Meter 0.1 per\nend\n";
        ecs::register_items_text(data);
        check("statuses and perks: blocks read (a burst at 5 stacks, labels, a perk's bonus, tag and moments)",
              ecs::find_status_def("pw_burn") && ecs::find_status_def("pw_burn")->triggers.size() == 1 &&
                  ecs::find_status_def("pw_burn")->has_label("fire") && ecs::find_perk_def("pw_hands") &&
                  ecs::find_perk_def("pw_hands")->triggers.size() == 1 && ecs::find_perk_def("pw_meter")->triggers.size() == 2 &&
                  ecs::find_ability_def("pw_palm")->targeting == ecs::AbilityTargeting::Cone &&
                  ecs::find_ability_def("pw_bomb")->has_label("thrown") &&
                  ecs::find_ability_def("pw_rift")->zone_hits == ecs::AbilityDef::ZoneHits::Allies);
        {
            std::string again;
            for (const auto& e : ecs::parse_items_doc(data).entries) again += schizo::def::block_text(e.type().fields(), e.now.get());
            check("statuses and perks: the Items editor writes their blocks back, and the abilities' new lines",
                  again.find("status pw_burn\n  name Burn") != std::string::npos && again.find("perk pw_hands\n") != std::string::npos &&
                      again.find("  inflict pw_burn 2\n") != std::string::npos && again.find("  zone_hits allies\n") != std::string::npos &&
                      again.find("  target cone\n") != std::string::npos && again.find("  labels thrown fire\n") != std::string::npos &&
                      ecs::parse_statuses_text(again).size() == ecs::parse_statuses_text(data).size() &&
                      ecs::parse_perks_text(again).size() == ecs::parse_perks_text(data).size());
        }
        ecs::World w;
        ecs::GameplayEventBus bus;
        auto actor = [&](glm::vec3 at, const char* team) {
            const ecs::Entity e = w.create();
            ecs::Transform tr; tr.position = at;
            w.add<ecs::Transform>(e, tr);
            ecs::AttributeSet a; a.define("Health", 1000.0f, 0.0f, 1000.0f);
            w.add<ecs::AttributeSet>(e, a);
            ecs::CombatActor ca; ca.hurt_radius = 0.5f; ca.hurt_height = 0.0f;
            w.add<ecs::CombatActor>(e, ca);
            ecs::GameplayTags g; g.add(team);
            w.add<ecs::GameplayTags>(e, g);
            return e;
        };
        auto hp = [&](ecs::Entity e) { return w.get<ecs::AttributeSet>(e).get("Health"); };
        auto frame = [&](float dt) { ecs::tick_perks_and_statuses(w, dt, &bus); bus.flush(); };
        const ecs::Entity me = actor({0, 0, 0}, "team.player");
        const ecs::Entity foe = actor({0, 0, -2}, "team.enemy");
        const ecs::Entity near_foe = actor({2, 0, -2}, "team.enemy");
        const ecs::Entity far_foe = actor({0, 0, -30}, "team.enemy");

        ecs::apply_status(w, foe, "pw_burn", 2, me, &bus);
        ecs::apply_status(w, foe, "pw_burn", 1, me, &bus);
        frame(0.5f);
        check("status: stacks add up (3), and burn for 2 a stack every 0.5 s (6), credited to the one who put it on",
              ecs::status_stacks(w, foe, "pw_burn") == 3 && std::fabs(hp(foe) - 994.0f) < 1e-3f &&
                  w.get<ecs::DamageLog>(foe).last_by == me && w.get<ecs::DamageLog>(foe).last_source == "status:pw_burn");
        const float near_before = hp(near_foe), far_before = hp(far_foe);
        ecs::apply_status(w, foe, "pw_burn", 2, me, &bus);
        const bool gone = ecs::status_stacks(w, foe, "pw_burn") == 0;
        frame(0.016f);
        check("status: at its stack count it goes off -- the burst hurts those around (not one 28 m off) -- and ends",
              gone && std::fabs(near_before - hp(near_foe) - 50.0f) < 1e-3f && hp(far_foe) == far_before &&
                  !ecs::action_visuals(w).bursts.empty() && ecs::action_visuals(w).bursts[0].ability == "pw_flare");

        const ecs::Entity ice = actor({10, 0, 0}, "team.enemy");
        ecs::apply_status(w, ice, "pw_chill", 2, me, &bus);
        const float slowed = ecs::bonus_stat(w.try_get<ecs::AttributeSet>(ice), "MoveSpeed");
        ecs::apply_status(w, ice, "pw_chill", 1, me, &bus);
        frame(0.016f);
        const bool frozen = ecs::has_status(w, ice, "pw_frozen") && w.get<ecs::GameplayTags>(ice).has("status.stunned") &&
                            ecs::bonus_stat(w.try_get<ecs::AttributeSet>(ice), "MoveSpeed") == 0.0f;
        const float ice_before = hp(ice);
        ecs::apply_damage(w, ice, ecs::DamageInfo{100.0f, "", "Health", me});
        const bool more = std::fabs(ice_before - hp(ice) - 150.0f) < 1e-3f;
        for (int i = 0; i < 130; ++i) frame(1.0f / 60.0f);
        check("status: a slow of 10% a stack (-20) that at 3 becomes another status (stunned, takes 150 for 100); "
              "ended, no tag, no slow",
              slowed == -20.0f && frozen && more && !ecs::has_status(w, ice, "pw_frozen") &&
                  !w.get<ecs::GameplayTags>(ice).has("status.stunned"));
        {
            const ecs::Entity c = actor({20, 0, 0}, "team.enemy");
            w.add<ecs::AbilityBar>(c, ecs::AbilityBar{});
            w.get<ecs::AbilityBar>(c).slots = {"pw_palm"};
            const bool before = ecs::ability_slot_ready(w, c, w.get<ecs::AbilityBar>(c), 0);
            ecs::apply_status(w, c, "pw_frozen", 1, me, &bus);
            check("status: a stunned one cannot cast", before && !ecs::ability_slot_ready(w, c, w.get<ecs::AbilityBar>(c), 0));
        }
        {
            const ecs::Entity t = actor({30, 0, 0}, "team.player");
            ecs::apply_status(w, t, "pw_guard", 1, t, &bus);
            ecs::apply_damage(w, t, ecs::DamageInfo{60.0f, "", "Health", foe});
            const bool shielded = std::fabs(hp(t) - 980.0f) < 1e-3f && w.get<ecs::AttributeSet>(t).get("Shield") == 0.0f;
            ecs::apply_status(w, t, "pw_guard", 1, t, &bus);
            const bool topped = w.get<ecs::AttributeSet>(t).get("Shield") == 40.0f;
            for (int i = 0; i < 310; ++i) frame(1.0f / 60.0f);
            const bool expired = w.get<ecs::AttributeSet>(t).get("Shield") == 0.0f;
            ecs::apply_status(w, t, "pw_weak", 1, foe, &bus);
            const float b = hp(t);
            ecs::apply_damage(w, t, ecs::DamageInfo{100.0f, "", "Health", foe});
            check("status: a shield takes the damage first (60 -> 40 shield + 20 health), tops up, and goes when it ends; "
                  "weakened, 100 hurts 125",
                  shielded && topped && expired && std::fabs(b - hp(t) - 125.0f) < 1e-3f);
        }
        {
            const ecs::Entity v = actor({40, 0, 0}, "team.enemy");
            ecs::apply_status(w, v, "pw_volatile", 1, me, &bus);
            ecs::apply_damage(w, v, ecs::DamageInfo{10.0f, "", "Health", me});
            frame(0.016f);
            frame(0.016f);
            const float after_small = hp(v);
            ecs::apply_damage(w, v, ecs::DamageInfo{25.0f, "", "Health", me});
            for (int i = 0; i < 60; ++i) frame(0.016f);   // (past its 0.5 s pause: its own blast must not set it off again)
            const bool went = std::fabs(after_small - 25.0f - 30.0f - hp(v)) < 1e-3f;
            const ecs::Entity host = actor({60, 0, 0}, "team.enemy");
            const ecs::Entity other = actor({63, 0, 0}, "team.enemy");
            const ecs::Entity away = actor({80, 0, 0}, "team.enemy");
            ecs::apply_status(w, host, "pw_contagion", 1, me, &bus);
            ecs::apply_damage(w, host, ecs::DamageInfo{5000.0f, "", "Health", me});
            frame(0.016f);
            frame(0.016f);
            // Its own ticking (25 a tick, more than its `hurt` 20) must not set it off.
            const ecs::Entity sc = actor({100, 0, 0}, "team.enemy");
            ecs::apply_status(w, sc, "pw_scald", 1, me, &bus);
            for (int i = 0; i < 125; ++i) frame(0.016f);
            check("status: its own damage over time never sets off its own `hurt` (4 ticks of 25: 100, no blasts)",
                  std::fabs(hp(sc) - 900.0f) < 1e-3f);
            check("status: a hit of 20 or more sets off `hurt` once (10 does not, nor its own blast); dying with one "
                  "spreads its `death` to those near",
                  went && std::fabs(after_small - 990.0f) < 1e-3f && ecs::has_status(w, other, "pw_weak") &&
                      !ecs::has_status(w, away, "pw_weak") && !ecs::has_status(w, host, "pw_contagion"));
        }

        {
            ecs::World cw;
            auto ca = [&](glm::vec3 at, const char* team) {
                const ecs::Entity e = cw.create();
                ecs::Transform tr; tr.position = at;
                cw.add<ecs::Transform>(e, tr);
                ecs::AttributeSet a; a.define("Health", 100.0f, 0.0f, 100.0f);
                cw.add<ecs::AttributeSet>(e, a);
                ecs::CombatActor c; c.hurt_radius = 0.4f; c.hurt_height = 0.0f;
                cw.add<ecs::CombatActor>(e, c);
                ecs::GameplayTags g; g.add(team);
                cw.add<ecs::GameplayTags>(e, g);
                return e;
            };
            const ecs::Entity p = ca({0, 0, 0}, "team.player");
            const ecs::Entity front = ca({0, 0, -2}, "team.enemy");
            const ecs::Entity behind = ca({0, 0, 2}, "team.enemy");
            const ecs::Entity side = ca({2.5f, 0, 0}, "team.enemy");
            ecs::AbilityCastInput ci;
            ci.origin = {0, 1, 0}; ci.aim = {0, 0, -1}; ci.caster_pos = {0, 0, 0};
            const ecs::AbilityFired f = ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_palm"), 0, ci, nullptr, nullptr);
            check("ability: a cone (90 degrees, 3 m) reaches the one in front, not the one behind nor beside",
                  f.targets == 1 && cw.get<ecs::AttributeSet>(front).get("Health") == 80.0f &&
                      cw.get<ecs::AttributeSet>(behind).get("Health") == 100.0f && cw.get<ecs::AttributeSet>(side).get("Health") == 100.0f);
            {
                // A lunge (a cone with a dash) reaches as far as the dash carries the caster.
                ecs::register_items_text("ability pw_lunge\n  cooldown 6\n  target cone\n  radius 3\n  angle 90\n  move dash 4\n  damage 20\nend\n");
                const ecs::Entity near6 = ca({0, 0, -6}, "team.enemy");
                const ecs::Entity far8 = ca({0, 0, -8}, "team.enemy");
                const ecs::AbilityFired lf = ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_lunge"), 0, ci, nullptr, nullptr);
                const ecs::AbilityFired pf = ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_palm"), 0, ci, nullptr, nullptr);
                check("ability: a lunge (3 m cone, a 4 m dash) reaches one 6 m ahead, not one 8 m; without the dash 6 m is out of reach",
                      lf.targets == 2 && cw.get<ecs::AttributeSet>(near6).get("Health") == 80.0f &&
                          cw.get<ecs::AttributeSet>(far8).get("Health") == 100.0f && pf.targets == 1);
                cw.destroy(near6);
                cw.destroy(far8);
            }
            {
                // Explosions (0.8.70): an area's damage falls off to its edge; its force
                // and shake are queued for the host; explode() hurts everyone near, less
                // the farther; a zone with a pull pulls on every pulse.
                ecs::register_items_text(
                    "ability pw_bomb2\n  target area\n  radius 4\n  damage 40\n  falloff 0.25\n  force 12\n  shake 0.5\nend\n"
                    "ability pw_well\n  target area\n  radius 3\n  damage 1\n  zone 2 1\n  force -6\nend\n");
                const glm::vec3 o(100, 0, 100);
                const ecs::Entity close = ca(o + glm::vec3(0, 0, -0.5f), "team.enemy");
                const ecs::Entity edge = ca(o + glm::vec3(3.5f, 0, 0), "team.enemy");
                ecs::AbilityCastInput bi;
                bi.origin = o + glm::vec3(0, 1, 0); bi.aim = {0, 0, -1}; bi.caster_pos = o;
                ecs::explosions(cw).list.clear();
                ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_bomb2"), 0, bi, nullptr, nullptr);
                const auto& xq = ecs::explosions(cw).list;
                check("explosion: falloff 0.25 -- 40 near the centre (36.25 at 0.5 m), 13.75 at 3.5 m of 4; its force and "
                      "shake queued for the host",
                      std::abs(cw.get<ecs::AttributeSet>(close).get("Health") - 63.75f) < 1e-3f &&
                          std::abs(cw.get<ecs::AttributeSet>(edge).get("Health") - 86.25f) < 1e-3f && xq.size() == 1 &&
                          std::abs(xq[0].force - 12.0f) < 1e-4f && std::abs(xq[0].shake - 0.5f) < 1e-4f && xq[0].effect.empty() &&
                          glm::length(xq[0].at - o) < 1e-4f);
                const glm::vec3 b(200, 0, 200);
                const ecs::Entity mine = ca(b, "team.enemy");
                const ecs::Entity half = ca(b + glm::vec3(2, 0, 0), "team.player");
                const ecs::Entity safe = ca(b + glm::vec3(6, 0, 0), "team.enemy");
                ecs::explosions(cw).list.clear();
                const int hurt = ecs::explode(cw, b, 4.0f, 50.0f, 15.0f, "", p);
                const auto& xe = ecs::explosions(cw).list;
                check("explode(): everyone within it, either side (50 at the centre, 31.25 at 2 m of 4), none past it; "
                      "queued with the built-in effect",
                      hurt == 2 && std::abs(cw.get<ecs::AttributeSet>(mine).get("Health") - 50.0f) < 1e-3f &&
                          std::abs(cw.get<ecs::AttributeSet>(half).get("Health") - 68.75f) < 1e-3f &&
                          cw.get<ecs::AttributeSet>(safe).get("Health") == 100.0f && xe.size() == 1 && xe[0].effect == "explosion" &&
                          std::abs(xe[0].force - 15.0f) < 1e-4f && xe[0].shake > 0.0f);
                ecs::explosions(cw).list.clear();
                ecs::GameplayEventBus wb;
                bi.caster_pos = bi.origin = glm::vec3(300, 0, 300);
                ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_well"), 0, bi, nullptr, nullptr);
                for (int i = 0; i < 9; ++i) ecs::tick_perks_and_statuses(cw, 0.25f, &wb);   // 2.25 s: two pulses
                int pulls = 0;
                for (const auto& x : ecs::explosions(cw).list) pulls += x.force < 0.0f;
                check("a zone with force -6: a pull as it goes off and on each pulse", pulls == 3);
                for (ecs::Entity e : {close, edge, mine, half, safe}) cw.destroy(e);
                ecs::explosions(cw).list.clear();
            }
            ecs::GameplayEventBus zb;
            const ecs::Entity zf = ca({0, 0, -8}, "team.enemy");
            ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_fire_zone"), 0, ci, nullptr, nullptr);
            const float after_cast = cw.get<ecs::AttributeSet>(zf).get("Health");
            for (int i = 0; i < 10; ++i) ecs::tick_perks_and_statuses(cw, 0.25f, &zb);   // (exact steps: 4 pulses in its 2 s)
            const size_t zone_left = cw.has<ecs::AbilityZones>(p) ? cw.get<ecs::AbilityZones>(p).zones.size() : 0;
            ecs::ability_detail::fire(cw, p, *ecs::find_ability_def("pw_rift"), 0, ci, nullptr, nullptr);
            for (int i = 0; i < 65; ++i) ecs::tick_perks_and_statuses(cw, 1.0f / 60.0f, &zb);
            check("ability: a zone stays and goes off again (4 a pulse for 2 s: 16 more), then ends; an allies' zone shields "
                  "its own side, not the enemy in it",
                  std::fabs(after_cast - 96.0f) < 1e-3f && std::fabs(cw.get<ecs::AttributeSet>(zf).get("Health") - 80.0f) < 1e-3f &&
                      zone_left == 0 && ecs::has_status(cw, p, "pw_guard") && !ecs::has_status(cw, front, "pw_guard"));
        }

        {
            ecs::World kw;
            ecs::GameplayEventBus kb;
            const ecs::Entity p = kw.create();
            kw.add<ecs::Transform>(p, ecs::Transform{});
            ecs::AttributeSet a;
            a.define("Health", 100.0f, 0.0f, 100.0f);
            a.define("Meter", 0.0f, 0.0f, 100.0f);   // a game's own attribute (a charge, a rage, a super)
            kw.add<ecs::AttributeSet>(p, a);
            ecs::GameplayTags g; g.add("team.player");
            kw.add<ecs::GameplayTags>(p, g);
            kw.add<ecs::CombatActor>(p, ecs::CombatActor{});
            kw.add<ecs::AbilityBar>(p, ecs::AbilityBar{});
            kw.get<ecs::AbilityBar>(p).slots = {"pw_bomb", "pw_palm", "pw_rift"};
            const bool given = ecs::add_perk(kw, p, "pw_hands") && ecs::add_perk(kw, p, "pw_echo") && ecs::add_perk(kw, p, "pw_edge") &&
                               ecs::add_perk(kw, p, "pw_meter") && !ecs::add_perk(kw, p, "pw_edge") && !ecs::add_perk(kw, p, "nope");
            ecs::tick_perks_and_statuses(kw, 1.0f / 60.0f, &kb);
            const ecs::AttributeSet& at = kw.get<ecs::AttributeSet>(p);
            const bool bonuses = ecs::bonus_stat(&at, "CooldownReduction") == 10.0f && ecs::bonus_stat(&at, "Damage") == 5.0f &&
                                 kw.get<ecs::GameplayTags>(p).has("perk.hands");
            ecs::remove_perk(kw, p, "pw_edge");
            ecs::tick_perks_and_statuses(kw, 1.0f / 60.0f, &kb);
            check("perks: given (once each, known ones only), their bonuses and tags on the carrier; one taken away takes its bonus",
                  given && bonuses && ecs::bonus_stat(kw.try_get<ecs::AttributeSet>(p), "Damage") == 0.0f);

            const ecs::Entity t = kw.create();
            ecs::Transform tt; tt.position = {0, 0, -2};
            kw.add<ecs::Transform>(t, tt);
            ecs::AttributeSet ta; ta.define("Health", 30.0f, 0.0f, 30.0f);
            kw.add<ecs::AttributeSet>(t, ta);
            ecs::CombatActor tca; tca.hurt_radius = 0.5f; tca.hurt_height = 0.0f;
            kw.add<ecs::CombatActor>(t, tca);
            ecs::GameplayTags tg; tg.add("team.enemy");
            kw.add<ecs::GameplayTags>(t, tg);
            ecs::AbilityCastInput ci;
            ci.caster_pos = {0, 0, 0}; ci.origin = {0, 1, 0}; ci.aim = {0, 0, -1};
            ci.pressed = 1;
            ecs::step_ability_bar(kw, p, kw.get<ecs::AbilityBar>(p), ci, nullptr, &kb, 0.016f);   // the palm: 20
            kb.flush();
            ecs::tick_perks_and_statuses(kw, 0.016f, &kb);
            const int burned = ecs::status_stacks(kw, t, "pw_burn");
            const float meter_hit = kw.get<ecs::AttributeSet>(p).get("Meter");
            ci.pressed = 0;
            ecs::step_ability_bar(kw, p, kw.get<ecs::AbilityBar>(p), ci, nullptr, &kb, 0.016f);   // the bomb: the kill
            const float bomb_cd = kw.get<ecs::AbilityBar>(p).cooldown[0];
            std::vector<ecs::LifeEvent> life;
            ecs::Rng rng(1);
            kw.add<ecs::Mortal>(t, ecs::Mortal{});
            ecs::tick_life(kw, 0.016f, &kb, rng, life);
            kb.flush();
            ecs::tick_perks_and_statuses(kw, 0.016f, &kb);
            const float bomb_cd_after = kw.get<ecs::AbilityBar>(p).cooldown[0];
            check("perks: a close hit sets 3 burn (the `hit label close` moment); a kill with a thrown ability on a burning foe "
                  "gives back half its cooldown",
                  burned == 3 && kw.get<ecs::AttributeSet>(t).get("Health") <= 0.0f && bomb_cd > 0.0f &&
                      std::fabs(bomb_cd_after - (bomb_cd - 9.0f * 0.5f)) < 0.05f);
            check("perks: `add` fills a game's own attribute -- 0.1 a point of damage dealt (20: 2), 20 a kill (and 0.1 x 10)",
                  std::fabs(meter_hit - 2.0f) < 1e-3f && std::fabs(kw.get<ecs::AttributeSet>(p).get("Meter") - 23.0f) < 1e-3f);

            const ecs::Prefab saved = ecs::Prefab::from_text(ecs::capture_profile(kw, p).to_text());
            ecs::World nw;
            const ecs::Entity np = nw.create();
            nw.add<ecs::Transform>(np, ecs::Transform{});
            ecs::AttributeSet na; na.define("Health", 100.0f, 0.0f, 100.0f);
            nw.add<ecs::AttributeSet>(np, na);
            ecs::apply_profile(nw, np, saved);
            check("profile: the perks carried come along to the next mode, their bonuses rebuilt",
                  nw.has<ecs::Perks>(np) && nw.get<ecs::Perks>(np).ids.size() == 3 &&
                      ecs::bonus_stat(nw.try_get<ecs::AttributeSet>(np), "CooldownReduction") == 10.0f &&
                      nw.get<ecs::GameplayTags>(np).has("perk.hands"));
        }
    }

    // The Items editor's templates: each reads as what it says, whole -- every
    // block it holds is read, and every status or ability its blocks name is in it.
    {
        bool all = true;
        std::string bad;
        for (const auto& t : schizo::editor::items_templates()) {
            const std::string text = schizo::editor::items_template_text(t, "tpl_x");
            size_t blocks = 0;
            for (size_t at = text.find("\nend\n"); at != std::string::npos; at = text.find("\nend\n", at + 1)) ++blocks;
            const ecs::ItemsDoc doc = ecs::parse_items_doc(text);
            const auto abilities = ecs::parse_abilities_text(text);
            const auto statuses = ecs::parse_statuses_text(text);
            const auto perks = ecs::parse_perks_text(text);
            const auto movesets = ecs::parse_movesets_text(text);
            size_t weapons = 0;
            for (const auto& e : doc.entries) weapons += e.is("weapon") ? 1 : 0;
            bool ok = doc.entries.size() == blocks && abilities.size() + statuses.size() + perks.size() + movesets.size() + weapons == blocks &&
                      text.find("{id}") == std::string::npos;
            auto here = [&](const std::string& id) {
                for (const auto& a : abilities) if (a.id == id) return true;
                for (const auto& st : statuses) if (st.id == id) return true;
                return false;
            };
            for (const auto& a : abilities) {
                for (const auto& st : a.inflict) ok = ok && here(st.id);
                for (const auto& st : a.self_statuses) ok = ok && here(st.id);
            }
            for (const auto& st : statuses)
                for (const auto& tr : st.triggers)
                    if (tr.action.kind != ecs::TriggerAction::Kind::Clear && !tr.action.id.empty()) ok = ok && here(tr.action.id);
            for (const auto& pk : perks) {
                ok = ok && !pk.about.empty();
                for (const auto& tr : pk.triggers) {
                    ok = ok && !tr.actions.empty();
                    for (const auto& ac : tr.actions)
                        if (ac.kind == ecs::TriggerAction::Kind::Apply || ac.kind == ecs::TriggerAction::Kind::Self) ok = ok && here(ac.id);
                }
            }
            // A moveset names its moves' clips and its release; a weapon, its moveset (in it).
            for (const auto& m : movesets) {
                ok = ok && !m.stance.empty() && !m.moves.empty();
                for (const auto& mv : m.moves) {
                    ok = ok && !mv.clip.empty();
                    if (!mv.charge_release.empty()) {
                        bool found = false;
                        for (const auto& o : m.moves) found = found || (o.kind == ecs::MeleeMove::Kind::Attack && o.id == mv.charge_release);
                        ok = ok && found;
                    }
                }
            }
            for (const auto& e : doc.entries)
                if (e.is("weapon") && !e.as<ecs::WeaponDef>().moveset.empty()) {
                    bool found = false;
                    for (const auto& m : movesets) found = found || m.id == e.as<ecs::WeaponDef>().moveset;
                    ok = ok && found;
                }
            if (!ok) { all = false; bad += std::string(" ") + t.title; }
        }
        if (!all) std::cout << "    templates that do not read whole:" << bad << "\n";
        check("templates: every ability, status, perk and melee template reads whole (its blocks, and what they name is in it)", all);
    }

    // Melee (0.9.1, gameplay_melee.h): a moveset's chain, buffered presses taken at
    // the cancel point, hits in their windows (an arc without a blade, the blade swept
    // when there is one), a dodge's i-frames, a guard and its break, a parry and the
    // riposte, poise into a stagger, a charged heavy, stamina.
    {
        ecs::register_melee_components();
        ecs::register_items_text(
            "moveset t_sword\n"
            "  stance T_Idle\n"
            "  stamina_regen 50\n"
            "  stamina_delay 0.5\n"
            "  attack light1\n"
            "    input light\n    clip T_L1\n    hit 0.20 0.30\n    cancel 0.40\n    finish 0.60\n    damage 1\n    stamina 10\n    poise 30\n"
            "  attack light2\n"
            "    input light\n    after light1\n    clip T_L2\n    hit 0.20 0.30\n    cancel 0.40\n    finish 0.60\n    damage 1.2\n    stamina 10\n    poise 30\n"
            "  attack heavy1\n"
            "    input heavy\n    clip T_H\n    charge T_H_Hold 1.0 1.6\n    hit 0.30 0.40\n    finish 0.80\n    damage 2\n    stamina 20\n    poise 60\n    hyperarmor 0.1 0.4\n"
            "  attack riposte\n"
            "    input riposte\n    clip T_Rip\n    hit 0.30 0.40\n    finish 1.0\n    damage 4\n"
            "  dodge roll\n    clip T_Roll\n    iframes 0.05 0.35\n    finish 0.6\n    stamina 15\n"
            "  dodge backstep\n    clip T_Back\n    iframes 0.02 0.2\n    finish 0.4\n    stamina 8\n"
            "  guard\n    clip T_Guard\n    absorb 0.8\n    stability 50\n    angle 170\n"
            "  parry\n    clip T_Parry\n    window 0.0 0.25\n    finish 0.5\n    stamina 5\n"
            "  react stagger T_Stag 0.6\n"
            "  react guard_hit T_GHit 0.3\n"
            "  react guard_break T_GBreak 1.0\n"
            "  react parried T_Parried 1.2\n"
            "  react riposted T_Ripd 1.5\n"
            "end\n");
        const ecs::MovesetDef* ms = ecs::find_moveset("t_sword");
        check("moveset: parsed -- 4 attacks, 2 dodges, a guard, a parry, 5 reactions; a chain, a charge, windows",
              ms && ms->moves.size() == 13 && ms->find(ecs::MeleeMove::Kind::Attack, "light", "light1") == 1 &&
                  ms->moves[2].charge_max == 1.0f && ms->moves[2].charge_damage == 1.6f && ms->moves[4].iframes.on(0.2f) &&
                  ms->find(ecs::MeleeMove::Kind::React, "parried") >= 0);

        ecs::World w;
        ecs::GameplayEventBus bus;
        auto fighter = [&](glm::vec3 at, float yaw_deg, const char* team) {
            const ecs::Entity e = w.create();
            ecs::Transform t;
            t.position = at;
            t.rotation = glm::angleAxis(glm::radians(yaw_deg), glm::vec3(0, 1, 0));
            w.add<ecs::Transform>(e, t);
            ecs::AttributeSet a;
            a.define("Health", 200.0f, 0.0f, 200.0f);
            a.define("Stamina", 100.0f, 0.0f, 100.0f);
            w.add<ecs::AttributeSet>(e, a);
            ecs::CombatActor ca;
            ca.hurt_radius = 0.4f; ca.hurt_height = 1.0f; ca.poise = ca.max_poise = 50.0f;
            w.add<ecs::CombatActor>(e, ca);
            ecs::GameplayTags g; g.add(team);
            w.add<ecs::GameplayTags>(e, g);
            ecs::MeleeFighter f;
            f.moveset = "t_sword";
            f.damage = 20.0f;
            w.add<ecs::MeleeFighter>(e, f);
            return e;
        };
        const float dt = 1.0f / 60.0f;
        auto step = [&](ecs::Entity e, const ecs::MeleeInput& in, int frames = 1) {
            for (int i = 0; i < frames; ++i) ecs::step_melee(w, e, w.get<ecs::MeleeFighter>(e), in, dt, &bus);
        };
        auto idle = [&](ecs::Entity e, int frames) { step(e, ecs::MeleeInput{}, frames); };
        auto hp = [&](ecs::Entity e) { return w.get<ecs::AttributeSet>(e).get("Health"); };
        auto stam = [&](ecs::Entity e) { return w.get<ecs::AttributeSet>(e).get("Stamina"); };
        ecs::MeleeInput press_l; press_l.light = true;

        // A faces +Z, B 1.5 m in front of it, facing back (-Z: yaw 180).
        const ecs::Entity A = fighter({0, 0, 0}, 0.0f, "team.player");
        const ecs::Entity B = fighter({0, 0, 1.5f}, 180.0f, "team.enemy");
        idle(B, 1);
        step(A, press_l);
        const bool started = w.get<ecs::MeleeFighter>(A).clip == "T_L1" && w.get<ecs::MeleeFighter>(A).clip_fresh &&
                             std::abs(stam(A) - 90.0f) < 1e-3f;
        idle(A, 14);        // t ~0.25: in the hit window, an arc in front (no blade)
        const float hp1 = hp(B);
        step(A, press_l);   // pressed again during the swing: it waits for light1's cancel point
        idle(A, 3);         // still in the window: once per swing
        const bool once = hp(B) == hp1;
        idle(A, 7);         // t ~0.42: past the cancel point -- light2
        check("melee: a press starts its attack (its clip, stamina spent); without a blade it reaches in an arc in "
              "its hit window, once; a press made early waits for the cancel point, then the chain's next",
              started && std::abs(hp1 - 180.0f) < 1e-3f && once && w.get<ecs::MeleeFighter>(A).clip == "T_L2");
        idle(A, 40);
        const bool rested = w.get<ecs::MeleeFighter>(A).act == ecs::MeleeFighter::Act::Ready &&
                            w.get<ecs::MeleeFighter>(A).clip == "T_Idle";
        check("melee: the chain's second hits harder (x1.2: 24), poise 2 x 30 of 50 breaks into a stagger; then back "
              "to its stance", std::abs(hp(B) - 156.0f) < 1e-3f && rested && ecs::melee_move_id(w, B) == "stagger");
        idle(B, 60);

        // I-frames: B rolls into A's swing.
        ecs::MeleeInput roll; roll.dodge = true; roll.moving = true; roll.move_dir = {1, 0, 0};
        step(A, press_l);
        step(B, roll);
        const glm::vec3 roll_way = w.get<ecs::MeleeFighter>(B).turn_to;   // (the host turns it there at once)
        const float hp2 = hp(B);
        for (int i = 0; i < 20; ++i) { idle(A, 1); idle(B, 1); }
        check("melee: a roll's invulnerable frames -- the swing goes through (no damage); standing still it is a backstep",
              hp(B) == hp2 && w.get<ecs::MeleeFighter>(B).clip == "T_Roll");
        check("melee: a roll goes the way it is pushed (+X), said once (turn_to; gone the next frame)",
              glm::length(roll_way - glm::vec3(1, 0, 0)) < 1e-4f && glm::length(w.get<ecs::MeleeFighter>(B).turn_to) < 1e-6f);
        idle(A, 60); idle(B, 60);
        {
            // An NPC's fighter as saved: its weapon and how it fights come back.
            ecs::MeleeFighter mf;
            mf.weapon = "t_blade"; mf.aggression = 0.9f; mf.defense = 0.1f; mf.moveset = "t_sword";
            std::vector<uint8_t> bytes;
            ecs::serialize_melee_fighter(&mf, bytes);
            ecs::MeleeFighter back;
            ecs::deserialize_melee_fighter(&back, bytes.data(), bytes.size());
            check("melee: a Melee Fighter saved and read back (moveset, weapon, aggression, defense)",
                  back.moveset == "t_sword" && back.weapon == "t_blade" && std::abs(back.aggression - 0.9f) < 1e-6f &&
                      std::abs(back.defense - 0.1f) < 1e-6f);
        }
        {
            // A heavy whose charge comes from holding into its wind-up; a roll's attack.
            ecs::register_items_text(
                "moveset t_combo\n  stance T_Idle\n"
                "  attack heavy1\n    input heavy\n    clip T_H\n    charge T_H_Hold 1.0 1.5 heavy_rel 0.25\n    hit 0.40 0.50\n"
                "    finish 0.9\n    damage 2\n    stamina 20\n"
                "  attack heavy_rel\n    input charged\n    clip T_H_Rel\n    hit 0.10 0.20\n    finish 0.5\n    damage 2\n    stamina 20\n"
                "  attack roll_light\n    input roll_light\n    clip T_RollAtk\n    hit 0.1 0.2\n    finish 0.5\n"
                "  attack light1\n    input light\n    clip T_L1\n    hit 0.2 0.3\n    finish 0.6\n"
                "  dodge roll\n    clip T_Roll\n    iframes 0.05 0.3\n    cancel 0.3\n    finish 0.5\n    stamina 10\n"
                "end\n");
            const ecs::Entity C = fighter({20, 0, 0}, 0.0f, "team.player");
            w.get<ecs::MeleeFighter>(C).moveset = "t_combo";
            idle(C, 1);
            const ecs::MovesetDef* cms = ecs::find_moveset("t_combo");
            ecs::MeleeInput tap; tap.heavy = true; tap.heavy_held = true;
            step(C, tap);
            idle(C, 20);   // let go at once: t ~0.33, past the charge point
            const auto& cf = w.get<ecs::MeleeFighter>(C);
            const bool tapped = cf.act == ecs::MeleeFighter::Act::Move && cf.clip == "T_H";
            idle(C, 60);
            ecs::MeleeInput hold; hold.heavy_held = true;
            step(C, tap);
            step(C, hold, 20);   // held past 0.25 s into the wind-up
            const bool charging = cf.act == ecs::MeleeFighter::Act::Charging && cf.clip == "T_H_Hold";
            step(C, hold, 20);
            idle(C, 1);          // let go: the release
            const bool released = cf.act == ecs::MeleeFighter::Act::Move && cf.clip == "T_H_Rel";
            check("melee: a heavy tapped swings as it is; held into its wind-up (0.25 s) it charges, let go its release",
                  cms && std::abs(cms->moves[0].charge_from - 0.25f) < 1e-6f && cms->moves[0].charge_release == "heavy_rel" && tapped &&
                      charging && released);
            idle(C, 60);
            ecs::MeleeInput roll2; roll2.dodge = true; roll2.moving = true; roll2.move_dir = {0, 0, 1};
            step(C, roll2);
            idle(C, 5);
            step(C, press_l);    // pressed in the roll: taken at its cancel point
            idle(C, 20);
            check("melee: a light press during a roll is the roll's attack (at the roll's cancel point)", cf.clip == "T_RollAtk");
            // A weapon after the moveset naming it: its `moveset` line names it, it does not replace it.
            ecs::register_items_text("moveset t_late\n  stance T_Late\n  attack a\n    clip T_A\nend\n"
                                     "weapon t_late_blade\n  name Late Blade\n  damage 10\n  melee 2 90\n  moveset t_late\nend\n");
            const ecs::MovesetDef* late = ecs::find_moveset("t_late");
            check("moveset: a weapon's `moveset` line (after the block) names it, does not empty it",
                  late && late->stance == "T_Late" && late->moves.size() == 1 && ecs::find_weapon("t_late_blade") &&
                      ecs::find_weapon("t_late_blade")->moveset == "t_late");
        }

        // A guard: B guards; A's hit is blocked (80% stopped), stamina spent.
        ecs::MeleeInput guard; guard.guard = true;
        step(B, guard);
        const float hp3 = hp(B), st3 = stam(B);
        step(A, press_l);
        for (int i = 0; i < 20; ++i) { idle(A, 1); step(B, guard); }
        check("melee: a guard from the front -- 20% of the hit gets through (4), stamina spent, a guard_hit",
              std::abs(hp(B) - (hp3 - 4.0f)) < 1e-3f && stam(B) < st3);
        // Its stamina gone: the guard breaks, and B is open to a riposte.
        w.get<ecs::AttributeSet>(B).find("Stamina")->current = 1.0f;
        idle(A, 60);
        for (int i = 0; i < 3; ++i) step(B, guard);
        step(A, press_l);
        for (int i = 0; i < 20; ++i) { idle(A, 1); step(B, guard); }
        const bool broken = ecs::melee_move_id(w, B) == "guard_break" && w.get<ecs::MeleeFighter>(B).vulnerable > 0.0f;
        idle(A, 30);
        const float hp4 = hp(B);
        step(A, press_l);   // a light press near one open: the riposte
        const bool riposting = ecs::melee_move_id(w, A) == "riposte" && ecs::melee_move_id(w, B) == "riposted";
        idle(A, 30);
        check("melee: out of stamina the guard breaks (open to a riposte); a light press near it is the riposte -- "
              "both their clips, x4 damage (80)", broken && riposting && std::abs(hp(B) - (hp4 - 80.0f)) < 1e-3f);
        idle(A, 120); idle(B, 120);

        // A parry: B parries as A's swing lands -- A is thrown open, no damage.
        w.get<ecs::AttributeSet>(B).find("Stamina")->current = 100.0f;
        const float hp5 = hp(B);
        step(A, press_l);
        idle(A, 10);
        ecs::MeleeInput parry; parry.parry = true;
        step(B, parry);
        for (int i = 0; i < 10; ++i) { idle(A, 1); idle(B, 1); }
        check("melee: a parry in its window -- no damage, the attacker parried (open to a riposte)",
              hp(B) == hp5 && ecs::melee_move_id(w, A) == "parried" && w.get<ecs::MeleeFighter>(A).vulnerable > 0.0f);
        idle(A, 120); idle(B, 120);

        // A charged heavy: held half its time (x1.3), with hyperarmor.
        ecs::MeleeInput hold; hold.heavy = true; hold.heavy_held = true;
        ecs::MeleeInput held; held.heavy_held = true;
        w.get<ecs::CombatActor>(B).poise = 50.0f;
        const float hp6 = hp(B);
        step(A, hold);
        const bool charging = w.get<ecs::MeleeFighter>(A).act == ecs::MeleeFighter::Act::Charging &&
                              w.get<ecs::MeleeFighter>(A).clip == "T_H_Hold";
        step(A, held, 29);   // 0.5 s held
        idle(A, 1);           // let go: the swing
        idle(A, 22);          // into its hit window
        check("melee: a heavy held charges (its hold clip), let go it swings -- 20 x 2 x 1.3 = 52",
              charging && std::abs(hp(B) - (hp6 - 52.0f)) < 0.2f);
        idle(A, 120); idle(B, 120);

        // Stamina: none left, no attack; back after its pause.
        w.get<ecs::AttributeSet>(A).find("Stamina")->current = 0.0f;
        w.get<ecs::MeleeFighter>(A).since_spent = 0.0f;
        step(A, press_l);
        const bool refused = ecs::melee_move_id(w, A).empty();
        idle(A, 60);
        check("melee: no stamina, no attack; it comes back after its pause (50 a second)", refused && stam(A) > 20.0f);

        // The blade swept: a segment passing through C's hurtbox in the window.
        const ecs::Entity C = fighter({5, 0, 6}, 180.0f, "team.enemy");
        const ecs::Entity D = fighter({5, 0, 5}, 0.0f, "team.player");
        const float hpc = hp(C);
        step(D, press_l);
        for (int i = 0; i < 20; ++i) {
            auto& fd = w.get<ecs::MeleeFighter>(D);
            const float s = static_cast<float>(i) / 19.0f;   // the blade swings from the left to the right, in front
            fd.blade = true;
            fd.blade_a = glm::vec3(5, 1, 5.2f);
            fd.blade_b = glm::vec3(5 - 1.2f + 2.4f * s, 1, 6.0f);
            idle(D, 1);
        }
        const float hp_swept = hp(C);
        const ecs::Entity E = fighter({9, 0, 10}, 180.0f, "team.enemy");
        const ecs::Entity F = fighter({9, 0, 9}, 0.0f, "team.player");
        const float hpe = hp(E);
        step(F, press_l);
        for (int i = 0; i < 20; ++i) {
            auto& ff = w.get<ecs::MeleeFighter>(F);
            ff.blade = true;   // held back, away from E the whole swing
            ff.blade_a = glm::vec3(9, 1, 8.8f);
            ff.blade_b = glm::vec3(9, 1, 8.0f);
            idle(F, 1);
        }
        check("melee: with a blade, what it sweeps through is hit (20); a blade that never reaches does not hit, "
              "however near in front", std::abs(hp_swept - (hpc - 20.0f)) < 1e-3f && hp(E) == hpe);
    }

    {   // Behaviour mods: an armor mod without stat values; `armor.<slot>` fits one slot only.
        std::istringstream rules("socket spring ordinary armor.feet soft_landing 0\nsocket weave ordinary armor Strength 10 Mobility -5\n");
        ecs::load_gear_rules(rules);
        const auto& m = ecs::gear_rules().mods;
        ecs::ItemDef boots; boots.kind = ecs::ItemKind::Armor; boots.equip_slot = "feet";
        ecs::ItemDef hood = boots; hood.equip_slot = "head";
        check("behaviour mod: fits only its slot, counts as a trait; a weave still counts as stats",
              ecs::matches_socket(m.at("spring"), boots) && !ecs::matches_socket(m.at("spring"), hood) &&
              ecs::behaviour_mod(m.at("spring")) && !ecs::behaviour_mod(m.at("weave")) && ecs::matches_socket(m.at("weave"), hood));
        ecs::gear_rules() = {};
    }
    {   // Stacking gear rules: `stack` counts to a cap, `per` scales by the count, `clear` resets it.
        std::istringstream rules("when ramp gun_hit - - 0 stack ramp 3\nwhen ramp direct - - 0 per ramp .1\nwhen ramp miss - - 0 clear ramp 0\n");
        ecs::load_gear_rules(rules);
        ecs::World w; auto e = w.create(); ecs::GameplayTags tags; tags.add("gear.ramp"); w.add<ecs::GameplayTags>(e, tags);
        for (int i = 0; i < 5; ++i) ecs::gear_signal(w, e, "gun_hit", ecs::null_entity, nullptr);
        const float capped = ecs::gear_signal(w, e, "direct", ecs::null_entity, nullptr);
        check("gear 'active' query lists a stack for a HUD", ecs::gear_action(w, e, "active", -1, "") == "ramp x3");
        ecs::gear_signal(w, e, "miss", ecs::null_entity, nullptr);
        const float reset = ecs::gear_signal(w, e, "direct", ecs::null_entity, nullptr);
        check("stacking gear rule: five hits cap at three stacks (x1.3), a miss resets to x1", std::abs(capped - 1.3f) < 1e-4f && reset == 1.0f);
        ecs::gear_rules() = {};
    }
    {   // A trade-off mod (gameplay_gear_rules.h): several `field points` pairs, ratings kept in 0..100.
        std::istringstream rules("socket tape ordinary weapon Handling 20 Stability -10\nsocket lens ordinary gun Range 8\n");
        ecs::load_gear_rules(rules);
        ecs::WeaponDef d; d.ratings = {{"Handling", "draw", 90, 1.0f, 0.5f}, {"Stability", "recoil", 5, 4.0f, 2.0f}, {"Range", "range", 50, 10.0f, 110.0f}};
        ecs::socket_ratings(d, {"tape", "lens"});
        check("trade-off mod: +20 Handling (capped at 100), -10 Stability (floored at 0), single-pair mod still works",
              d.ratings[0].points == 100 && d.ratings[1].points == 0 && d.ratings[2].points == 58);
        ecs::gear_rules() = {};
    }
    {   // Two-band stat curves (project_stat_rules.h): primary 0-100, overflow 100-200.
        std::istringstream rules("curve Recharge Discipline 0 100 150\ncurve Damage Discipline 100 200 80\ncurve Bad Discipline 5 5 9\n");
        ecs::load_stat_rules(rules);
        struct A { float v; float get(const std::string&) const { return v; } };
        const float pts[] = {0, 99, 100, 101, 150, 199, 200, 201};
        const float rech[] = {0, 148.5f, 150, 150, 150, 150, 150, 150};
        const float dmg[] = {0, 0, 0, 0.8f, 40, 79.2f, 80, 80};
        bool ok = true;
        for (int i = 0; i < 8; ++i) {
            A at{pts[i]};
            ok = ok && std::abs(ecs::stat_curve(&at, "Recharge") - rech[i]) < 1e-3f &&
                 std::abs(ecs::stat_curve(&at, "Damage") - dmg[i]) < 1e-3f;
        }
        A any{50};
        check("stat curves: both bands correct at 0/99/100/101/150/199/200/201 points", ok);
        check("stat curves: a zero-width band is refused, an unknown key gives 0",
              ecs::stat_curve(&any, "Bad") == 0 && ecs::stat_curve(&any, "Nope") == 0);
        ecs::project_stats() = {};
    }

    if (g_fail == 0) { std::cout << "gameplay_check: ALL OK\n"; return 0; }
    std::cout << "gameplay_check: " << g_fail << " FAILED\n";
    return 1;
}
