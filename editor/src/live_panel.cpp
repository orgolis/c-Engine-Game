#include "live_panel.h"
#include "number_field.h"

#include "profiler/live_switches.h"
#include "vulkan/vulkan_device.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace schizo::editor {

namespace live = ::gws::live;

LivePanel& live_panel() {
    static LivePanel p;
    return p;
}

void LivePanel::init(gws::renderer::gpu::VulkanDevice* device) { device_ = device; }

void LivePanel::destroy() {
    if (!device_) return;
    VkDevice d = device_->get_device();
    if (tex_)    ImGui_ImplVulkan_RemoveTexture(tex_);
    if (view_)   vkDestroyImageView(d, view_, nullptr);
    if (image_)  vkDestroyImage(d, image_, nullptr);
    if (memory_) vkFreeMemory(d, memory_, nullptr);
    tex_ = VK_NULL_HANDLE; view_ = VK_NULL_HANDLE; image_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE;
    w_ = h_ = 0;
    ready_ = false;
}

void LivePanel::shutdown() { destroy(); }

void LivePanel::on_resize() {
    if (ready_) spdlog::info("[live] the viewport changed size: the before picture is dropped");
    destroy();
}

void LivePanel::request_picture() { want_ = true; }

// ---------------------------------------------------------------------------
// The picture: a copy of the viewport's image, same size and format.
// ---------------------------------------------------------------------------
void LivePanel::record(VkCommandBuffer cmd, VkImage src, uint32_t width, uint32_t height) {
    if (!want_ || !device_ || src == VK_NULL_HANDLE || width == 0 || height == 0) return;
    want_ = false;
    VkDevice d = device_->get_device();
    if (image_ && (w_ != width || h_ != height)) {
        vkDeviceWaitIdle(d);   // frames in flight may still show the old one (rare: on_resize drops it first)
        destroy();
    }
    if (!image_) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R16G16B16A16_SFLOAT;   // the post-processing output's
        ii.extent = {width, height, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(d, &ii, nullptr, &image_) != VK_SUCCESS) { image_ = VK_NULL_HANDLE; return; }
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(d, image_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(d, &ai, nullptr, &memory_) != VK_SUCCESS) { memory_ = VK_NULL_HANDLE; destroy(); return; }
        vkBindImageMemory(d, image_, memory_, 0);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image_;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = ii.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(d, &vi, nullptr, &view_) != VK_SUCCESS) { view_ = VK_NULL_HANDLE; destroy(); return; }
        tex_ = ImGui_ImplVulkan_AddTexture(view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        w_ = width;
        h_ = height;
    }

    VkImageMemoryBarrier b[2]{};
    for (auto& x : b) {
        x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        x.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    // The viewport image: written by the post-processing (a render pass or a compute pass).
    b[0].image = src;
    b[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    // The picture: its old contents go (the last frames' UI read it).
    b[1].image = image_;
    b[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].srcAccessMask = 0;
    b[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = region.srcSubresource;
    region.extent = {width, height, 1};
    vkCmdCopyImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &region);
    b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 2, b);
    ready_ = true;
    cpu_before_ = cpu_avg_;
    gpu_before_ = gpu_avg_;
}

namespace {

std::string lower(const char* s) {
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

// One name of a "a|b|c" list.
std::string choice(const char* choices, int i) {
    const char* p = choices;
    for (int k = 0; k < i && p; ++k) { p = std::strchr(p, '|'); if (p) ++p; }
    if (!p || !*p) return std::to_string(i);
    const char* e = std::strchr(p, '|');
    return e ? std::string(p, e) : std::string(p);
}

}  // namespace

// ---------------------------------------------------------------------------
// Flipping a switch: with "a picture before each flip", the flip waits for the
// frame that keeps the picture, so the picture is the view before it.
// ---------------------------------------------------------------------------
void LivePanel::apply(int id, bool on, float value) {
    const auto& in = live::info(static_cast<live::Id>(id));
    if (auto_picture_ && compare_on_) {
        if (pending_n_ == 0) {
            request_picture();
            wait_frames_ = 0;
            const auto cur = static_cast<live::Id>(id);
            if (in.kind == live::Kind::Int && in.choices && *in.choices)
                std::snprintf(before_label_, sizeof before_label_, "before: %s was %s", in.label,
                              choice(in.choices, live::int_or(cur, static_cast<int>(in.min)) - static_cast<int>(in.min)).c_str());
            else if (in.kind == live::Kind::Float)
                std::snprintf(before_label_, sizeof before_label_, "before: %s was %s", in.label,
                              live::on(cur) ? std::to_string(live::value(cur)).c_str() : "the default");
            else
                std::snprintf(before_label_, sizeof before_label_, "before: %s was %s", in.label,
                              live::on(cur) ? "on" : "off");
        }
        for (int i = 0; i < pending_n_; ++i)
            if (pending_[i].id == id) { pending_[i] = {id, on, value}; return; }
        if (pending_n_ < 16) { pending_[pending_n_++] = {id, on, value}; return; }
    }
    live::set(static_cast<live::Id>(id), on, value);
    if (in.kind == live::Kind::Float) return;   // a slider: a line a frame while dragged
    spdlog::info("[live] {} {}", in.env, on ? (in.kind == live::Kind::Int ? std::to_string(static_cast<int>(value))
                                                                         : std::string("on"))
                                             : std::string("off"));
}


void LivePanel::draw(bool* open, float cpu_ms, float gpu_ms) {
    // The frame's cost, smoothed (about a third of a second).
    const float a = 0.05f;
    cpu_avg_ = cpu_avg_ == 0 ? cpu_ms : cpu_avg_ + a * (cpu_ms - cpu_avg_);
    gpu_avg_ = gpu_avg_ == 0 ? gpu_ms : gpu_avg_ + a * (gpu_ms - gpu_avg_);

    // Pending flips go through once their picture is kept (or after a few
    // frames if no frame drew the scene to keep it from).
    if (pending_n_ > 0 && (!want_ || ++wait_frames_ > 4)) {
        want_ = false;
        for (int i = 0; i < pending_n_; ++i) {
            const auto& p = pending_[i];
            const auto& in = live::info(static_cast<live::Id>(p.id));
            live::set(static_cast<live::Id>(p.id), p.on, p.value);
            spdlog::info("[live] {} {}", in.env, p.on ? (in.kind == live::Kind::Int || in.kind == live::Kind::Float
                                                             ? fmt::format("{:g}", p.value) : std::string("on"))
                                                       : std::string("off"));
        }
        pending_n_ = 0;
    }

    if (!open || !*open) return;
    ImGui::SetNextWindowSize(ImVec2(430, 620), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Debug switches", open)) { ImGui::End(); return; }

    // ---- Compare ---------------------------------------------------------
    if (ImGui::Button("Take before picture")) {
        request_picture();
        std::snprintf(before_label_, sizeof before_label_, "before");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!ready_);
    if (ImGui::Button("Drop it")) { ready_ = false; }
    ImGui::SameLine();
    ImGui::Button("Hold: show before");
    show_before_ = ready_ && ImGui::IsItemActive();
    ImGui::EndDisabled();
    ImGui::Checkbox("Split view", &compare_on_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The kept picture left of a divider you can drag across the viewport");
    ImGui::SameLine();
    ImGui::Checkbox("Picture before each flip", &auto_picture_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Each switch you flip first keeps a picture of the viewport as it was.\n"
                          "Move the camera and the picture no longer matches: take a new one.");
    // (Read twice a second: a number that changes with every frame cannot be read.)
    const auto [cpu_shown, gpu_shown] = shown_.get(ImGui::GetTime(), [&] { return std::pair(cpu_avg_, gpu_avg_); });
    ImGui::Text("Frame now:    CPU %6.2f ms   GPU %6.2f ms", cpu_shown, gpu_shown);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("CPU: the main thread's own work a frame (waits for the GPU and vsync left out).\n"
                          "GPU: every timed pass. Both smoothed over about a third of a second.");
    if (ready_) {
        const auto pct = [](float now, float was) { return was > 0.001f ? 100.0f * (now - was) / was : 0.0f; };
        ImGui::Text("Frame before: CPU %6.2f ms   GPU %6.2f ms", cpu_before_, gpu_before_);
        const float dc = pct(cpu_shown, cpu_before_), dg = pct(gpu_shown, gpu_before_);
        ImGui::TextColored(std::fabs(dg) > 5 || std::fabs(dc) > 5 ? ImVec4(1, 0.8f, 0.3f, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1),
                           "Change:       CPU %+5.1f %%    GPU %+5.1f %%", dc, dg);
    }
    ImGui::Separator();

    // ---- The list ---------------------------------------------------------
    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##filter", "Search", filter_, sizeof filter_);
    ImGui::SameLine();
    ImGui::Checkbox("Changed only", &changed_only_);
    if (ImGui::Button("Back to start values")) {
        pending_n_ = 0;
        live::reset_to_start();
        spdlog::info("[live] every switch back to its start value");
    }
    ImGui::SameLine();
    if (ImGui::Button("Copy as scenario lines")) {
        const std::string s = live::scenario_lines();
        ImGui::SetClipboardText(s.c_str());
        spdlog::info("[live] copied {} scenario line(s)", std::count(s.begin(), s.end(), '\n'));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The switches now set, as env lines for a .scenario file");

    const std::string f = lower(filter_);
    ImGui::BeginChild("##switches", ImVec2(0, 0), false);
    const char* group = nullptr;
    bool group_open = false;
    for (int i = 0; i < live::kCount; ++i) {
        const auto id = static_cast<live::Id>(i);
        const auto& in = live::info(id);
        if (!f.empty() && lower(in.label).find(f) == std::string::npos && lower(in.env).find(f) == std::string::npos &&
            lower(in.group).find(f) == std::string::npos)
            continue;
        if (changed_only_ && !live::changed(id) && !(in.when == live::When::Start && live::on(id))) continue;
        if (!group || std::strcmp(group, in.group) != 0) {
            group = in.group;
            const bool start = in.when == live::When::Start;
            const bool def_open = !start;
            group_open = ImGui::CollapsingHeader(in.group, def_open ? ImGuiTreeNodeFlags_DefaultOpen : 0);
            if (group_open && start) ImGui::TextDisabled("Read once at start: set the variable and restart.");
        }
        if (!group_open) continue;

        ImGui::PushID(i);
        const bool start = in.when == live::When::Start;
        const bool chg = live::changed(id);
        bool pend = false;
        for (int k = 0; k < pending_n_; ++k) pend |= pending_[k].id == i;
        ImGui::BeginDisabled(start || pend);
        if (chg) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
        switch (in.kind) {
        case live::Kind::Flag:
        case live::Kind::FlagZero: {
            bool v = live::on(id);
            if (ImGui::Checkbox(in.label, &v)) apply(i, v, 1.0f);
            break;
        }
        case live::Kind::Int: {
            const int lo = static_cast<int>(in.min), hi = static_cast<int>(in.max);
            int v = live::int_or(id, lo);
            if (in.choices && *in.choices) {
                ImGui::SetNextItemWidth(220);
                if (ImGui::BeginCombo(in.label, choice(in.choices, v - lo).c_str())) {
                    for (int k = lo; k <= hi; ++k)
                        if (ImGui::Selectable(choice(in.choices, k - lo).c_str(), k == v))
                            apply(i, k != lo || in.when == live::When::Start, static_cast<float>(k));
                    ImGui::EndCombo();
                }
            } else {
                ImGui::SetNextItemWidth(160);
                if (schizo::editor::field::Number(in.label, &v, lo, hi)) apply(i, true, static_cast<float>(v));
            }
            break;
        }
        case live::Kind::Float: {
            bool over = live::on(id);
            if (ImGui::Checkbox("##over", &over)) apply(i, over, live::value(id) < in.min ? in.min : live::value(id));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Override the engine's own value");
            ImGui::SameLine();
            float v = std::clamp(live::value(id), in.min, in.max);
            ImGui::SetNextItemWidth(160);
            ImGui::BeginDisabled(!over && !start);
            // A number follows the slider without a picture each step: the
            // picture is the one from before the drag started.
            if (schizo::editor::field::Number(in.label, &v, in.min, in.max, "%.2f")) {
                const bool keep = auto_picture_;
                if (ImGui::IsItemActivated() == false) auto_picture_ = false;
                apply(i, true, v);
                auto_picture_ = keep;
            }
            ImGui::EndDisabled();
            break;
        }
        }
        if (chg) ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (*in.help) ImGui::SetTooltip("%s\n\n%s%s", in.help, in.env, chg ? "  (changed from start)" : "");
            else          ImGui::SetTooltip("%s%s", in.env, chg ? "  (changed from start)" : "");
        }
        // Its variable, right-aligned -- where the row has room for it.
        const float item_end = ImGui::GetItemRectMax().x;
        const float env_w = ImGui::CalcTextSize(in.env).x;
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        if (right - env_w > item_end + 12.0f) {
            ImGui::SameLine();
            ImGui::SetCursorScreenPos(ImVec2(right - env_w, ImGui::GetCursorScreenPos().y));
            ImGui::TextDisabled("%s", in.env);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------------------
// The split over the viewport.
// ---------------------------------------------------------------------------
void LivePanel::draw_viewport_overlay(ImDrawList* dl, const ImVec2& mn, const ImVec2& mx, bool hovered) {
    if (!ready_ || !tex_ || !(compare_on_ || show_before_)) return;
    const float w = mx.x - mn.x;
    if (w < 10) return;
    const float t = show_before_ ? 1.0f : std::clamp(split_, 0.0f, 1.0f);
    const float x = mn.x + w * t;
    if (t > 0) dl->AddImage((ImTextureID)(void*)tex_, mn, ImVec2(x, mx.y), ImVec2(0, 0), ImVec2(t, 1));
    if (show_before_) {
        dl->AddText(ImVec2(mn.x + 8, mn.y + 6), IM_COL32(255, 220, 120, 255), before_label_);
        return;
    }
    // The divider, its handle, and what each side is.
    const ImGuiIO& io = ImGui::GetIO();
    const bool near = hovered && std::fabs(io.MousePos.x - x) < 8 && io.MousePos.y >= mn.y && io.MousePos.y <= mx.y;
    if (near && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dragging_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) dragging_ = false;
    if (dragging_) split_ = std::clamp((io.MousePos.x - mn.x) / w, 0.0f, 1.0f);
    if (near || dragging_) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    const ImU32 col = (near || dragging_) ? IM_COL32(255, 220, 120, 255) : IM_COL32(255, 255, 255, 200);
    dl->AddLine(ImVec2(x, mn.y), ImVec2(x, mx.y), IM_COL32(0, 0, 0, 160), 4.0f);
    dl->AddLine(ImVec2(x, mn.y), ImVec2(x, mx.y), col, 2.0f);
    const float cy = (mn.y + mx.y) * 0.5f;
    dl->AddCircleFilled(ImVec2(x, cy), 9, IM_COL32(0, 0, 0, 160));
    dl->AddCircleFilled(ImVec2(x, cy), 7, col);
    const char* left = before_label_[0] ? before_label_ : "before";
    const ImVec2 ls = ImGui::CalcTextSize(left);
    dl->AddRectFilled(ImVec2(x - ls.x - 14, mn.y + 4), ImVec2(x - 4, mn.y + 8 + ls.y), IM_COL32(0, 0, 0, 150), 3);
    dl->AddText(ImVec2(x - ls.x - 9, mn.y + 6), IM_COL32(255, 220, 120, 255), left);
    dl->AddRectFilled(ImVec2(x + 4, mn.y + 4), ImVec2(x + 44, mn.y + 8 + ls.y), IM_COL32(0, 0, 0, 150), 3);
    dl->AddText(ImVec2(x + 9, mn.y + 6), IM_COL32(255, 255, 255, 255), "now");
}

bool LivePanel::blocks_viewport_input() const { return dragging_; }

// ---------------------------------------------------------------------------
// GWS_TEST_LIVE: flips at given frames, for automated runs.
// ---------------------------------------------------------------------------
void LivePanel::test_step(uint64_t frame, bool* open) {
    struct Step { uint64_t frame; live::Id id; float value; bool on; };
    static const std::vector<Step> steps = [] {
        std::vector<Step> v;
        const char* e = std::getenv("GWS_TEST_LIVE");
        if (!e) return v;
        std::string s(e);
        size_t p = 0;
        while (p < s.size()) {
            size_t q = s.find(',', p);
            if (q == std::string::npos) q = s.size();
            const std::string tok = s.substr(p, q - p);
            p = q + 1;
            const size_t c = tok.find(':'), eq = tok.find('=');
            if (c == std::string::npos) continue;
            const std::string name = tok.substr(c + 1, eq == std::string::npos ? std::string::npos : eq - c - 1);
            live::Id id;
            if (!live::find(name.c_str(), id)) { spdlog::warn("[live] GWS_TEST_LIVE: no switch {}", name); continue; }
            const float val = eq == std::string::npos ? 1.0f : std::strtof(tok.c_str() + eq + 1, nullptr);
            const auto k = live::info(id).kind;
            const bool on = (k == live::Kind::Flag || k == live::Kind::FlagZero) ? val != 0.0f : true;
            v.push_back({static_cast<uint64_t>(std::strtoull(tok.c_str(), nullptr, 10)), id, val, on});
        }
        return v;
    }();
    static const bool open_it = std::getenv("GWS_TEST_LIVE_OPEN") != nullptr;
    if (open_it && open && frame == 2) *open = true;
    for (const Step& st : steps)
        if (st.frame == frame) apply(st.id, st.on, st.value);
}

}  // namespace schizo::editor
