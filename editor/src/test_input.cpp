#include "test_input.h"

#include "command_palette.h"
#include "editor_commands.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "open_documents.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

static ImGuiKey KeyOf(const std::string& name) {
    if (name == "Ctrl")   return ImGuiMod_Ctrl;
    if (name == "Shift")  return ImGuiMod_Shift;
    if (name == "Alt")    return ImGuiMod_Alt;
    if (name == "Enter")  return ImGuiKey_Enter;
    if (name == "Escape") return ImGuiKey_Escape;
    if (name == "Delete") return ImGuiKey_Delete;
    if (name == "Tab")    return ImGuiKey_Tab;
    if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (name[0] - 'A'));
    if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (name[0] - '0'));
    return ImGuiKey_None;
}

void PressTestKeys(EditorState& st, GLFWwindow* window, int frame) {
    static const char* const entries = std::getenv("GWS_TEST_KEYS");
    if (!entries) return;
    ImGuiIO& io = ImGui::GetIO();

    // What was pressed in the last frame is let go.
    static std::vector<ImGuiKey> held;
    static int held_button = -1;
    for (const ImGuiKey k : std::exchange(held, {})) io.AddKeyEvent(k, false);
    if (const int b = std::exchange(held_button, -1); b >= 0) io.AddMouseButtonEvent(b, false);

    std::stringstream all(entries);
    for (std::string entry; std::getline(all, entry, ',');) {
        const std::size_t at = entry.find('@');
        if (at == std::string::npos) continue;
        const int since = frame - std::atoi(entry.c_str() + at + 1);
        const std::string what = entry.substr(0, at);
        float x = 0, y = 0, x2 = 0, y2 = 0;

        constexpr int kDrag = 20;
        if (std::sscanf(what.c_str(), "Drag:%f:%f:%f:%f", &x, &y, &x2, &y2) == 4) {
            if (since < 0 || since > kDrag) continue;
            const float way = static_cast<float>(since) / kDrag;
            io.AddMousePosEvent(x + (x2 - x) * way, y + (y2 - y) * way);
            if (since == 0)     io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            if (since == kDrag) io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            continue;
        }
        if (since != 0) continue;
        if (what.starts_with("Type:")) {
            io.AddInputCharactersUTF8(what.c_str() + 5);
        } else if (what.starts_with("Run:")) {
            if (!st.commands.run_by_title(what.substr(4))) spdlog::error("[test] no command is called '{}'", what.substr(4));
        } else if (what.starts_with("Open:")) {
            const std::string path = what.substr(5);
            if (path.ends_with(".scene")) OpenScene(st, path);
            else if (!OpenDocument(st, path, path)) spdlog::error("[test] '{}' opens in no window", path);
        } else if (what == "Close") {
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        } else if (what == "Change") {
            st.editor_scene->MarkModified();
        } else if (what == "Streaming") {
            SetWorldStreaming(st, !st.world_streaming.enabled());
        } else {
            std::stringstream names(what);
            for (std::string name; std::getline(names, name, '+');) {
                if (std::sscanf(name.c_str(), "Click:%f:%f", &x, &y) == 2 || std::sscanf(name.c_str(), "RClick:%f:%f", &x, &y) == 2) {
                    held_button = name[0] == 'R' ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
                    io.AddMousePosEvent(x, y);
                    io.AddMouseButtonEvent(held_button, true);
                    continue;
                }
                const ImGuiKey k = KeyOf(name);
                if (k == ImGuiKey_None) { spdlog::error("[test] no key is called '{}'", name); continue; }
                io.AddKeyEvent(k, true);
                held.push_back(k);
            }
        }
    }
}
