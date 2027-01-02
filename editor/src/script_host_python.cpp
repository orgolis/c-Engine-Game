// ============================================================
// Python script backend — pocketpy embedding (Stage 12)
// ============================================================
//
// Each ScriptInstance owns its own pocketpy VM: module-level globals are the
// script's per-entity state, and hot reload = throw the VM away and re-exec
// the file. The `engine` module marshals onto the shared ScriptApi table.
//
// pocketpy's native functions are captureless (PyVar(*)(VM*, ArgsView)), so
// the current ScriptApi pointer is published through a file-static before
// every exec/call. The editor is single-threaded, so this is safe.
//
// This is the ONLY translation unit that includes pocketpy.h.

#include "script_system.h"

#include "playtest/chance.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include <pocketpy.h>
#include <cstdint>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace schizo::editor {

namespace {

const ScriptApi* g_api = nullptr;   // published around every VM entry
std::string      g_py_err;          // collects the VM's stderr (error reports)

void stderr_hook(const char* buf, int size) {
    g_py_err.append(buf, static_cast<size_t>(size));
}

// -- small marshalling helpers ------------------------------------------------
pkpy::PyVar vec3_tuple(pkpy::VM* vm, const float v[3]) {
    pkpy::Tuple t(VAR(static_cast<pkpy::f64>(v[0])),
                  VAR(static_cast<pkpy::f64>(v[1])),
                  VAR(static_cast<pkpy::f64>(v[2])));
    return VAR(std::move(t));
}
float farg(pkpy::VM* vm, pkpy::PyVar v) { return static_cast<float>(CAST_F(v)); }
uint32_t earg(pkpy::VM* vm, pkpy::PyVar v) { return static_cast<uint32_t>(CAST(pkpy::i64, v)); }
std::string sarg(pkpy::VM* vm, pkpy::PyVar v);
/// A list, a line for each; or a text that has its lines already.
std::string lines_arg(pkpy::VM* vm, pkpy::PyVar v) {
    if (!pkpy::is_type(v, vm->tp_list)) return sarg(vm, v);
    std::string all;
    for (const pkpy::PyVar& one : CAST(pkpy::List&, v)) {
        std::string line(vm->py_str(one).sv());
        std::replace(line.begin(), line.end(), '\n', ' ');
        all += line + '\n';
    }
    return all;
}
std::string sarg(pkpy::VM* vm, pkpy::PyVar v) {
    pkpy::Str s = CAST(pkpy::Str&, v);
    return std::string(s.data, static_cast<size_t>(s.size));
}

// -- functions that need no more than their arguments -------------------------
template <class T> struct Given {
    T value;
    Given(pkpy::VM* vm, pkpy::PyVar v) {
        if constexpr (std::is_same_v<T, bool>) value = vm->py_bool(v);
        else if constexpr (std::is_floating_point_v<T>) value = farg(vm, v);
        else value = static_cast<T>(CAST(pkpy::i64, v));
    }
    T get() const { return value; }
};
template <> struct Given<const char*> {
    std::string value;
    Given(pkpy::VM* vm, pkpy::PyVar v) : value(sarg(vm, v)) {}
    const char* get() const { return value.c_str(); }
};
template <class R> pkpy::PyVar given_back(pkpy::VM* vm, R r) {
    if constexpr (std::is_same_v<R, bool>) return VAR(r);
    else if constexpr (std::is_floating_point_v<R>) return VAR(static_cast<pkpy::f64>(r));
    else return VAR(static_cast<pkpy::i64>(r));
}

template <auto Member, class F> struct Call;
/// Numbers, switches and texts in; nothing or one of them back.
template <auto Member, class R, class... A> struct Call<Member, R (*)(void*, A...)> {
    template <size_t... I> static pkpy::PyVar run(pkpy::VM* vm, pkpy::ArgsView args, std::index_sequence<I...>) {
        const auto fn = g_api ? g_api->*Member : nullptr;
        if constexpr (std::is_void_v<R>) {
            if (fn) fn(g_api->ctx, Given<A>(vm, args[int(I)]).get()...);
            return vm->None;
        } else {
            return given_back<R>(vm, fn ? fn(g_api->ctx, Given<A>(vm, args[int(I)]).get()...) : R{});
        }
    }
    static pkpy::PyVar call(pkpy::VM* vm, pkpy::ArgsView args) { return run(vm, args, std::index_sequence_for<A...>{}); }
};
/// Binds ScriptApi's `Member` as `text` says it, "name(a: int) -> bool".
template <auto Member> void bind_plain(pkpy::VM* vm, pkpy::PyVar mod, const char* text) {
    using F = std::remove_reference_t<decltype(std::declval<ScriptApi&>().*Member)>;
    vm->bind(mod, text, &Call<Member, F>::call);
}
int iarg(pkpy::VM* vm, pkpy::PyVar v) { return static_cast<int>(CAST(pkpy::i64, v)); }

/// One of the last frame's events: (name, instigator, target, value, param). False past the end.
bool event_at(pkpy::VM* vm, int index, std::string& name, pkpy::Tuple& out) {
    char n[128] = {0}, p[256] = {0};
    unsigned by = 0, to = 0;
    float value = 0.0f;
    if (!g_api || !g_api->event_get || !g_api->event_get(g_api->ctx, index, n, sizeof n, &by, &to, &value, p, sizeof p)) return false;
    name = n;
    out[0] = VAR(name);
    out[1] = VAR(static_cast<pkpy::i64>(by));
    out[2] = VAR(static_cast<pkpy::i64>(to));
    out[3] = VAR(static_cast<pkpy::f64>(value));
    out[4] = VAR(std::string(p));
    return true;
}

/// The events, the menus, the settings, the gear, ...: what a game's own rules are made of.
void bind_game(pkpy::VM* vm, pkpy::PyVar mod) {
    // ---- events ----
    bind_plain<&ScriptApi::event_count>(vm, mod, "event_count() -> int");
    vm->bind(mod, "event_get(index: int)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        std::string name;
        pkpy::Tuple one(5);
        if (!event_at(vm, iarg(vm, args[0]), name, one)) return vm->None;
        return VAR(std::move(one));
    });
    vm->bind(mod, "events(name: str = '') -> list", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const std::string wanted = sarg(vm, args[0]);
        pkpy::List all;
        const int count = g_api && g_api->event_count ? g_api->event_count(g_api->ctx) : 0;
        for (int i = 0; i < count; ++i) {
            std::string name;
            pkpy::Tuple one(5);
            if (event_at(vm, i, name, one) && (wanted.empty() || wanted == name)) all.push_back(VAR(std::move(one)));
        }
        return VAR(std::move(all));
    });
    vm->bind(mod, "event_segment(index: int)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float a[3]{}, b[3]{};
        if (!g_api || !g_api->event_segment || !g_api->event_segment(g_api->ctx, iarg(vm, args[0]), a, b)) return vm->None;
        return VAR(pkpy::Tuple(vec3_tuple(vm, a), vec3_tuple(vm, b)));
    });
    bind_plain<&ScriptApi::event_prior_status>(vm, mod, "event_prior_status(index: int, status: str) -> int");

    // ---- messages and menus ----
    bind_plain<&ScriptApi::show_message>(vm, mod, "show_message(text: str, seconds: float = 3.0) -> None");
    bind_plain<&ScriptApi::ui_show>(vm, mod, "ui_show(path: str) -> bool");
    bind_plain<&ScriptApi::ui_hide>(vm, mod, "ui_hide(path: str) -> None");
    bind_plain<&ScriptApi::ui_shown>(vm, mod, "ui_shown(path: str) -> bool");
    bind_plain<&ScriptApi::ui_set_text>(vm, mod, "ui_set_text(path: str, id: str, text: str) -> bool");
    bind_plain<&ScriptApi::ui_selected>(vm, mod, "ui_selected(path: str, id: str) -> int");
    vm->bind(mod, "ui_set_color(path: str, id: str, r: float, g: float, b: float, a: float = 1.0) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float c[4] = {farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4]), farg(vm, args[5])};
        return VAR(g_api && g_api->ui_set_color &&
                   g_api->ui_set_color(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str(), c));
    });
    bind_plain<&ScriptApi::set_game_paused>(vm, mod, "set_game_paused(paused: bool) -> None");
    bind_plain<&ScriptApi::quit_game>(vm, mod, "quit_game() -> None");

    // ---- controls and settings ----
    bind_plain<&ScriptApi::action_down>(vm, mod, "action_down(action: str) -> bool");
    bind_plain<&ScriptApi::rebind_action>(vm, mod, "rebind_action(action: str) -> None");
    bind_plain<&ScriptApi::reset_controls>(vm, mod, "reset_controls() -> None");
    vm->bind(mod, "key_for_action(action: str) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char out[128] = {0};
        if (g_api && g_api->key_for_action) g_api->key_for_action(g_api->ctx, sarg(vm, args[0]).c_str(), out, sizeof out);
        return VAR(std::string(out));
    });
    bind_plain<&ScriptApi::set_setting>(vm, mod, "set_setting(name: str, value: str) -> bool");
    vm->bind(mod, "get_setting(name: str) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char out[256] = {0};
        if (g_api && g_api->get_setting) g_api->get_setting(g_api->ctx, sarg(vm, args[0]).c_str(), out, sizeof out);
        return VAR(std::string(out));
    });
    vm->bind(mod, "next_setting(name: str) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char out[256] = {0};
        if (g_api && g_api->next_setting) g_api->next_setting(g_api->ctx, sarg(vm, args[0]).c_str(), out, sizeof out);
        return VAR(std::string(out));
    });

    // ---- skills, things, gear: a place in a row counts from 0; what gives (id, name) gives None for an empty one ----
    bind_plain<&ScriptApi::set_skill_tree>(vm, mod, "set_skill_tree(e: int, tree: str) -> bool");
    bind_plain<&ScriptApi::add_skill_points>(vm, mod, "add_skill_points(e: int, points: int) -> None");
    bind_plain<&ScriptApi::skill_state>(vm, mod, "skill_state(e: int, skill: str) -> int");
    bind_plain<&ScriptApi::skill_points>(vm, mod, "skill_points(e: int) -> int");
    vm->bind(mod, "item_in_slot(e: int, index: int)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char id[128] = {0}, name[128] = {0};
        int count = 0;
        if (!g_api || !g_api->item_in_slot ||
            !g_api->item_in_slot(g_api->ctx, earg(vm, args[0]), iarg(vm, args[1]), id, sizeof id, name, sizeof name, &count)) return vm->None;
        return VAR(pkpy::Tuple(VAR(std::string(id)), VAR(std::string(name)), VAR(count)));
    });
    bind_plain<&ScriptApi::use_item_at>(vm, mod, "use_item_at(e: int, index: int) -> bool");
    bind_plain<&ScriptApi::give_weapon>(vm, mod, "give_weapon(e: int, weapon: str) -> bool");
    bind_plain<&ScriptApi::select_weapon>(vm, mod, "select_weapon(e: int, index: int) -> bool");
    vm->bind(mod, "current_weapon(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char id[128] = {0};
        const int at = g_api && g_api->current_weapon ? g_api->current_weapon(g_api->ctx, earg(vm, args[0]), id, sizeof id) : -1;
        return VAR(pkpy::Tuple(VAR(at), VAR(std::string(id))));
    });
    bind_plain<&ScriptApi::stow_weapon>(vm, mod, "stow_weapon(e: int, index: int) -> bool");
    bind_plain<&ScriptApi::equip_weapon>(vm, mod, "equip_weapon(e: int, weapon: str, slot: int = -1) -> bool");
    bind_plain<&ScriptApi::set_weapon_slots>(vm, mod, "set_weapon_slots(e: int, count: int) -> None");
    vm->bind(mod, "weapon_in_slot(e: int, index: int)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char id[128] = {0}, name[128] = {0};
        if (!g_api || !g_api->weapon_in_slot ||
            !g_api->weapon_in_slot(g_api->ctx, earg(vm, args[0]), iarg(vm, args[1]), id, sizeof id, name, sizeof name)) return vm->None;
        return VAR(pkpy::Tuple(VAR(std::string(id)), VAR(std::string(name))));
    });
    bind_plain<&ScriptApi::unequip_item>(vm, mod, "unequip_item(e: int, slot: str) -> bool");
    vm->bind(mod, "equipped_item(e: int, slot: str)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char id[128] = {0}, name[128] = {0};
        if (!g_api || !g_api->equipped_item ||
            !g_api->equipped_item(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), id, sizeof id, name, sizeof name)) return vm->None;
        return VAR(pkpy::Tuple(VAR(std::string(id)), VAR(std::string(name))));
    });
    vm->bind(mod, "gear_action(e: int, command: str, index: int, argument: str = '') -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char out[512] = {0};
        if (g_api && g_api->gear_action)
            g_api->gear_action(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), iarg(vm, args[2]), sarg(vm, args[3]).c_str(), out, sizeof out);
        return VAR(std::string(out));
    });
    bind_plain<&ScriptApi::equip_ability>(vm, mod, "equip_ability(e: int, known_index: int, slot: int) -> bool");
    bind_plain<&ScriptApi::ability_label>(vm, mod, "ability_label(ability: str, label: str) -> bool");
    bind_plain<&ScriptApi::held_weapon_value>(vm, mod, "held_weapon_value(e: int, key: str) -> float");
    bind_plain<&ScriptApi::modify_weapon_rating>(vm, mod, "modify_weapon_rating(e: int, label: str, points: int, seconds: float) -> None");

    // ---- fighting ----
    bind_plain<&ScriptApi::combat_owner>(vm, mod, "combat_owner(e: int) -> int");
    vm->bind(mod, "nearby_combatants(caster: int, x: float, y: float, z: float, radius: float, allies: bool = False) -> list",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
        unsigned ids[64] = {};
        const int n = g_api && g_api->nearby_combatants
                          ? g_api->nearby_combatants(g_api->ctx, earg(vm, args[0]), p, farg(vm, args[4]), vm->py_bool(args[5]), ids, int(std::size(ids))) : 0;
        pkpy::List all;
        for (int i = 0; i < n; ++i) all.push_back(VAR(static_cast<pkpy::i64>(ids[i])));
        return VAR(std::move(all));
    });
    bind_plain<&ScriptApi::apply_ability_hit>(vm, mod, "apply_ability_hit(caster: int, target: int, ability: str, scale: float = 1.0) -> float");
    bind_plain<&ScriptApi::damage_poise>(vm, mod, "damage_poise(target: int, by: int, amount: float) -> None");
    bind_plain<&ScriptApi::set_damage_receiver>(vm, mod, "set_damage_receiver(part: int, owner: int, multiplier: float = 1.0) -> bool");
    bind_plain<&ScriptApi::report_shot_paths>(vm, mod, "report_shot_paths(on: bool) -> None");
    bind_plain<&ScriptApi::attribute_max>(vm, mod, "attribute_max(e: int, name: str) -> float");
    bind_plain<&ScriptApi::recharge_energy>(vm, mod, "recharge_energy(e: int, kind: str, amount: float) -> None");
    bind_plain<&ScriptApi::status_shield>(vm, mod, "status_shield(e: int, status: str) -> float");
    vm->bind(mod, "status_info(e: int, status: str) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        unsigned by = 0;
        float left = 0.0f;
        const int stacks = g_api && g_api->status_info ? g_api->status_info(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), &by, &left) : 0;
        return VAR(pkpy::Tuple(VAR(stacks), VAR(static_cast<pkpy::i64>(by)), VAR(static_cast<pkpy::f64>(left))));
    });
    bind_plain<&ScriptApi::edit_status>(vm, mod, "edit_status(e: int, status: str, stacks: int, seconds: float = 0.0, delay: float = 0.0) -> None");
    vm->bind(mod, "melee_attack(e: int)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char move[128] = {0};
        float hit[2]{};
        if (!g_api || !g_api->melee_attack || !g_api->melee_attack(g_api->ctx, earg(vm, args[0]), move, sizeof move, hit)) return vm->None;
        return VAR(pkpy::Tuple(VAR(std::string(move)), VAR(static_cast<pkpy::f64>(hit[0])), VAR(static_cast<pkpy::f64>(hit[1]))));
    });
    bind_plain<&ScriptApi::camera_target>(vm, mod, "camera_target(e: int, range: float) -> int");

    // ---- the world: effects, weather, grass, bones ----
    vm->bind(mod, "biome_at(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char name[128] = {0};
        float weight = 0.0f;
        const int at = g_api && g_api->biome_at ? g_api->biome_at(g_api->ctx, earg(vm, args[0]), name, sizeof name, &weight) : -1;
        return VAR(pkpy::Tuple(VAR(at), VAR(std::string(name)), VAR(static_cast<pkpy::f64>(weight))));
    });
    vm->bind(mod, "spawn_effect(effect: str, x: float, y: float, z: float, dx: float = 0.0, dy: float = 1.0, dz: float = 0.0, scale: float = 1.0, reach: float = 0.0) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
        const float d[3] = {farg(vm, args[4]), farg(vm, args[5]), farg(vm, args[6])};
        return VAR(g_api && g_api->spawn_effect &&
                   g_api->spawn_effect(g_api->ctx, sarg(vm, args[0]).c_str(), p, d, farg(vm, args[7]), farg(vm, args[8])));
    });
    vm->bind(mod, "viewer_effect(viewer: int, effect: str, x: float, y: float, z: float, dx: float = 0.0, dy: float = 1.0, dz: float = 0.0, scale: float = 1.0, reach: float = 0.0) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4])};
        const float d[3] = {farg(vm, args[5]), farg(vm, args[6]), farg(vm, args[7])};
        if (g_api && g_api->viewer_effect)
            g_api->viewer_effect(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), p, d, farg(vm, args[8]), farg(vm, args[9]));
        return vm->None;
    });
    vm->bind(mod, "spawn_mesh(path: str, x: float, y: float, z: float, scale: float = 1.0) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
        return VAR(static_cast<pkpy::i64>(g_api && g_api->spawn_mesh
                                              ? g_api->spawn_mesh(g_api->ctx, sarg(vm, args[0]).c_str(), p, farg(vm, args[4])) : 0u));
    });
    bind_plain<&ScriptApi::set_environment>(vm, mod, "set_environment(darkness: float, whiteout: float) -> None");
    bind_plain<&ScriptApi::set_wind>(vm, mod, "set_wind(x: float, z: float, strength: float, gusts: float = 0.5) -> None");
    vm->bind(mod, "foliage_push(x: float, y: float, z: float, radius: float, seconds: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
        if (g_api && g_api->foliage_push) g_api->foliage_push(g_api->ctx, p, farg(vm, args[3]), farg(vm, args[4]));
        return vm->None;
    });
    vm->bind(mod, "set_bone_rotation(e: int, bone: str, x: float, y: float, z: float) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float d[3] = {farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4])};
        return VAR(g_api && g_api->set_bone_rotation &&
                   g_api->set_bone_rotation(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), d));
    });
    vm->bind(mod, "bone_point(e: int, bone: str, x: float, y: float, z: float)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float m[3] = {farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4])};
        float p[3]{};
        if (!g_api || !g_api->bone_point || !g_api->bone_point(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), m, p)) return vm->None;
        return vec3_tuple(vm, p);
    });
}

// -- the `engine` module ------------------------------------------------------
void build_engine_module(pkpy::VM* vm) {
    pkpy::PyVar mod = vm->new_module("engine");

    vm->bind(mod, "log(msg: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->log) {
            pkpy::Str s = CAST(pkpy::Str&, args[0]);
            std::string msg(s.data, static_cast<size_t>(s.size));
            g_api->log(g_api->ctx, msg.c_str());
        }
        return vm->None;
    });
    vm->bind(mod, "dt() -> float", [](pkpy::VM* vm, pkpy::ArgsView) {
        return VAR(static_cast<pkpy::f64>(g_api ? g_api->dt : 0.0f));
    });
    vm->bind(mod, "time() -> float", [](pkpy::VM* vm, pkpy::ArgsView) {
        return VAR(static_cast<pkpy::f64>(g_api ? g_api->time : 0.0));
    });

    // ---- entities / transforms ----
    vm->bind(mod, "find(name: str) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 id = 0;
        if (g_api && g_api->find_entity) {
            pkpy::Str s = CAST(pkpy::Str&, args[0]);
            std::string name(s.data, static_cast<size_t>(s.size));
            id = g_api->find_entity(g_api->ctx, name.c_str());
        }
        return VAR(id);
    });
    vm->bind(mod, "get_position(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float v[3] = {0, 0, 0};
        if (g_api && g_api->get_position) g_api->get_position(g_api->ctx, earg(vm, args[0]), v);
        return vec3_tuple(vm, v);
    });
    vm->bind(mod, "set_position(e: int, x: float, y: float, z: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_position) {
            const float p[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->set_position(g_api->ctx, earg(vm, args[0]), p);
        }
        return vm->None;
    });
    vm->bind(mod, "get_rotation(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float v[3] = {0, 0, 0};
        if (g_api && g_api->get_rotation_euler) g_api->get_rotation_euler(g_api->ctx, earg(vm, args[0]), v);
        return vec3_tuple(vm, v);
    });
    vm->bind(mod, "set_rotation(e: int, x: float, y: float, z: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_rotation_euler) {
            const float r[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->set_rotation_euler(g_api->ctx, earg(vm, args[0]), r);
        }
        return vm->None;
    });
    vm->bind(mod, "get_scale(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float v[3] = {1, 1, 1};
        if (g_api && g_api->get_scale) g_api->get_scale(g_api->ctx, earg(vm, args[0]), v);
        return vec3_tuple(vm, v);
    });
    vm->bind(mod, "set_scale(e: int, x: float, y: float, z: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_scale) {
            const float s[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->set_scale(g_api->ctx, earg(vm, args[0]), s);
        }
        return vm->None;
    });

    // ---- input ----
    vm->bind(mod, "key_down(key: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool d = g_api && g_api->key_down &&
                       g_api->key_down(g_api->ctx, static_cast<int>(CAST(pkpy::i64, args[0])));
        return VAR(d);
    });
    vm->bind(mod, "mouse_down(button: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool d = g_api && g_api->mouse_down &&
                       g_api->mouse_down(g_api->ctx, static_cast<int>(CAST(pkpy::i64, args[0])));
        return VAR(d);
    });
    vm->bind(mod, "mouse_delta() -> tuple", [](pkpy::VM* vm, pkpy::ArgsView) {
        float d[2] = {0, 0};
        if (g_api && g_api->mouse_delta) g_api->mouse_delta(g_api->ctx, d);
        pkpy::Tuple t(VAR(static_cast<pkpy::f64>(d[0])), VAR(static_cast<pkpy::f64>(d[1])));
        return VAR(std::move(t));
    });

    // ---- spawn / destroy ----
    vm->bind(mod, "spawn_cube(x: float, y: float, z: float, size: float, r: float, g: float, b: float, dynamic: bool) -> int",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 id = 0;
        if (g_api && g_api->spawn_primitive) {
            const float p[3]    = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
            const float rgba[4] = {farg(vm, args[4]), farg(vm, args[5]), farg(vm, args[6]), 1.0f};
            id = g_api->spawn_primitive(g_api->ctx, 0, p, farg(vm, args[3]), rgba,
                                        CAST(bool, args[7]) ? 1 : 0);
        }
        return VAR(id);
    });
    vm->bind(mod, "spawn_sphere(x: float, y: float, z: float, size: float, r: float, g: float, b: float, dynamic: bool) -> int",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 id = 0;
        if (g_api && g_api->spawn_primitive) {
            const float p[3]    = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
            const float rgba[4] = {farg(vm, args[4]), farg(vm, args[5]), farg(vm, args[6]), 1.0f};
            id = g_api->spawn_primitive(g_api->ctx, 1, p, farg(vm, args[3]), rgba,
                                        CAST(bool, args[7]) ? 1 : 0);
        }
        return VAR(id);
    });
    vm->bind(mod, "open_scene(scene: str, beside: str = '') -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->open_scene &&
                        g_api->open_scene(g_api->ctx, std::string(CAST(pkpy::Str&, args[0]).sv()).c_str(),
                                          std::string(CAST(pkpy::Str&, args[1]).sv()).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "save_game(slot: str = 'quick') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->save_game && g_api->save_game(g_api->ctx, sarg(vm, args[0]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "load_game(slot: str = 'quick') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->load_game && g_api->load_game(g_api->ctx, sarg(vm, args[0]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "spawn_prefab(prefab: str, x: float, y: float, z: float, yaw: float) -> int",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 id = 0;
        if (g_api && g_api->spawn_prefab) {
            const float p[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            id = g_api->spawn_prefab(g_api->ctx, std::string(CAST(pkpy::Str&, args[0]).sv()).c_str(), p, farg(vm, args[4]));
        }
        return VAR(id);
    });
    vm->bind(mod, "watch_contacts(e: int, on: bool = True) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->watch_contacts && g_api->watch_contacts(g_api->ctx, earg(vm, args[0]), vm->py_bool(args[1]));
        return VAR(ok);
    });
    // Any setting of a component by name, "Light.Intensity": a number, a bool, a tuple of 3 (vector) or 4
    // (colour), a str; None when the object has none.
    vm->bind(mod, "get_property(e: int, property: str)", [](pkpy::VM* vm, pkpy::ArgsView args) -> pkpy::PyVar {
        float v[4] = {0, 0, 0, 1};
        char  text[1024] = {};
        const std::string name(CAST(pkpy::Str&, args[1]).sv());
        const int kind = g_api && g_api->get_property ? g_api->get_property(g_api->ctx, earg(vm, args[0]), name.c_str(), v, text, int(sizeof text)) : 0;
        switch (kind) {
        case 1: return VAR(double(v[0]));
        case 2: return VAR(v[0] != 0.0f);
        case 3: return VAR(pkpy::Tuple(VAR(double(v[0])), VAR(double(v[1])), VAR(double(v[2]))));
        case 4: return VAR(pkpy::Tuple(VAR(double(v[0])), VAR(double(v[1])), VAR(double(v[2])), VAR(double(v[3]))));
        case 5: return VAR(pkpy::Str(text));
        default: return vm->None;
        }
    });
    vm->bind(mod, "set_property(e: int, property: str, value) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float       v[4] = {0, 0, 0, 1};
        std::string text;
        const bool  is_text = pkpy::is_type(args[2], vm->tp_str);
        if (is_text) text = std::string(CAST(pkpy::Str&, args[2]).sv());
        else if (pkpy::is_type(args[2], vm->tp_tuple) || pkpy::is_type(args[2], vm->tp_list)) {
            const pkpy::List list = vm->py_list(args[2]);
            for (int i = 0; i < std::min(4, int(list.size())); ++i) v[i] = farg(vm, list[i]);
        } else if (args[2] == vm->True || args[2] == vm->False) v[0] = args[2] == vm->True ? 1.0f : 0.0f;
        else v[0] = farg(vm, args[2]);
        const std::string name(CAST(pkpy::Str&, args[1]).sv());
        const bool ok = g_api && g_api->set_property &&
                        g_api->set_property(g_api->ctx, earg(vm, args[0]), name.c_str(), is_text ? nullptr : v, is_text ? text.c_str() : nullptr);
        return VAR(ok);
    });
    vm->bind(mod, "destroy(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->destroy_entity) g_api->destroy_entity(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });

    // ---- physics ----
    vm->bind(mod, "set_velocity(e: int, x: float, y: float, z: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_velocity) {
            const float v[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->set_velocity(g_api->ctx, earg(vm, args[0]), v);
        }
        return vm->None;
    });
    vm->bind(mod, "add_impulse(e: int, x: float, y: float, z: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->add_impulse) {
            const float i[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->add_impulse(g_api->ctx, earg(vm, args[0]), i);
        }
        return vm->None;
    });
    vm->bind(mod, "place_ready(x: float, y: float, z: float, radius: float) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
        return VAR(!g_api || !g_api->place_ready || g_api->place_ready(g_api->ctx, p, farg(vm, args[3])));
    });
    vm->bind(mod, "raycast(ox: float, oy: float, oz: float, dx: float, dy: float, dz: float, max_dist: float) -> tuple",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool hit = false; float hp[3] = {0, 0, 0}; uint32_t he = 0;
        if (g_api && g_api->raycast) {
            const float o[3] = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
            const float d[3] = {farg(vm, args[3]), farg(vm, args[4]), farg(vm, args[5])};
            hit = g_api->raycast(g_api->ctx, o, d, farg(vm, args[6]), hp, &he);
        }
        pkpy::Tuple t(5);
        t[0] = VAR(hit);
        t[1] = VAR(static_cast<pkpy::f64>(hp[0]));
        t[2] = VAR(static_cast<pkpy::f64>(hp[1]));
        t[3] = VAR(static_cast<pkpy::f64>(hp[2]));
        t[4] = VAR(static_cast<pkpy::i64>(he));
        return VAR(std::move(t));
    });

    // ---- rendering ----
    vm->bind(mod, "set_color(e: int, r: float, g: float, b: float, a: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_color) {
            const float c[4] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4])};
            g_api->set_color(g_api->ctx, earg(vm, args[0]), c);
        }
        return vm->None;
    });
    vm->bind(mod, "set_emissive(e: int, r: float, g: float, b: float, intensity: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_emissive) {
            const float c[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
            g_api->set_emissive(g_api->ctx, earg(vm, args[0]), c, farg(vm, args[4]));
        }
        return vm->None;
    });

    // ---- audio ----
    vm->bind(mod, "audio_play(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->audio_play) g_api->audio_play(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });
    vm->bind(mod, "audio_stop(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->audio_stop) g_api->audio_stop(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });

    // ---- gameplay (G0–G4) ----
    vm->bind(mod, "get_attribute(e: int, name: str) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float r = 0.0f;
        if (g_api && g_api->get_attribute) r = g_api->get_attribute(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(static_cast<pkpy::f64>(r));
    });
    vm->bind(mod, "set_attribute(e: int, name: str, value: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_attribute) g_api->set_attribute(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2]));
        return vm->None;
    });
    vm->bind(mod, "adjust_attribute(e: int, name: str, delta: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->adjust_attribute) g_api->adjust_attribute(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2]));
        return vm->None;
    });
    vm->bind(mod, "has_tag(e: int, tag: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->has_tag && g_api->has_tag(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "add_tag(e: int, tag: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->add_tag) g_api->add_tag(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "remove_tag(e: int, tag: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->remove_tag) g_api->remove_tag(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "apply_damage(e: int, amount: float, type: str) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float r = 0.0f;
        if (g_api && g_api->apply_damage) r = g_api->apply_damage(g_api->ctx, earg(vm, args[0]), farg(vm, args[1]), sarg(vm, args[2]).c_str());
        return VAR(static_cast<pkpy::f64>(r));
    });
    vm->bind(mod, "apply_heal(e: int, attribute: str, amount: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->apply_heal) g_api->apply_heal(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2]));
        return vm->None;
    });
    vm->bind(mod, "activate_ability(e: int, index: int, target: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->activate_ability &&
                 g_api->activate_ability(g_api->ctx, earg(vm, args[0]), static_cast<int>(CAST(pkpy::i64, args[1])), earg(vm, args[2]));
        return VAR(r);
    });
    vm->bind(mod, "grant_xp(e: int, amount: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->grant_xp) g_api->grant_xp(g_api->ctx, earg(vm, args[0]), farg(vm, args[1]));
        return vm->None;
    });
    vm->bind(mod, "get_level(e: int) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = (g_api && g_api->get_level) ? g_api->get_level(g_api->ctx, earg(vm, args[0])) : 0;
        return VAR(r);
    });
    vm->bind(mod, "unlock_skill(e: int, node_id: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->unlock_skill && g_api->unlock_skill(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "send_state_event(e: int, event: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->send_state_event && g_api->send_state_event(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "in_state(e: int, state: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->in_state && g_api->in_state(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "add_item(e: int, def_id: str, qty: int) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = (g_api && g_api->add_item) ? g_api->add_item(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), static_cast<int>(CAST(pkpy::i64, args[2]))) : 0;
        return VAR(r);
    });
    // ---- quests, recipes, shops, money ----
    vm->bind(mod, "start_quest(e: int, quest: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->start_quest && g_api->start_quest(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "drop_quest(e: int, quest: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->drop_quest && g_api->drop_quest(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    // 0 not begun, 1 under way, 2 done.
    vm->bind(mod, "quest_state(e: int, quest: str) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = g_api && g_api->quest_state ? g_api->quest_state(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()) : 0;
        return VAR(r);
    });
    vm->bind(mod, "craft(e: int, recipe: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->craft_item && g_api->craft_item(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    // A count below 0 sells.
    vm->bind(mod, "trade(e: int, vendor: int, item: str, count: int = 1) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->trade &&
                        g_api->trade(g_api->ctx, earg(vm, args[0]), earg(vm, args[1]), sarg(vm, args[2]).c_str(), static_cast<int>(CAST(pkpy::i64, args[3])));
        return VAR(ok);
    });
    vm->bind(mod, "money(e: int, currency: str = 'Gold') -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const double r = g_api && g_api->money ? g_api->money(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()) : 0.0;
        return VAR(r);
    });
    vm->bind(mod, "change_money(e: int, amount: float, currency: str = 'Gold') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->change_money && g_api->change_money(g_api->ctx, earg(vm, args[0]), farg(vm, args[1]), sarg(vm, args[2]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "deal_with(e: int, other: int = 0) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->deal_with && g_api->deal_with(g_api->ctx, earg(vm, args[0]), earg(vm, args[1]));
        return VAR(ok);
    });
    vm->bind(mod, "build(e: int, building: str, x: float, y: float, z: float, yaw: float = 0.0) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[2]), farg(vm, args[3]), farg(vm, args[4])};
        pkpy::i64 id = g_api && g_api->build ? g_api->build(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), p, farg(vm, args[5])) : 0;
        return VAR(id);
    });
    vm->bind(mod, "take_down(e: int, building: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->take_down && g_api->take_down(g_api->ctx, earg(vm, args[0]), earg(vm, args[1]));
        return VAR(ok);
    });
    vm->bind(mod, "enter_vehicle(e: int, vehicle: int = 0) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->enter_vehicle && g_api->enter_vehicle(g_api->ctx, earg(vm, args[0]), earg(vm, args[1]));
        return VAR(ok);
    });
    vm->bind(mod, "vehicle_speed(e: int) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const double v = g_api && g_api->vehicle_speed ? g_api->vehicle_speed(g_api->ctx, earg(vm, args[0])) : 0.0;
        return VAR(v);
    });
    vm->bind(mod, "start_race(e: int, track: str = '') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->start_race && g_api->start_race(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "race_state(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {   // (state, lap, gate, time, best lap)
        int lap = 0, gate = 0; float time = 0.0f, best = 0.0f;
        const int state = g_api && g_api->race_state ? g_api->race_state(g_api->ctx, earg(vm, args[0]), &lap, &gate, &time, &best) : 0;
        return VAR(pkpy::Tuple({VAR(state), VAR(lap), VAR(gate), VAR(double(time)), VAR(double(best))}));
    });
    vm->bind(mod, "standing(e: int, other: int) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {   // 0 enemies, 1 neutral, 2 friends
        const int v = g_api && g_api->standing ? g_api->standing(g_api->ctx, earg(vm, args[0]), earg(vm, args[1])) : 1;
        return VAR(v);
    });
    vm->bind(mod, "set_faction(e: int, faction: str = '') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->set_faction && g_api->set_faction(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "set_factions(a: str, b: str, standing: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->set_factions && g_api->set_factions(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str(), static_cast<int>(CAST(pkpy::i64, args[2])));
        return VAR(ok);
    });
    vm->bind(mod, "reputation(e: int, faction: str) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const double v = g_api && g_api->reputation ? g_api->reputation(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()) : 0.0;
        return VAR(v);
    });
    vm->bind(mod, "change_reputation(e: int, faction: str, points: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->change_reputation) g_api->change_reputation(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2]));
        return vm->None;
    });
    vm->bind(mod, "submit_score(board: str, e: int, value: float) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const int v = g_api && g_api->submit_score ? g_api->submit_score(g_api->ctx, sarg(vm, args[0]).c_str(), earg(vm, args[1]), farg(vm, args[2])) : 0;
        return VAR(v);
    });
    vm->bind(mod, "get_score(board: str, place: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {   // (name, value); ("", 0.0): nobody
        char name[96] = {}; float v = 0.0f;
        if (g_api && g_api->get_score) g_api->get_score(g_api->ctx, sarg(vm, args[0]).c_str(), static_cast<int>(CAST(pkpy::i64, args[1])), name, sizeof name, &v);
        pkpy::Tuple t(2);
        t[0] = VAR(std::string(name)); t[1] = VAR(static_cast<double>(v));
        return VAR(std::move(t));
    });
    vm->bind(mod, "chat_message(text: str, to: int = 0) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->chat_message) g_api->chat_message(g_api->ctx, earg(vm, args[1]), sarg(vm, args[0]).c_str());
        return vm->None;
    });
    vm->bind(mod, "player_name(e: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char name[96] = {};
        if (g_api && g_api->player_name) g_api->player_name(g_api->ctx, earg(vm, args[0]), name, sizeof name);
        return VAR(std::string(name));
    });
    vm->bind(mod, "social(e: int, what: str, arg: str = '') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->social && g_api->social(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), sarg(vm, args[2]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "ui_text(path: str, id: str) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char t[1024] = {};
        if (g_api && g_api->ui_text) g_api->ui_text(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str(), t, sizeof t);
        return VAR(std::string(t));
    });
    vm->bind(mod, "play_cutscene(file: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->play_cutscene && g_api->play_cutscene(g_api->ctx, sarg(vm, args[0]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "skip_cutscene() -> None", [](pkpy::VM* vm, pkpy::ArgsView) {
        if (g_api && g_api->skip_cutscene) g_api->skip_cutscene(g_api->ctx);
        return vm->None;
    });
    vm->bind(mod, "cutscene_plays() -> bool", [](pkpy::VM* vm, pkpy::ArgsView) {
        const bool now = g_api && g_api->cutscene_plays && g_api->cutscene_plays(g_api->ctx);
        return VAR(now);
    });
    vm->bind(mod, "start_talk(e: int, other: int = 0, dialogue: str = '') -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->start_talk && g_api->start_talk(g_api->ctx, earg(vm, args[0]), earg(vm, args[1]), sarg(vm, args[2]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "end_talk(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->end_talk) g_api->end_talk(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });
    vm->bind(mod, "talk_line(e: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char t[256] = {};
        if (g_api && g_api->talk_line) g_api->talk_line(g_api->ctx, earg(vm, args[0]), t, sizeof t);
        return VAR(std::string(t));
    });
    vm->bind(mod, "map_marker(e: int, name: str = '', icon: str = '', r: float = 1.0, g: float = 0.8, b: float = 0.3) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->map_marker && g_api->map_marker(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), sarg(vm, args[2]).c_str(),
                                                                       farg(vm, args[3]), farg(vm, args[4]), farg(vm, args[5]));
        return VAR(ok);
    });
    vm->bind(mod, "map_unmark(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->map_unmark) g_api->map_unmark(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });
    vm->bind(mod, "show_notice(text: str, icon: str = '') -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->show_notice) g_api->show_notice(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "agent_behave(e: int, behavior: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool ok = g_api && g_api->agent_behave && g_api->agent_behave(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(ok);
    });
    vm->bind(mod, "agent_step(e: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char b[128] = {};
        if (g_api && g_api->agent_step) g_api->agent_step(g_api->ctx, earg(vm, args[0]), b, sizeof b);
        return VAR(pkpy::Str(b));
    });
    vm->bind(mod, "item_count(e: int, def_id: str) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = (g_api && g_api->item_count) ? g_api->item_count(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()) : 0;
        return VAR(r);
    });
    vm->bind(mod, "equip_item(e: int, def_id: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->equip_item && g_api->equip_item(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "use_item(e: int, def_id: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->use_item && g_api->use_item(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "interact(e: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->interact && g_api->interact(g_api->ctx, earg(vm, args[0]));
        return VAR(r);
    });
    vm->bind(mod, "fire_weapon(e: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->fire_weapon && g_api->fire_weapon(g_api->ctx, earg(vm, args[0]));
        return VAR(r);
    });
    vm->bind(mod, "reload_weapon(e: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->reload_weapon && g_api->reload_weapon(g_api->ctx, earg(vm, args[0]));
        return VAR(r);
    });
    vm->bind(mod, "drive(e: int, throttle: float, steer: float, brake: bool, boost: bool) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->drive)
            g_api->drive(g_api->ctx, earg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2]),
                         CAST(bool, args[3]) ? 1 : 0, CAST(bool, args[4]) ? 1 : 0);
        return vm->None;
    });
    vm->bind(mod, "toggle_flashlight(e: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool r = g_api && g_api->toggle_flashlight && g_api->toggle_flashlight(g_api->ctx, earg(vm, args[0]));
        return VAR(r);
    });

    // ---- script public parameters (Stage 12 script fields) ----
    vm->bind(mod, "get_param_float(e: int, name: str, default: float) -> float",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        float def = farg(vm, args[2]);
        float r = (g_api && g_api->get_param_float)
                  ? g_api->get_param_float(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), def) : def;
        return VAR(static_cast<pkpy::f64>(r));
    });
    vm->bind(mod, "get_param_int(e: int, name: str, default: int) -> int",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        int def = static_cast<int>(CAST(pkpy::i64, args[2]));
        int r = (g_api && g_api->get_param_int)
                ? g_api->get_param_int(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), def) : def;
        return VAR(static_cast<pkpy::i64>(r));
    });
    vm->bind(mod, "get_param_bool(e: int, name: str, default: bool) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        int def = CAST(bool, args[2]) ? 1 : 0;
        bool r = (g_api && g_api->get_param_bool)
                 ? g_api->get_param_bool(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), def) : (def != 0);
        return VAR(r);
    });
    vm->bind(mod, "get_param_str(e: int, name: str, default: str) -> str",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        std::string def = sarg(vm, args[2]);
        char buf[256];
        if (g_api && g_api->get_param_string)
            g_api->get_param_string(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(),
                                    buf, static_cast<int>(sizeof buf), def.c_str());
        else
            std::snprintf(buf, sizeof buf, "%s", def.c_str());
        return VAR(pkpy::Str(buf));
    });

    // ---- world flags + events (bridge to the scene logic graph) ----
    vm->bind(mod, "get_flag(key: str) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = (g_api && g_api->get_flag) ? g_api->get_flag(g_api->ctx, sarg(vm, args[0]).c_str()) : 0;
        return VAR(r);
    });
    vm->bind(mod, "set_flag(key: str, value: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_flag)
            g_api->set_flag(g_api->ctx, sarg(vm, args[0]).c_str(), static_cast<int>(CAST(pkpy::i64, args[1])));
        return vm->None;
    });
    vm->bind(mod, "emit_event(name: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->emit_event) g_api->emit_event(g_api->ctx, sarg(vm, args[0]).c_str());
        return vm->None;
    });

    // ---- editor extensions (Phase 4.8) ----
    // Null for gameplay scripts, so calling these from one is a clean no-op
    // rather than a crash -- the table simply has no editor entries filled.
    vm->bind(mod, "register_command(title: str, category: str, token: str) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->register_command)
            g_api->register_command(g_api->ctx, sarg(vm, args[0]).c_str(),
                                    sarg(vm, args[1]).c_str(), sarg(vm, args[2]).c_str());
        return vm->None;
    });
    vm->bind(mod, "run_command(title: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool r = (g_api && g_api->run_command)
                     ? g_api->run_command(g_api->ctx, sarg(vm, args[0]).c_str()) : false;
        return VAR(r);
    });
    vm->bind(mod, "selected_entity() -> int", [](pkpy::VM* vm, pkpy::ArgsView) {
        pkpy::i64 r = (g_api && g_api->selected_entity) ? g_api->selected_entity(g_api->ctx) : 0;
        return VAR(r);
    });
    vm->bind(mod, "select_entity(e: int) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->select_entity) g_api->select_entity(g_api->ctx, earg(vm, args[0]));
        return vm->None;
    });
    vm->bind(mod, "entity_count() -> int", [](pkpy::VM* vm, pkpy::ArgsView) {
        pkpy::i64 r = (g_api && g_api->entity_count) ? g_api->entity_count(g_api->ctx) : 0;
        return VAR(r);
    });
    vm->bind(mod, "entity_at(index: int) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        pkpy::i64 r = (g_api && g_api->entity_at)
                    ? g_api->entity_at(g_api->ctx, static_cast<int>(CAST(pkpy::i64, args[0]))) : 0;
        return VAR(r);
    });
    vm->bind(mod, "entity_name(e: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char buf[128];
        buf[0] = 0;
        if (g_api && g_api->entity_name)
            g_api->entity_name(g_api->ctx, earg(vm, args[0]), buf, static_cast<int>(sizeof buf));
        return VAR(pkpy::Str(buf));
    });
    vm->bind(mod, "set_status(msg: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->set_status) g_api->set_status(g_api->ctx, sarg(vm, args[0]).c_str());
        return vm->None;
    });

    // ---- windows, menus, Inspector sections, importers of an extension (0.9.71) ----
    vm->bind(mod, "register_panel(title: str, token: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->register_panel) g_api->register_panel(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "register_menu(path: str, token: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->register_menu) g_api->register_menu(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "register_section(component: str, title: str, token: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->register_section)
            g_api->register_section(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str(), sarg(vm, args[2]).c_str());
        return vm->None;
    });
    vm->bind(mod, "register_importer(endings: str, token: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->register_importer) g_api->register_importer(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "import_source() -> str", [](pkpy::VM* vm, pkpy::ArgsView) {
        char path[1024] = {0};
        if (g_api && g_api->import_source) g_api->import_source(g_api->ctx, path, sizeof path);
        return VAR(std::string(path));
    });
    vm->bind(mod, "read_file(path: str)", [](pkpy::VM* vm, pkpy::ArgsView args) -> pkpy::PyVar {   // None: cannot be read
        const std::string path = sarg(vm, args[0]);
        const int size = g_api && g_api->read_file ? g_api->read_file(g_api->ctx, path.c_str(), nullptr, 0) : -1;
        if (size < 0) return vm->None;
        std::string text(static_cast<std::size_t>(size) + 1, '\0');
        const int got = g_api->read_file(g_api->ctx, path.c_str(), text.data(), size + 1);
        if (got < 0) return vm->None;
        text.resize(static_cast<std::size_t>(std::min(got, size)));
        return VAR(text);
    });
    vm->bind(mod, "write_file(path: str, text: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const std::string text = sarg(vm, args[1]);
        const bool ok = g_api && g_api->write_file && g_api->write_file(g_api->ctx, sarg(vm, args[0]).c_str(), text.data(), static_cast<int>(text.size()));
        return VAR(ok);
    });
    vm->bind(mod, "rename_entity(e: int, name: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->rename_entity) g_api->rename_entity(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    // The parts of a window. One that has a value takes it and gives it back as it is now.
    vm->bind(mod, "panel_text(text: str, style: str = '') -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->panel_text) g_api->panel_text(g_api->ctx, sarg(vm, args[0]).c_str(), sarg(vm, args[1]).c_str());
        return vm->None;
    });
    vm->bind(mod, "panel_button(label: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool r = g_api && g_api->panel_button && g_api->panel_button(g_api->ctx, sarg(vm, args[0]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "panel_checkbox(label: str, value: bool) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        bool v = CAST(bool, args[1]);
        if (g_api && g_api->panel_checkbox) g_api->panel_checkbox(g_api->ctx, sarg(vm, args[0]).c_str(), &v);
        return VAR(v);
    });
    vm->bind(mod, "panel_number(label: str, value: float, lowest: float = 0.0, highest: float = 0.0) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) -> pkpy::PyVar {
        float v = farg(vm, args[1]);
        // (What was not changed goes back as it came: a float of C++ has fewer digits than one of Python.)
        if (!g_api || !g_api->panel_number || !g_api->panel_number(g_api->ctx, sarg(vm, args[0]).c_str(), &v, farg(vm, args[2]), farg(vm, args[3]))) return args[1];
        return VAR(static_cast<pkpy::f64>(v));
    });
    vm->bind(mod, "panel_whole(label: str, value: int, lowest: int = 0, highest: int = 0) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        int v = static_cast<int>(CAST(pkpy::i64, args[1]));
        if (g_api && g_api->panel_whole)
            g_api->panel_whole(g_api->ctx, sarg(vm, args[0]).c_str(), &v, static_cast<int>(CAST(pkpy::i64, args[2])), static_cast<int>(CAST(pkpy::i64, args[3])));
        return VAR(static_cast<pkpy::i64>(v));
    });
    vm->bind(mod, "panel_input(label: str, text: str) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) -> pkpy::PyVar {
        std::string text = sarg(vm, args[1]);
        text.resize(std::max<std::size_t>(text.size() * 2, 1024), '\0');
        if (!g_api || !g_api->panel_input || !g_api->panel_input(g_api->ctx, sarg(vm, args[0]).c_str(), text.data(), static_cast<int>(text.size()))) return args[1];
        return VAR(std::string(text.c_str()));
    });
    vm->bind(mod, "panel_color(label: str, r: float, g: float, b: float) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float v[3] = {farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3])};
        if (g_api && g_api->panel_color) g_api->panel_color(g_api->ctx, sarg(vm, args[0]).c_str(), v);
        return vec3_tuple(vm, v);
    });
    vm->bind(mod, "panel_choice(label: str, index: int, lines: list) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        int i = static_cast<int>(CAST(pkpy::i64, args[1]));
        if (g_api && g_api->panel_choice) g_api->panel_choice(g_api->ctx, sarg(vm, args[0]).c_str(), &i, lines_arg(vm, args[2]).c_str());
        return VAR(static_cast<pkpy::i64>(i));
    });
    vm->bind(mod, "panel_list(label: str, index: int, lines: list, shown: int = 8) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        int i = static_cast<int>(CAST(pkpy::i64, args[1]));
        if (g_api && g_api->panel_list)
            g_api->panel_list(g_api->ctx, sarg(vm, args[0]).c_str(), &i, lines_arg(vm, args[2]).c_str(), static_cast<int>(CAST(pkpy::i64, args[3])));
        return VAR(static_cast<pkpy::i64>(i));
    });
    vm->bind(mod, "panel_fold(label: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        const bool r = g_api && g_api->panel_fold && g_api->panel_fold(g_api->ctx, sarg(vm, args[0]).c_str());
        return VAR(r);
    });
    vm->bind(mod, "panel_same_line() -> None", [](pkpy::VM* vm, pkpy::ArgsView) {
        if (g_api && g_api->panel_same_line) g_api->panel_same_line(g_api->ctx);
        return vm->None;
    });
    vm->bind(mod, "panel_line() -> None", [](pkpy::VM* vm, pkpy::ArgsView) {
        if (g_api && g_api->panel_line) g_api->panel_line(g_api->ctx);
        return vm->None;
    });
    vm->bind(mod, "panel_hint(text: str) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->panel_hint) g_api->panel_hint(g_api->ctx, sarg(vm, args[0]).c_str());
        return vm->None;
    });

    // ---- spatial helpers ----
    vm->bind(mod, "distance(a: int, b: int) -> float", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float d = (g_api && g_api->distance) ? g_api->distance(g_api->ctx, earg(vm, args[0]), earg(vm, args[1])) : -1.0f;
        return VAR(static_cast<pkpy::f64>(d));
    });
    vm->bind(mod, "translate(e: int, dx: float, dy: float, dz: float) -> None",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->translate) {
            float d[3] = { farg(vm, args[1]), farg(vm, args[2]), farg(vm, args[3]) };
            g_api->translate(g_api->ctx, earg(vm, args[0]), d);
        }
        return vm->None;
    });
    vm->bind(mod, "get_forward(e: int) -> tuple", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float v[3] = {0, 0, -1};
        if (g_api && g_api->get_forward) g_api->get_forward(g_api->ctx, earg(vm, args[0]), v);
        return vec3_tuple(vm, v);
    });

    vm->bind(mod, "play_animation(e: int, clip: str, loop: bool, speed: float, blend: float, restart: bool) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->play_animation && g_api->play_animation(g_api->ctx, earg(vm, args[0]),
            sarg(vm, args[1]).c_str(), CAST(bool, args[2]), farg(vm, args[3]), farg(vm, args[4]), CAST(bool, args[5])));
    });
    vm->bind(mod, "play_montage(e: int, clip: str, slot: str, rate: float, blend_in: float, blend_out: float) -> bool",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->play_montage && g_api->play_montage(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(),
            sarg(vm, args[2]).c_str(), farg(vm, args[3]), farg(vm, args[4]), farg(vm, args[5])));
    });
    vm->bind(mod, "stop_montage(e: int, slot: str, blend_out: float) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->stop_montage && g_api->stop_montage(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2])));
    });
    vm->bind(mod, "set_anim_param(e: int, name: str, value: float) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->set_anim_param && g_api->set_anim_param(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), farg(vm, args[2])));
    });
    vm->bind(mod, "anim_state(e: int, layer: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char name[96] = {0};
        if (!g_api || !g_api->anim_state || g_api->anim_state(g_api->ctx, earg(vm, args[0]), static_cast<int>(CAST(pkpy::i64, args[1])), name, sizeof name) < 0)
            return vm->None;
        return VAR(std::string(name));
    });
    // 0.8.68: statuses, perks, abilities by id.
    vm->bind(mod, "apply_status(e: int, status: str, stacks: int, by: int) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(static_cast<pkpy::i64>(g_api && g_api->apply_status ? g_api->apply_status(g_api->ctx, earg(vm, args[0]),
            sarg(vm, args[1]).c_str(), static_cast<int>(CAST(pkpy::i64, args[2])), earg(vm, args[3])) : 0));
    });
    vm->bind(mod, "status_stacks(e: int, status: str) -> int", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(static_cast<pkpy::i64>(g_api && g_api->status_stacks ? g_api->status_stacks(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()) : 0));
    });
    vm->bind(mod, "clear_status(e: int, status: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->clear_status && g_api->clear_status(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()));
    });
    vm->bind(mod, "add_perk(e: int, perk: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->add_perk && g_api->add_perk(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()));
    });
    vm->bind(mod, "remove_perk(e: int, perk: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->remove_perk && g_api->remove_perk(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()));
    });
    vm->bind(mod, "has_perk(e: int, perk: str) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->has_perk && g_api->has_perk(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str()));
    });
    vm->bind(mod, "equip_ability_id(e: int, ability: str, slot: int) -> bool", [](pkpy::VM* vm, pkpy::ArgsView args) {
        return VAR(g_api && g_api->equip_ability_id && g_api->equip_ability_id(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(),
            static_cast<int>(CAST(pkpy::i64, args[2]))));
    });
    vm->bind(mod, "ability_in_slot(e: int, slot: int) -> str", [](pkpy::VM* vm, pkpy::ArgsView args) {
        char id[128] = {0};
        if (g_api && g_api->ability_in_slot) g_api->ability_in_slot(g_api->ctx, earg(vm, args[0]), static_cast<int>(CAST(pkpy::i64, args[1])), id, sizeof id);
        return VAR(std::string(id));
    });
    vm->bind(mod, "explode(x: float, y: float, z: float, radius: float, damage: float, force: float, effect: str = '', by: int = 0) -> int",
             [](pkpy::VM* vm, pkpy::ArgsView args) {
        const float p[3] = {farg(vm, args[0]), farg(vm, args[1]), farg(vm, args[2])};
        if (!g_api || !g_api->explode) return VAR(0);
        return VAR(g_api->explode(g_api->ctx, p, farg(vm, args[3]), farg(vm, args[4]), farg(vm, args[5]), sarg(vm, args[6]).c_str(), earg(vm, args[7])));
    });
    vm->bind(mod, "shake_camera(strength: float) -> None", [](pkpy::VM* vm, pkpy::ArgsView args) {
        if (g_api && g_api->shake_camera) g_api->shake_camera(g_api->ctx, farg(vm, args[0]));
        return vm->None;
    });
    vm->bind(mod, "bone_position(e: int, bone: str)", [](pkpy::VM* vm, pkpy::ArgsView args) {
        float p[3]{};
        if (!g_api || !g_api->bone_position || !g_api->bone_position(g_api->ctx, earg(vm, args[0]), sarg(vm, args[1]).c_str(), p))
            return vm->None;
        return vec3_tuple(vm, p);
    });

    bind_game(vm, mod);

    // Common key / button constants (GLFW codes) so scripts don't hardcode.
    auto set_const = [&](const char* name, pkpy::i64 v) { mod->attr().set(name, VAR(v)); };
    set_const("KEY_SPACE", 32);
    set_const("KEY_A", 65); set_const("KEY_D", 68); set_const("KEY_S", 83); set_const("KEY_W", 87);
    set_const("KEY_E", 69); set_const("KEY_Q", 81); set_const("KEY_F", 70); set_const("KEY_G", 71);
    set_const("KEY_LEFT", 263); set_const("KEY_RIGHT", 262); set_const("KEY_UP", 265); set_const("KEY_DOWN", 264);
    set_const("KEY_LSHIFT", 340); set_const("KEY_LCTRL", 341);
    set_const("MOUSE_LEFT", 0); set_const("MOUSE_RIGHT", 1); set_const("MOUSE_MIDDLE", 2);
}

// -- instance -----------------------------------------------------------------
class PythonInstance final : public ScriptInstance {
public:
    PythonInstance(std::unique_ptr<pkpy::VM> vm, const ScriptApi* api,
                   pkpy::PyVar on_start, pkpy::PyVar on_update)
        : vm_(std::move(vm)), api_(api), on_start_(on_start), on_update_(on_update) {}

    bool start(uint32_t entity, std::string& err) override {
        inject_params(entity);   // push inspector-authored public-field values into globals
        if (on_start_ == nullptr) return true;   // optional hook
        return call1(on_start_, entity, /*with_dt=*/false, 0.0f, err);
    }
    bool update(uint32_t entity, float dt, std::string& err) override {
        if (on_update_ == nullptr) return true;
        return call1(on_update_, entity, /*with_dt=*/true, dt, err);
    }

    // Both optional: on_save(e) gives a string, on_load(e, text) gets it back after on_start.
    std::string saved(uint32_t entity, scene::Scene&) override {
        std::string text;
        call_hook("on_save", [&](pkpy::VM* vm, pkpy::PyVar fn) {
            const pkpy::PyVar said = vm->call(fn, VAR(static_cast<pkpy::i64>(entity)));
            if (pkpy::is_type(said, vm->tp_str)) text = std::string(CAST(pkpy::Str&, said).sv());
            else spdlog::warn("[script] entity {}: on_save has to give back a string", entity);
        });
        return text;
    }
    void load(uint32_t entity, const std::string& saved, scene::Scene&) override {
        call_hook("on_load", [&](pkpy::VM* vm, pkpy::PyVar fn) { vm->call(fn, VAR(static_cast<pkpy::i64>(entity)), VAR(saved)); });
    }

    // Phase 4.8: a command's token is the name of a module-level function.
    bool invoke(const char* token, std::string& err) override {
        if (!token || !*token) { err = "empty command token"; return false; }
        auto* vm = vm_.get();
        if (vm->_main == nullptr) { err = "script module is gone"; return false; }
        pkpy::PyVar fn = vm->_main->attr().try_get(pkpy::StrName(token));
        if (fn == nullptr) {
            // Named and missing is the likeliest authoring mistake -- a command
            // registered against a function that was renamed or never written --
            // so it says which name it looked for rather than failing mutely.
            err = std::string("no function named '") + token + "' in this script";
            return false;
        }
        g_api = api_;
        g_py_err.clear();
        try {
            vm->call(fn);
            return true;
        } catch (pkpy::Exception& e) {
            pkpy::Str t = e.summary();
            err.assign(t.data, static_cast<size_t>(t.size));
        } catch (const std::exception& e) {
            err = e.what();
        } catch (...) {
            err = "unknown script error";
        }
        if (err.empty() && !g_py_err.empty()) err = g_py_err;
        return false;
    }

private:
    template <class F>
    void call_hook(const char* name, F&& call) {
        auto* vm = vm_.get();
        if (vm->_main == nullptr) return;
        const pkpy::PyVar fn = vm->_main->attr().try_get(pkpy::StrName(name));
        if (fn == nullptr) return;
        g_api = api_;
        try {
            call(vm, fn);
        } catch (pkpy::Exception& e) {
            const pkpy::Str t = e.summary();
            spdlog::warn("[script] {}: {}", name, std::string(t.data, static_cast<size_t>(t.size)));
        } catch (const std::exception& e) {
            spdlog::warn("[script] {}: {}", name, e.what());
        }
    }
    // Unity-style public fields: for every module-level global of a simple type
    // (bool/int/float/str), ask the host for the entity's inspector-authored
    // override (keyed by the variable NAME) and write it back into the global.
    // get_param_* returns the override or the passed default, so un-overridden
    // globals keep their script default. Runs on start() + every hot reload, so
    // a script that just does `speed = 5.0` and uses `speed` respects the value
    // the user typed in the Inspector — no @param / get_param call required.
    void inject_params(uint32_t entity) {
        if (!api_) return;
        auto* vm = vm_.get();
        if (vm->_main == nullptr) return;
        std::vector<std::pair<pkpy::StrName, pkpy::PyVar>> updates;
        vm->_main->attr().apply([&](pkpy::StrName name, pkpy::PyVar val) {
            const std::string_view sv = name.sv();
            if (sv.empty() || sv[0] == '_') return;
            const std::string nm(sv);
            if (pkpy::is_type(val, vm->tp_bool)) {
                if (!api_->get_param_bool) return;
                const int cur = CAST(bool, val) ? 1 : 0;
                updates.emplace_back(name, VAR(api_->get_param_bool(api_->ctx, entity, nm.c_str(), cur)));
            } else if (pkpy::is_int(val)) {
                if (!api_->get_param_int) return;
                const int cur = static_cast<int>(CAST(pkpy::i64, val));
                updates.emplace_back(name, VAR(static_cast<pkpy::i64>(
                    api_->get_param_int(api_->ctx, entity, nm.c_str(), cur))));
            } else if (pkpy::is_float(val)) {
                if (!api_->get_param_float) return;
                const float cur = static_cast<float>(CAST(pkpy::f64, val));
                updates.emplace_back(name, VAR(static_cast<pkpy::f64>(
                    api_->get_param_float(api_->ctx, entity, nm.c_str(), cur))));
            } else if (pkpy::is_type(val, vm->tp_str)) {
                if (!api_->get_param_string) return;
                pkpy::Str s = CAST(pkpy::Str&, val);
                const std::string cur(s.data, static_cast<size_t>(s.size));
                char buf[256];
                api_->get_param_string(api_->ctx, entity, nm.c_str(), buf,
                                       static_cast<int>(sizeof buf), cur.c_str());
                updates.emplace_back(name, VAR(pkpy::Str(buf)));
            }
        });
        for (auto& u : updates) vm->_main->attr().set(u.first, u.second);
    }

    bool call1(pkpy::PyVar fn, uint32_t entity, bool with_dt, float dt, std::string& err) {
        auto* vm = vm_.get();
        g_api = api_;
        g_py_err.clear();
        try {
            if (with_dt)
                vm->call(fn, VAR(static_cast<pkpy::i64>(entity)), VAR(static_cast<pkpy::f64>(dt)));
            else
                vm->call(fn, VAR(static_cast<pkpy::i64>(entity)));
            return true;
        } catch (pkpy::Exception& e) {
            pkpy::Str s = e.summary();
            err.assign(s.data, static_cast<size_t>(s.size));
        } catch (const std::exception& e) {
            err = e.what();
        } catch (...) {
            err = "unknown script error";
        }
        if (err.empty() && !g_py_err.empty()) err = g_py_err;
        return false;
    }

    std::unique_ptr<pkpy::VM> vm_;
    const ScriptApi*          api_;
    pkpy::PyVar               on_start_;
    pkpy::PyVar               on_update_;
};

// -- host ---------------------------------------------------------------------
class PythonHost final : public ScriptHost {
public:
    const char* language() const override { return "Python (pocketpy)"; }

    std::unique_ptr<ScriptInstance> create(const std::string& source_path,
                                           const ScriptApi* api,
                                           std::string& err) override {
        std::ifstream f(source_path);
        if (!f.is_open()) { err = "cannot open " + source_path; return nullptr; }
        std::stringstream ss; ss << f.rdbuf();
        const std::string source = ss.str();

        auto vm = std::make_unique<pkpy::VM>();
        vm->_stderr = &stderr_hook;
        build_engine_module(vm.get());

        g_api = api;
        g_py_err.clear();
        pkpy::PyVar ok = nullptr;
        try {
            if (schizo::playtest::Chance::same_each_time())
                vm->exec("import random\nrandom.seed(" + std::to_string(schizo::playtest::Chance::next() >> 34) + ")", "<chance>", pkpy::EXEC_MODE);
            ok = vm->exec(source, source_path, pkpy::EXEC_MODE);
        } catch (pkpy::Exception& e) {
            pkpy::Str s = e.summary();
            err.assign(s.data, static_cast<size_t>(s.size));
            return nullptr;
        } catch (const std::exception& e) { err = e.what(); return nullptr; }
        if (ok == nullptr) {
            err = g_py_err.empty() ? "script failed to execute" : g_py_err;
            return nullptr;
        }

        auto* vmp = vm.get();
        pkpy::PyVar on_start  = vmp->_main->attr().try_get(pkpy::StrName("on_start"));
        pkpy::PyVar on_update = vmp->_main->attr().try_get(pkpy::StrName("on_update"));
        if (on_start == nullptr && on_update == nullptr) {
            err = "script defines neither on_start(e) nor on_update(e, dt)";
            return nullptr;
        }
        return std::make_unique<PythonInstance>(std::move(vm), api, on_start, on_update);
    }
};

}  // namespace

std::unique_ptr<ScriptHost> make_python_host() {
    return std::make_unique<PythonHost>();
}

}  // namespace schizo::editor
