#pragma once
/**
 * @file window_refresh.h
 * @brief How long one refresh of the screen takes that a window is on.
 */

#include <GLFW/glfw3.h>

namespace schizo::editor {

/// In milliseconds; of a 60 Hz screen when it is not known.
inline double window_refresh_ms(GLFWwindow* w) {
    int x = 0, y = 0, width = 0, height = 0, count = 0;
    glfwGetWindowPos(w, &x, &y);
    glfwGetWindowSize(w, &width, &height);
    x += width / 2;
    y += height / 2;
    GLFWmonitor* const* monitors = glfwGetMonitors(&count);
    const GLFWvidmode*  on = nullptr;
    for (int i = 0; i < count; ++i) {
        int mx = 0, my = 0;
        glfwGetMonitorPos(monitors[i], &mx, &my);
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (mode && (!on || (x >= mx && x < mx + mode->width && y >= my && y < my + mode->height))) on = mode;
    }
    return 1000.0 / (on && on->refreshRate > 0 ? on->refreshRate : 60);
}

}  // namespace schizo::editor
