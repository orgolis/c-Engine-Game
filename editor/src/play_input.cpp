#include "play_input.h"

#include "input/action_map.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h>      // ImTextCharFromUtf8
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <utility>

namespace schizo::editor {

using playtest::TapeFrame;

namespace {

/// GWS_TEST_INPUT=W@20-200,Space@60-63,look:4:-1@30-90: pressed in these frames of the game, as
/// if by a hand. (A recording has them like any others.)
struct Pretended { int from = 0, until = 0, code = 0; float look[2] = {}; };
const std::vector<Pretended>& pretended() {
    static const std::vector<Pretended> all = [] {
        std::vector<Pretended> v;
        const char* const env = std::getenv("GWS_TEST_INPUT");
        std::string rest = env ? env : "";
        while (!rest.empty()) {
            const std::size_t comma = rest.find(','), at = rest.find('@');
            const std::string one = rest.substr(0, comma);
            rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
            if (at == std::string::npos || at >= one.size()) continue;
            Pretended p;
            if (std::sscanf(one.c_str() + at + 1, "%d-%d", &p.from, &p.until) < 2) p.until = p.from;
            const std::string what = one.substr(0, at);
            if (std::sscanf(what.c_str(), "look:%f:%f", &p.look[0], &p.look[1]) < 1) p.code = input::key_code(what);
            v.push_back(p);
        }
        return v;
    }();
    return all;
}

}  // namespace

PlayInput& play_input() { static PlayInput p; return p; }

bool PlayInput::record(const std::filesystem::path& file, const playtest::TapeHead& head, std::string& error) {
    stop();
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    out_.open(file, std::ios::binary | std::ios::trunc);
    if (!out_) { error = "cannot write " + file.string(); return false; }
    writer_ = std::make_unique<playtest::TapeWriter>(out_);
    writer_->head(head);
    now_ = {};
    so_far_ = {};
    since_sum_ = 0.0f;
    mode_ = Mode::Record;
    return true;
}

bool PlayInput::replay(const std::filesystem::path& file, std::string& error) {
    stop();
    in_.open(file, std::ios::binary);
    if (!in_) { error = "cannot open " + file.string(); return false; }
    reader_ = std::make_unique<playtest::TapeReader>(in_);
    playtest::TapeHead head;
    if (!reader_->head(head, error)) { reader_.reset(); in_.close(); return false; }
    now_ = {};
    so_far_ = {};
    mode_ = Mode::Replay;
    return true;
}

void PlayInput::stop() {
    if (mode_ == Mode::Live) return;
    end_frame(nullptr);
    if (records() && !writer_->good()) spdlog::warn("[replay] the recording could not be written to its end: is the disk full?");
    writer_.reset();
    reader_.reset();
    if (out_.is_open()) out_.close();
    if (in_.is_open()) in_.close();
    out_.clear();
    in_.clear();
    now_ = {};
    mode_ = Mode::Live;
}

bool PlayInput::begin_frame(float& dt) {
    end_frame(nullptr);      // (the last one's end was left out)
    if (replays()) {
        if (!reader_->frame(now_)) { so_far_.whole = true; return false; }
        dt = now_.dt;
    } else {
        TapeFrame fresh;
        std::copy(std::begin(now_.view), std::end(now_.view), fresh.view);
        std::copy(std::begin(now_.pointer), std::end(now_.pointer), fresh.pointer);
        now_ = std::move(fresh);
        now_.dt = dt;
    }
    in_frame_ = true;
    ++so_far_.frames;
    so_far_.seconds += static_cast<double>(dt);
    return true;
}

void PlayInput::read(GLFWwindow* window, bool ignore_mouse) {
    if (replays()) return;
    now_.down.clear();
    if (!window) return;
    for (int code = GLFW_KEY_SPACE; code <= GLFW_KEY_LAST; ++code)
        if (glfwGetKey(window, code) == GLFW_PRESS) now_.down.push_back(static_cast<std::uint16_t>(code));
    if (!ignore_mouse)
        for (int b = 0; b <= GLFW_MOUSE_BUTTON_LAST; ++b)
            if (glfwGetMouseButton(window, b) == GLFW_PRESS) now_.down.push_back(static_cast<std::uint16_t>(input::kMouseButton + b));
    if (pretended().empty() || !in_frame_) return;
    const int frame = static_cast<int>(so_far_.frames);
    for (const Pretended& p : pretended()) if (p.code > 0 && frame >= p.from && frame <= p.until) now_.down.push_back(static_cast<std::uint16_t>(p.code));
    std::sort(now_.down.begin(), now_.down.end());
}

bool PlayInput::down(int code) const {
    return code > 0 && code <= 0xffff && std::binary_search(now_.down.begin(), now_.down.end(), static_cast<std::uint16_t>(code));
}

bool PlayInput::is(Is what, bool now) {
    if (replays()) return (now_.is & what) != 0;
    now_.is = static_cast<std::uint8_t>(now ? now_.is | what : now_.is & ~what);
    return now;
}

void PlayInput::look(float& dx, float& dy) {
    if (replays()) { dx = now_.look[0]; dy = now_.look[1]; return; }
    const int frame = static_cast<int>(so_far_.frames);
    for (const Pretended& p : pretended()) if (p.code == 0 && frame >= p.from && frame <= p.until) { dx += p.look[0]; dy += p.look[1]; }
    now_.look[0] = dx;
    now_.look[1] = dy;
}

void PlayInput::script_look(float& dx, float& dy) {
    if (replays()) { dx = now_.script_look[0]; dy = now_.script_look[1]; }
    else { now_.script_look[0] = dx; now_.script_look[1] = dy; }
}

float PlayInput::wheel(float notches) {
    if (!replays()) now_.wheel = notches;
    return now_.wheel;
}

void PlayInput::pad(input::PadState& s) {
    auto& p = now_.pad;
    float* const axes[6] = {&s.left.x, &s.left.y, &s.right.x, &s.right.y, &s.left_trigger, &s.right_trigger};
    static_assert(input::kPadButtons <= 32);
    if (replays()) {
        for (int i = 0; i < input::kPadButtons; ++i) s.button[static_cast<std::size_t>(i)] = ((p.buttons >> i) & 1u) != 0;
        for (int i = 0; i < 6; ++i) *axes[i] = p.axes[i];
        return;
    }
    p.buttons = 0;
    for (int i = 0; i < input::kPadButtons; ++i) if (s.button[static_cast<std::size_t>(i)]) p.buttons |= 1u << i;
    for (int i = 0; i < 6; ++i) p.axes[i] = *axes[i];
}

const PlayInput::Menus& PlayInput::read_menus(float x, float y, float w, float h) {
    if (replays()) {
        menus_ = {now_.view[0], now_.view[1], now_.pointer[0], now_.pointer[1], now_.menu_wheel, now_.keys, now_.typed};
        return menus_;
    }
    const ImGuiIO& io = ImGui::GetIO();
    menus_ = {w, h, io.MousePos.x - x, io.MousePos.y - y, io.MouseWheel, 0, {}};
    const auto key = [&](TapeFrame::UiKey k, bool is) { if (is) menus_.keys = static_cast<std::uint8_t>(menus_.keys | k); };
    key(TapeFrame::Click, ImGui::IsMouseClicked(ImGuiMouseButton_Left));
    key(TapeFrame::Release, ImGui::IsMouseReleased(ImGuiMouseButton_Left));
    key(TapeFrame::Enter, ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter));
    key(TapeFrame::Escape, ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    key(TapeFrame::Tab, ImGui::IsKeyPressed(ImGuiKey_Tab, false));
    key(TapeFrame::Erase, ImGui::IsKeyPressed(ImGuiKey_Backspace, true));
    if (!io.KeyCtrl) {
        for (const ImWchar u : io.InputQueueCharacters) menus_.typed.push_back(static_cast<std::uint32_t>(u));
    } else if (ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        const char* c = ImGui::GetClipboardText();
        for (const char* const end = c ? c + std::strlen(c) : c; c && c < end;) {
            unsigned u = 0;
            c += std::max(1, ImTextCharFromUtf8(&u, c, end));
            menus_.typed.push_back(u);
        }
    }
    now_.view[0] = menus_.view_w;
    now_.view[1] = menus_.view_h;
    now_.pointer[0] = menus_.x;
    now_.pointer[1] = menus_.y;
    now_.menu_wheel = menus_.wheel;
    now_.keys = menus_.keys;
    now_.typed = menus_.typed;
    return menus_;
}

void PlayInput::dying() noexcept {
    if (!records() || !in_frame_) return;
    try {
        in_frame_ = false;
        writer_->frame(now_);
        out_.flush();
    } catch (...) {}
}

void PlayInput::end_frame(const std::function<playtest::TapeSum()>& sum) {
    if (!std::exchange(in_frame_, false) || mode_ == Mode::Live) return;
    if (records()) {
        since_sum_ += now_.dt;
        if (sum && since_sum_ >= 1.0f) {
            since_sum_ = 0.0f;
            now_.summed = true;
            now_.sum = sum();
            ++so_far_.sums;
        }
        writer_->frame(now_);
        out_.flush();      // nothing that was pressed is missing after a crash
        return;
    }
    if (!now_.summed || !sum) return;
    ++so_far_.sums;
    if (so_far_.first_other) return;
    const playtest::TapeSum is = sum();
    if (is == now_.sum) return;
    so_far_.first_other = so_far_.frames;
    so_far_.first_other_at = so_far_.seconds;
    if (is.places != now_.sum.places) so_far_.what = "where things stand";
    if (is.rules != now_.sum.rules) so_far_.what += (so_far_.what.empty() ? "" : " and ") + std::string("what the gameplay components hold");
    if (so_far_.what.empty()) so_far_.what = "chance";
    spdlog::warn("[replay] another world than in the recording from frame {} on ({:.1f} s): {}", so_far_.first_other, so_far_.seconds, so_far_.what);
}

}  // namespace schizo::editor
