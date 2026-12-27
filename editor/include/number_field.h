#pragma once

// A number in the editor: a plain field. Click it, type, Enter; or drag across it to try values out.
//
// The same arguments as ImGui::SliderFloat had in these places. A slider has a knob, and only
// Ctrl+click let one type; those over a wide range moved by a scale nobody could read. What is
// typed stays within `lowest` and `highest`, as a slider did.

#include <algorithm>
#include <cmath>

#include <imgui.h>

namespace schizo::editor::field {

/// How far one pixel of dragging goes: across the whole range in 300, but where the range is wide
/// beside the value (a brush of 2 m in 0.5 to 500), a hundredth of the value.
inline float drag_step(float value, float lowest, float highest) {
    const float all = (highest - lowest) / 300.0f;
    return lowest > 0.0f && highest > 100.0f * lowest ? std::clamp(std::fabs(value) * 0.01f, all * 0.01f, all) : all;
}

inline bool Number(const char* label, float* v, float lowest, float highest, const char* format = "%.3f") {
    return ImGui::DragFloat(label, v, drag_step(*v, lowest, highest), lowest, highest, format, ImGuiSliderFlags_AlwaysClamp);
}

inline bool Number2(const char* label, float v[2], float lowest, float highest, const char* format = "%.3f") {
    return ImGui::DragFloat2(label, v, drag_step(std::max(v[0], v[1]), lowest, highest), lowest, highest, format, ImGuiSliderFlags_AlwaysClamp);
}

inline bool Number(const char* label, int* v, int lowest, int highest, const char* format = "%d") {
    const float step = drag_step(static_cast<float>(*v), static_cast<float>(lowest), static_cast<float>(highest));
    return ImGui::DragInt(label, v, std::max(step, 0.05f), lowest, highest, format, ImGuiSliderFlags_AlwaysClamp);
}

}  // namespace schizo::editor::field
