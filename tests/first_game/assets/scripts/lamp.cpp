// A script in C++ beside those of the guide: an exported game has it built.
#include "schizo_script.h"

static float g_angle = 0.0f;

SCHIZO_SCRIPT void on_start(const SchizoScriptApi* api, unsigned) { api->log(api->ctx, "lamp: hello from C++"); }

SCHIZO_SCRIPT void on_update(const SchizoScriptApi* api, unsigned e, float dt) {
    g_angle += 45.0f * dt;
    const float turn[3] = {0.0f, g_angle, 0.0f};
    api->set_rotation_euler(api->ctx, e, turn);
}
