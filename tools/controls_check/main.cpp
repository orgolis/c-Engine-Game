// ============================================================================
// controls_check -- the action map (input/action_map.h): key names, the
// defaults, rebinding, the settings text, and pressed / held / released -- by
// key and by gamepad (input/gamepad.h).
// ============================================================================
#include "input/action_map.h"

#include <cmath>
#include <cstdio>
#include <set>
#include <string>

using namespace schizo::input;

static int g_fail = 0, g_pass = 0;
static void check(const char* what, bool ok) {
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    (ok ? g_pass : g_fail)++;
}

int main() {
    // Every named key reads back as itself.
    bool round = true;
    int named = 0;
    for (int c = 1; c <= kMouseWheelDown; ++c) {
        if (c == 400) c = kMouseButton;
        const std::string n = key_name(c);
        if (n == "None") continue;
        ++named;
        if (key_code(n) != c) { round = false; std::printf("  %d -> %s -> %d\n", c, n.c_str(), key_code(n)); }
    }
    check("key names: every named key and mouse button reads back as itself", round && named > 90);
    check("key names: other spellings and case", key_code("space") == 32 && key_code("LMB") == kMouseButton &&
                                                 key_code("ctrl") == 341 && key_code("f6") == 295 && key_code("nonsense") == 0);

    ActionMap m;
    check("defaults: WASD, Space, mouse buttons, 1-8, F6 / F9",
          m.key("move_forward") == 'W' && m.key("jump") == 32 && m.key("fire") == kMouseButton &&
          m.key("aim") == kMouseButton + 1 && m.key("ability_3") == '3' && m.key("quick_save") == 295 && m.key("quick_load") == 298 && m.key("photo_mode") == 297);
    check("defaults: the wheel changes guns, Q the last one; Weapon 1-4 unbound",
          m.key("next_weapon") == kMouseWheelDown && m.key("prev_weapon") == kMouseWheelUp && m.key("last_weapon") == 'Q' &&
          m.has("weapon_1") && m.key("weapon_1") == 0 && key_name(kMouseWheelUp) == "Wheel Up" && key_code("wheel down") == kMouseWheelDown);
    std::set<int> keys;
    bool unique = true;
    for (const auto& b : m.bindings()) if (b.key && !keys.insert(b.key).second) unique = false;
    check("defaults: no key does two things", unique);

    m.set("jump", 'F');
    check("rebind: jump on F", m.key("jump") == 'F');
    m.set("dash", 'F');
    check("rebind: a key taken by another action moves (jump is left unbound)", m.key("dash") == 'F' && m.key("jump") == 0);
    m.set("inventory", 'I');
    check("a project's own action", m.has("inventory") && m.key("inventory") == 'I');

    // The text: written, read into fresh defaults, the same.
    m.mouse_sensitivity = 1.75f;
    m.invert_y = true;
    ActionMap r;
    const auto errs = r.read(m.text());
    check("settings text: written and read back, the same bindings and mouse",
          errs.empty() && r.key("dash") == 'F' && r.key("jump") == 0 && r.key("inventory") == 'I' &&
          r.mouse_sensitivity == 1.75f && r.invert_y && r.text() == m.text());
    ActionMap p;
    const auto e2 = p.read("# a project's input.cfg\ninventory = I\nlabel inventory = Open the bag\nskills = K\njump = Bananas\n");
    check("input.cfg: new actions with labels; an unknown key is reported and skipped",
          p.key("inventory") == 'I' && p.label("inventory") == "Open the bag" && p.key("skills") == 'K' &&
          p.key("jump") == 32 && e2.size() == 1 && e2[0].rfind("line 5:", 0) == 0);

    // Pressed / held / released.
    ActionStates s;
    bool space = false;
    auto down = [&](int code) { return code == 32 && space; };
    ActionMap d;
    s.update(d, down);
    const bool idle = !s.down("jump") && !s.pressed("jump");
    space = true; s.update(d, down);
    const bool press = s.pressed("jump") && s.down("jump");
    s.update(d, down);
    const bool hold = !s.pressed("jump") && s.down("jump");
    space = false; s.update(d, down);
    check("pressed once, then held, then released", idle && press && hold && s.released("jump") && !s.down("jump"));

    // A gamepad: its names, the text, a button alone and with another one held.
    bool pad_round = true;
    for (int c = kPadFirst; c <= kPadLast; ++c)
        if (is_pad_code(c) && pad_held(c) != pad_input(c) && key_code(key_name(c)) != c) pad_round = false;
    check("pad names: every input, alone and with another held, reads back as itself",
          pad_round && key_code("pad lb+x") == pad_code(PadX, PadLB) && key_code("Pad Nose") == 0 && key_code("Pad A+A") == 0);
    std::set<int> pads;
    bool pads_unique = true;
    for (const auto& b : d.bindings()) if (b.pad && !pads.insert(b.pad).second) pads_unique = false;
    check("pad defaults: no input does two things; all eight abilities have one", pads_unique && d.pad("ability_8") == pad_code(PadLeft, PadLB));
    ActionMap g;
    const auto pe = g.read("jump = Pad B\nfire = F, Pad LT\nreload = R\ncrouch = ,\nguard = None, Pad None\naim = Pad Nose\nmap = M, pad back\n");
    check("input.cfg: a key and a pad on one line, either alone; a line without a pad leaves it",
          g.key("jump") == 32 && g.pad("jump") == pad_code(PadB) && g.pad("dash") == 0 && g.key("fire") == 'F' && g.pad("fire") == pad_code(PadLT) &&
          g.pad("reload") == pad_code(PadX) && g.key("crouch") == ',' && g.key("guard") == 0 && g.pad("guard") == 0 &&
          g.pad("map") == pad_code(PadBack) && pe.size() == 1);
    g.pad_sensitivity = 2.5f;
    ActionMap h;
    check("settings text: written and read back with the pad", h.read(g.text()).empty() && h.text() == g.text() && h.pad_sensitivity == 2.5f);
    g.set("jump", pad_code(PadY));
    check("rebind: a pad input leaves the key as it is", g.key("jump") == 32 && g.pad("jump") == pad_code(PadY) && g.pad("interact") == 0);

    ActionStates ps;
    const auto play = [&](const char* script, int frame) {
        const PadState p = pretended_pad(script, frame);
        ps.update(d, [](int) { return false; }, [&](int i) { return p.amount(i); });
    };
    const char* const run = "LB@1~4,X@3~5,X@10~2,LS:0/0.6@12~2";
    for (int f = 0; f <= 2; ++f) play(run, f);
    const bool guard = ps.down("guard") && !ps.down("ability_1");
    play(run, 3);
    const bool cast = ps.pressed("ability_1") && !ps.down("reload");
    for (int f = 4; f <= 6; ++f) play(run, f);
    const bool still = !ps.down("guard") && !ps.down("reload");
    for (int f = 7; f <= 10; ++f) play(run, f);
    const bool reload = ps.pressed("reload") && !ps.down("ability_1");
    check("LB+X is one press and X alone another, whichever of the two is let go first", guard && cast && still && reload);
    for (int f = 11; f <= 12; ++f) play(run, f);
    check("a stick pushed halfway says how far", ps.value("move_forward") > 0.4f && ps.value("move_forward") < 0.7f && ps.value("move_back") == 0.0f);
    PadState rest;
    rest.left = {0.1f, -0.1f};
    rest.right = {0.0f, 0.08f};
    PadState rim;
    rim.right = {0.71f, 0.71f};
    check("sticks: nothing in the middle, all of it at the rim",
          glm::length(rest.left_stick()) == 0.0f && glm::length(pad_look(rest)) == 0.0f && std::abs(glm::length(pad_look(rim)) - 1.0f) < 0.01f);

    std::printf("\ncontrols_check: %d passed, %d failed\n", g_pass, g_fail);
    if (g_fail == 0) std::printf("ALL OK\n");
    return g_fail ? 1 : 0;
}
