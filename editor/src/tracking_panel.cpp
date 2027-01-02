#include "tracking_panel.h"
#include "number_field.h"

#include "profiler/calm_times.h"
#include "profiler/capture.h"
#include "profiler/gpumem.h"
#include "profiler/live_switches.h"
#include "profiler/memtrack.h"
#include "profiler/memwatch.h"
#include "profiler/profiler.h"
#include "profiler/sampler.h"
#include "profiler/trace.h"
#include "profiler/watch.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cstdint>

namespace schizo::editor {
namespace {

namespace tr = gws::trace;
std::string count_str(double v);   // "1.25 M"

struct Loaded {
    tr::Capture cap;
    tr::Summary sum;
    std::string label;
    bool        ok = false;
    void set(tr::Capture c, std::string l) {
        cap = std::move(c);
        sum = tr::summarize(cap);
        label = std::move(l);
        ok = !cap.empty();
    }
};

struct State {
    Loaded a, b;
    tr::Comparison cmp;
    bool   cmp_dirty = true;
    bool   follow = false;
    double follow_next = 0.0;
    int    sel_frame = -1;
    double v0 = 0.0, v1 = 0.0;           // the timeline's view (us)
    std::string highlight;                // a zone picked in the timeline or the table
    char   filter[64] = "";
    char   cmp_filter[64] = "";
    std::vector<std::filesystem::path> files;
    double files_at = -1e9;
    int    file_sel = 0;
    std::string status;
    std::string saving;                   // the file being written
    bool   goto_timeline = false;
    int    zone_sort = 2;                 // the Zones table's sort column
    bool   zone_asc = false;
    // Lines (the sampler, D4)
    char   sample_zone[96] = "";
    float  sample_secs = 3.0f;
    bool   sampling = false;              // this window started the run
    bool   have_sample = false;
    gws::sampler::Result sample;
    // Memory over minutes (D5)
    char   site_zone[96] = "";
    float  site_secs = 10.0f;
    bool   finding = false;               // this window started a site watch
    bool   have_sites = false;
    gws::memwatch::Sites sites;
    // A program on another computer (profiler/watch.h)
    bool   far = false;
    bool   far_was_on = false;
    char   address[96] = "";
    char   code[32] = "";
    std::string far_text;                 // the last capture, as its file
    gws::watch::Viewer viewer;
};

State& st() { static State s; return s; }

std::string now_label() {
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char b[32];
    std::strftime(b, sizeof b, "%H:%M:%S", std::localtime(&t));
    return b;
}

ImU32 zone_color(const char* name, bool gpu, bool lit) {
    const size_t h = std::hash<std::string_view>{}(name);
    const float hue = float(h % 1000) / 1000.0f;
    const float sat = gpu ? 0.45f : 0.55f, val = lit ? 1.0f : 0.78f;
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(hue, sat, val, r, g, b);
    return ImGui::GetColorU32(ImVec4(r, g, b, 1.0f));
}

void select_frame(State& s, int fi) {
    const auto& fr = s.a.cap.frames;
    if (fi < 0 || fi >= int(fr.size())) return;
    s.sel_frame = fi;
    const double pad = fr[fi].dur_us * 0.04;
    s.v0 = fr[fi].begin_us - pad;
    s.v1 = fr[fi].begin_us + fr[fi].dur_us + pad;
}

void set_a(State& s, tr::Capture c, std::string label) {
    s.a.set(std::move(c), std::move(label));
    s.cmp_dirty = true;
    if (!s.a.ok) { s.sel_frame = -1; return; }
    // The slowest frame first: that is usually the question.
    int worst = 0;
    for (int i = 0; i < int(s.a.cap.frames.size()); ++i)
        if (s.a.cap.frames[i].dur_us > s.a.cap.frames[worst].dur_us) worst = i;
    if (s.sel_frame < 0 || s.sel_frame >= int(s.a.cap.frames.size()) || !s.follow) select_frame(s, worst);
}

void refresh_files(State& s, const std::string& dir) {
    s.files.clear();
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".json") s.files.push_back(e.path());
    // The spike catcher's files too (newest first with the rest).
    if (const std::string sd = tr::spike_dir(); !sd.empty())
        for (const auto& e : std::filesystem::directory_iterator(sd, ec))
            if (e.is_regular_file(ec) && e.path().extension() == ".json") s.files.push_back(e.path());
    std::sort(s.files.begin(), s.files.end(), [](const auto& x, const auto& y) {
        std::error_code e1, e2;
        return std::filesystem::last_write_time(x, e1) > std::filesystem::last_write_time(y, e2);
    });
    s.file_sel = std::clamp(s.file_sel, 0, std::max(0, int(s.files.size()) - 1));
}

bool load_into(Loaded& l, const std::filesystem::path& p, std::string& status) {
    tr::Capture c;
    std::string err;
    const auto u8 = p.u8string();
    const std::string path(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (!tr::load(path, c, &err)) { status = "Could not read: " + err; return false; }
    const auto n = p.filename().u8string();
    l.set(std::move(c), std::string(reinterpret_cast<const char*>(n.data()), n.size()));
    status.clear();
    return true;
}

// ---------------------------------------------------------------------------
// Timeline
// ---------------------------------------------------------------------------
// A slow frame's cause (capture.h diagnose), as a colour: the frame strip
// says at a glance what kind of slow each slow frame was.
ImU32 cause_color(tr::Cause c) {
    switch (c) {
        case tr::Cause::CpuWork: return IM_COL32(235, 150, 50, 255);    // orange
        case tr::Cause::GpuWork: return IM_COL32(170, 90, 230, 255);    // purple
        case tr::Cause::Display: return IM_COL32(70, 150, 235, 255);    // blue
        case tr::Cause::Outside: return IM_COL32(150, 150, 150, 255);   // grey
        case tr::Cause::Stall:   return IM_COL32(230, 60, 55, 255);     // red
    }
    return IM_COL32(255, 255, 255, 255);
}

const tr::FrameVerdict* verdict_of(const State& s, int frame) {
    for (const auto& v : s.a.sum.verdicts) if (int(v.frame) == frame) return &v;
    return nullptr;
}

void draw_frame_strip(State& s) {
    const auto& fr = s.a.cap.frames;
    if (fr.empty()) return;
    const float h = 46.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = std::max(50.0f, ImGui::GetContentRegionAvail().x);
    ImGui::InvisibleButton("##frames", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg));
    double top = 0.0;
    for (const auto& f : fr) top = std::max(top, f.dur_us);
    top = std::max(top, 1.0);
    const double med = s.a.sum.frame_p50 * 1000.0;
    const float bw = w / float(fr.size());
    // 16.7 and 33.3 ms lines.
    for (double ms : {16.667, 33.333}) {
        if (ms * 1000.0 > top) continue;
        const float y = p0.y + h - float(ms * 1000.0 / top) * h;
        dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + w, y), IM_COL32(255, 255, 255, 40));
    }
    for (size_t i = 0; i < fr.size(); ++i) {
        const float x0 = p0.x + float(i) * bw, x1 = x0 + std::max(1.0f, bw - 1.0f);
        const float y0 = p0.y + h - float(fr[i].dur_us / top) * h;
        const double d = fr[i].dur_us;
        const tr::FrameVerdict* v = verdict_of(s, int(i));
        const ImU32 col = v                    ? cause_color(v->cause)
                        : d > 1.25 * med       ? IM_COL32(230, 190, 60, 255)
                                               : IM_COL32(90, 180, 110, 255);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, p0.y + h), col);
        if (int(i) == s.sel_frame) dl->AddRect(ImVec2(x0 - 1, p0.y), ImVec2(x1 + 1, p0.y + h), IM_COL32(255, 255, 255, 255));
    }
    if (hovered) {
        const int i = std::clamp(int((ImGui::GetIO().MousePos.x - p0.x) / bw), 0, int(fr.size()) - 1);
        if (const tr::FrameVerdict* v = verdict_of(s, i))
            ImGui::SetTooltip("frame %llu: %.3f ms -- %s\n%s", static_cast<unsigned long long>(fr[i].index),
                              fr[i].dur_us / 1000.0, tr::cause_name(v->cause), v->text.c_str());
        else
            ImGui::SetTooltip("frame %llu: %.3f ms", static_cast<unsigned long long>(fr[i].index), fr[i].dur_us / 1000.0);
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) select_frame(s, i);
    }
    // The legend, and why the selected frame was slow.
    if (!s.a.sum.verdicts.empty()) {
        const tr::Cause all[] = {tr::Cause::CpuWork, tr::Cause::GpuWork, tr::Cause::Display, tr::Cause::Outside, tr::Cause::Stall};
        for (tr::Cause c : all) {
            ImGui::ColorButton(tr::cause_name(c), ImGui::ColorConvertU32ToFloat4(cause_color(c)),
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(10, 10));
            ImGui::SameLine(0, 4);
            ImGui::TextDisabled("%s", tr::cause_name(c));
            ImGui::SameLine(0, 12);
        }
        ImGui::NewLine();
    }
    if (const tr::FrameVerdict* v = s.sel_frame >= 0 ? verdict_of(s, s.sel_frame) : nullptr) {
        ImGui::PushStyleColor(ImGuiCol_Text, cause_color(v->cause));
        ImGui::TextUnformatted(tr::cause_name(v->cause));
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", v->text.c_str());
    }
}

void draw_timeline(State& s) {
    const tr::Capture& c = s.a.cap;
    if (s.v1 <= s.v0) { s.v0 = 0; s.v1 = c.frames.back().begin_us + c.frames.back().dur_us; }
    constexpr float kName = 150.0f, kRow = 17.0f, kRuler = 18.0f;
    constexpr uint32_t kMaxDepth = 14;
    // Lanes.
    float total_h = kRuler;
    for (const auto& t : c.tracks) total_h += kRow * float(std::min(t.max_depth, kMaxDepth) + 1) + 4.0f;

    ImGui::BeginChild("##timeline", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoMove);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(100.0f, ImGui::GetContentRegionAvail().x);
    const float plot_w = width - kName;
    ImGui::InvisibleButton("##tl_area", ImVec2(width, std::max(total_h, ImGui::GetContentRegionAvail().y)));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const double span = s.v1 - s.v0;
    auto to_x = [&](double us) { return origin.x + kName + float((us - s.v0) / span) * plot_w; };
    auto to_us = [&](float x) { return s.v0 + double(x - origin.x - kName) / plot_w * span; };

    // Zoom (wheel, about the cursor) and pan (drag).
    if (hovered && io.MouseWheel != 0.0f && io.MousePos.x > origin.x + kName) {
        const double at = to_us(io.MousePos.x);
        const double f = io.MouseWheel > 0 ? 0.8 : 1.25;
        s.v0 = at - (at - s.v0) * f;
        s.v1 = at + (s.v1 - at) * f;
        if (s.v1 - s.v0 < 1.0) s.v1 = s.v0 + 1.0;   // 1 us at the closest
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        const double d = double(io.MouseDelta.x) / plot_w * (s.v1 - s.v0);
        s.v0 -= d; s.v1 -= d;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) select_frame(s, s.sel_frame);

    const ImVec2 clip0(origin.x + kName, origin.y), clip1(origin.x + width, origin.y + total_h);
    // Ruler: ticks at a round step.
    {
        // 1, 2, 5 x 10^n: about ten ticks across.
        const double raw = span / 10.0, p10 = std::pow(10.0, std::floor(std::log10(std::max(raw, 1e-3))));
        const double m = raw / p10;
        const double step = (m < 2.0 ? 2.0 : m < 5.0 ? 5.0 : 10.0) * p10;
        const double frame0 = s.sel_frame >= 0 ? c.frames[s.sel_frame].begin_us : 0.0;
        dl->PushClipRect(clip0, clip1, true);
        for (double t = std::ceil((s.v0 - frame0) / step) * step + frame0; t < s.v1; t += step) {
            const float x = to_x(t);
            dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + total_h), IM_COL32(255, 255, 255, 18));
            char b[32];
            const double rel = (t - frame0) / 1000.0;
            std::snprintf(b, sizeof b, step >= 1000.0 ? "%.0f ms" : step >= 100.0 ? "%.1f ms" : "%.3f ms", rel);
            dl->AddText(ImVec2(x + 2, origin.y + 1), IM_COL32(200, 200, 200, 200), b);
        }
        // Frame boundaries.
        for (const auto& f : c.frames) {
            if (f.begin_us < s.v0 || f.begin_us > s.v1) continue;
            const float x = to_x(f.begin_us);
            dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + total_h), IM_COL32(255, 255, 255, 70));
        }
        dl->PopClipRect();
    }

    const tr::CapZone* hover_zone = nullptr;
    const tr::CapTrack* hover_track = nullptr;
    float y = origin.y + kRuler;
    for (const auto& t : c.tracks) {
        const uint32_t depth = std::min(t.max_depth, kMaxDepth);
        const float lane_h = kRow * float(depth + 1);
        dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(origin.x + width, y + lane_h + 2), IM_COL32(255, 255, 255, t.gpu ? 10 : 6));
        dl->AddText(ImVec2(origin.x + 4, y + 1), t.gpu ? IM_COL32(170, 200, 255, 255) : IM_COL32(220, 220, 220, 255), t.name.c_str());
        dl->PushClipRect(ImVec2(clip0.x, y), ImVec2(clip1.x, y + lane_h + 2), true);
        for (const auto& z : t.zones) {
            if (z.start_us > s.v1) break;
            if (z.start_us + z.dur_us < s.v0 || z.depth > kMaxDepth) continue;
            const float x0 = to_x(z.start_us), x1 = to_x(z.start_us + z.dur_us);
            if (x1 - x0 < 0.35f) continue;
            const float zy = y + kRow * float(z.depth);
            const bool lit = !s.highlight.empty() && s.highlight == z.name;
            dl->AddRectFilled(ImVec2(x0, zy + 1), ImVec2(std::max(x1, x0 + 1.0f), zy + kRow - 1), zone_color(z.name, t.gpu, lit));
            if (lit) dl->AddRect(ImVec2(x0, zy + 1), ImVec2(std::max(x1, x0 + 1.0f), zy + kRow - 1), IM_COL32(255, 255, 255, 255));
            if (x1 - x0 > 28.0f) {
                char b[160];
                std::snprintf(b, sizeof b, "%s %.3f", z.name, z.dur_us / 1000.0);
                const float tx = std::max(x0, clip0.x) + 2.0f;
                dl->PushClipRect(ImVec2(std::max(x0, clip0.x), zy), ImVec2(std::min(x1, clip1.x), zy + kRow), true);
                dl->AddText(ImVec2(tx, zy + 1), IM_COL32(15, 15, 15, 255), b);
                dl->PopClipRect();
            }
            if (hovered && io.MousePos.x >= x0 && io.MousePos.x <= std::max(x1, x0 + 1.0f) && io.MousePos.y >= zy &&
                io.MousePos.y < zy + kRow)
                { hover_zone = &z; hover_track = &t; }
        }
        // Warnings and errors on the main thread's lane; events (a scene
        // loaded, Play, a reload, a switch flipped) as blue marks.
        if (&t == &c.tracks.front())
            for (const auto& in : c.instants) {
                if (in.ts_us < s.v0 || in.ts_us > s.v1) continue;
                if (in.level < 1) {
                    if (in.category != "event") continue;
                    const float x = to_x(in.ts_us);
                    dl->AddLine(ImVec2(x, y), ImVec2(x, y + lane_h), IM_COL32(90, 170, 255, 160));
                    dl->AddCircleFilled(ImVec2(x, y + 4), 3.5f, IM_COL32(90, 170, 255, 255));
                    if (hovered && std::fabs(io.MousePos.x - x) < 4 && io.MousePos.y >= y && io.MousePos.y < y + 9)
                        ImGui::SetTooltip("%s", in.message.c_str());
                    continue;
                }
                const float x = to_x(in.ts_us);
                dl->AddTriangleFilled(ImVec2(x - 4, y), ImVec2(x + 4, y), ImVec2(x, y + 7),
                                      in.level >= 2 ? IM_COL32(255, 60, 50, 255) : IM_COL32(255, 200, 40, 255));
                if (hovered && std::fabs(io.MousePos.x - x) < 4 && io.MousePos.y >= y && io.MousePos.y < y + 8)
                    ImGui::SetTooltip("%s", in.message.c_str());
            }
        dl->PopClipRect();
        y += lane_h + 4.0f;
    }
    if (hover_zone) {
        const int fi = c.frame_at(hover_zone->start_us);
        ImGui::BeginTooltip();
        ImGui::Text("%s", hover_zone->name);
        ImGui::Text("%.3f ms", hover_zone->dur_us / 1000.0);
        if (fi >= 0)
            ImGui::TextDisabled("%s, frame %llu, at %.3f ms", hover_track->name.c_str(),
                                static_cast<unsigned long long>(c.frames[fi].index),
                                (hover_zone->start_us - c.frames[fi].begin_us) / 1000.0);
        for (const auto& z : s.a.sum.zones)
            if (z.gpu == hover_track->gpu && z.name == hover_zone->name) {
                ImGui::TextDisabled("over the capture: %.3f ms a frame, x%.1f, p95 %.3f ms, longest %.3f ms", z.ms_per_frame,
                                    z.calls_per_frame, z.p95_frame_ms, z.max_call_ms);
                break;
            }
        if (hover_zone->stats >= 0 && static_cast<size_t>(hover_zone->stats) < c.gpu_stats.size()) {
            const auto& st = c.gpu_stats[static_cast<size_t>(hover_zone->stats)];
            ImGui::Separator();
            ImGui::Text("vertices %s, primitives %s (%s after clipping)", count_str(double(st[0])).c_str(),
                        count_str(double(st[1])).c_str(), count_str(double(st[4])).c_str());
            ImGui::Text("vertex shader %s, pixel shader %s, compute shader %s", count_str(double(st[2])).c_str(),
                        count_str(double(st[5])).c_str(), count_str(double(st[6])).c_str());
            if (const double px = s.a.sum.counter_mean.count("gpu.scene_pixels") ? s.a.sum.counter_mean.at("gpu.scene_pixels") : 0.0; px > 0)
                ImGui::TextDisabled("pixel shader runs %.2f per scene pixel", double(st[5]) / px);
        }
        ImGui::EndTooltip();
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && io.MouseDragMaxDistanceSqr[0] < 16.0f)
            s.highlight = hover_zone->name;
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// Zones, memory, issues, compare
// ---------------------------------------------------------------------------
std::string count_str(double v) {
    char b[32];
    if (v >= 1e9)      std::snprintf(b, sizeof b, "%.2f G", v / 1e9);
    else if (v >= 1e6) std::snprintf(b, sizeof b, "%.2f M", v / 1e6);
    else if (v >= 1e3) std::snprintf(b, sizeof b, "%.1f k", v / 1e3);
    else               std::snprintf(b, sizeof b, "%.0f", v);
    return b;
}

// What each GPU pass did a frame (GWS_GPU_STATS): time says a pass is slow,
// these say why -- pixels shaded over and over, more vertices than needed.
void draw_gpu_work(State& s) {
    std::vector<const tr::ZoneStat*> rows;
    for (const auto& z : s.a.sum.zones)
        if (z.gpu && z.has_stats) rows.push_back(&z);
    const double px = s.a.sum.counter_mean.count("gpu.scene_pixels") ? s.a.sum.counter_mean.at("gpu.scene_pixels") : 0.0;
    if (rows.empty()) {
        ImGui::TextWrapped("No GPU pass was counted in this capture. Tick \"Count GPU work\" (GWS_GPU_STATS=1), record, "
                           "and capture again: every GPU pass then carries its vertices, primitives and shader runs.");
        return;
    }
    ImGui::TextDisabled("Each a frame, averaged over the frames the pass ran in.%s", px > 0 ? "" : " (No scene size recorded: no per-pixel column.)");
    if (px > 0) { ImGui::SameLine(); ImGui::TextDisabled("Scene: %s pixels.", count_str(px).c_str()); }
    if (!ImGui::BeginTable("##gpuwork", 9, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                               ImGuiTableFlags_BordersInnerV))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("ms / frame", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("vertices", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("primitives", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("drawn", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("vertex sh.", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("pixel sh.", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("per pixel", ImGuiTableColumnFlags_WidthFixed, 70);
    ImGui::TableSetupColumn("compute sh.", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableHeadersRow();
    const char* tips[9] = {"", "", "Vertices fed in (input assembly)", "Primitives fed in", "Primitives left after clipping",
                           "Vertex shader runs", "Pixel (fragment) shader runs", "Pixel shader runs per pixel of the scene: "
                           "over 1 for a full-screen pass means overdraw (or a target larger than the scene)", "Compute shader runs"};
    for (int col = 2; col < 9; ++col) {
        ImGui::TableSetColumnIndex(col);
        if (ImGui::IsItemHovered() || (ImGui::TableGetColumnFlags(col) & ImGuiTableColumnFlags_IsHovered)) ImGui::SetTooltip("%s", tips[col]);
    }
    for (const tr::ZoneStat* z : rows) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable(z->name.c_str(), s.highlight == z->name, ImGuiSelectableFlags_SpanAllColumns)) s.highlight = z->name;
        ImGui::TableNextColumn(); ImGui::Text("%.3f", z->ms_per_frame);
        const double* v = z->stats_per_frame;
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[0]).c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[1]).c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[4]).c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[2]).c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[5]).c_str());
        ImGui::TableNextColumn();
        if (px > 0 && v[5] > 0) ImGui::Text("%.2f", v[5] / px); else ImGui::TextDisabled("-");
        ImGui::TableNextColumn(); ImGui::TextUnformatted(count_str(v[6]).c_str());
    }
    ImGui::EndTable();
}

void draw_zones(State& s) {
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##zf", "filter zones", s.filter, sizeof s.filter);
    ImGui::SameLine();
    ImGui::TextDisabled("%zu zones; ms a frame are every thread's time summed, nested zones counted in their parents too",
                        s.a.sum.zones.size());
    int& sort_col = s.zone_sort;
    bool& asc = s.zone_asc;
    if (!ImGui::BeginTable("##zones", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable |
                                             ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Zone", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("ms / frame", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending, 90);
    ImGui::TableSetupColumn("calls / frame", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn("p95 ms", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn("longest ms", ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableHeadersRow();
    if (ImGuiTableSortSpecs* ss = ImGui::TableGetSortSpecs(); ss && ss->SpecsDirty && ss->SpecsCount > 0) {
        sort_col = ss->Specs[0].ColumnIndex;
        asc = ss->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
        ss->SpecsDirty = false;
    }
    std::vector<const tr::ZoneStat*> rows;
    const std::string f = s.filter;
    for (const auto& z : s.a.sum.zones)
        if (f.empty() || z.name.find(f) != std::string::npos) rows.push_back(&z);
    auto key = [&](const tr::ZoneStat* z) -> double {
        switch (sort_col) {
            case 3: return z->calls_per_frame;
            case 4: return z->p95_frame_ms;
            case 5: return z->max_call_ms;
            default: return z->ms_per_frame;
        }
    };
    if (sort_col == 0) std::sort(rows.begin(), rows.end(), [&](auto x, auto y) { return asc ? x->name < y->name : x->name > y->name; });
    else if (sort_col == 1) std::sort(rows.begin(), rows.end(), [&](auto x, auto y) { return asc ? x->gpu < y->gpu : x->gpu > y->gpu; });
    else std::sort(rows.begin(), rows.end(), [&](auto x, auto y) { return asc ? key(x) < key(y) : key(x) > key(y); });
    ImGuiListClipper clip;
    clip.Begin(int(rows.size()));
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const tr::ZoneStat& z = *rows[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (ImGui::Selectable(z.name.c_str(), s.highlight == z.name, ImGuiSelectableFlags_SpanAllColumns)) s.highlight = z.name;
            ImGui::PopID();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(z.gpu ? "GPU" : "CPU");
            ImGui::TableNextColumn(); ImGui::Text("%.3f", z.ms_per_frame);
            ImGui::TableNextColumn(); ImGui::Text("%.1f", z.calls_per_frame);
            ImGui::TableNextColumn(); ImGui::Text("%.3f", z.p95_frame_ms);
            ImGui::TableNextColumn(); ImGui::Text("%.3f", z.max_call_ms);
        }
    ImGui::EndTable();
}

void plot_counter(const tr::Capture& c, const char* name, const char* label) {
    auto it = c.counters.find(name);
    if (it == c.counters.end()) return;
    std::vector<float> v;
    v.reserve(it->second.size());
    float last = 0.0f, lo = 1e30f, hi = -1e30f;
    bool any = false;
    for (double x : it->second) {
        if (!std::isnan(x)) { last = float(x); any = true; }
        v.push_back(last);
        if (any) { lo = std::min(lo, last); hi = std::max(hi, last); }
    }
    if (!any) return;
    char ov[160];
    std::snprintf(ov, sizeof ov, "%s  %.4g (min %.4g, max %.4g)", label, double(v.back()), double(lo), double(hi));
    const float pad = (hi - lo) * 0.1f + 1e-3f;
    ImGui::PlotLines((std::string("##") + name).c_str(), v.data(), int(v.size()), 0, ov, lo - pad, hi + pad,
                     ImVec2(ImGui::GetContentRegionAvail().x, 48));
}

void draw_over_minutes(State& s);

void draw_memory(State& s) {
    const tr::Capture& c = s.a.cap;
    ImGui::SeparatorText("Over the capture");
    plot_counter(c, "frame_ms", "frame ms");
    plot_counter(c, "mem.heap_live_MB", "heap MB");
    plot_counter(c, "proc.private_MB", "process private MB");
    plot_counter(c, "mem.allocs", "heap allocations a frame");
    plot_counter(c, "mem.alloc_KB", "KB allocated a frame");
    plot_counter(c, "gpu.mem_live_MB", "GPU memory MB (tracked)");
    plot_counter(c, "gpu.driver_usage_MB", "GPU memory MB (the driver's)");
    plot_counter(c, "cmd.draws", "draws a frame");
    plot_counter(c, "cmd.barriers", "barriers a frame");
    plot_counter(c, "cmd.copy_KB", "KB copied on the GPU a frame");

    if (s.far) { ImGui::TextDisabled("Who holds the memory, and what grows over minutes, is only shown for this program."); return; }
    ImGui::SeparatorText("Live now: who holds the memory");
    constexpr double MB = 1024.0 * 1024.0;
    if (ImGui::BeginTable("##live", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        if (gws::mem::active()) {
            static gws::profile::Calm<decltype(gws::mem::zones())> held;
            const auto& zs = held.get(ImGui::GetTime(), [] {
                auto all = gws::mem::zones();
                std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return x.live_bytes > y.live_bytes; });
                return all;
            });
            ImGui::TextDisabled("CPU heap, by the zone that allocated");
            for (size_t i = 0; i < zs.size() && i < 14; ++i)
                ImGui::Text("%8.2f MB  x%-7lld %s", double(zs[i].live_bytes) / MB, static_cast<long long>(zs[i].live_count), zs[i].zone);
        } else {
            ImGui::TextDisabled("The memory hook is off (GWS_MEMTRACK=0, or a shared C++ runtime).");
        }
        ImGui::TableNextColumn();
        if (gws::gpumem::active()) {
            ShowGpuMemoryKinds();
            static gws::profile::Calm<decltype(gws::gpumem::sites())> held;
            const auto& ss = held.get(ImGui::GetTime(), [] {
                auto all = gws::gpumem::sites();
                std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return x.live_bytes > y.live_bytes; });
                return all;
            });
            ImGui::TextDisabled("GPU memory, by the file:line that allocated");
            for (size_t i = 0; i < ss.size() && i < 14; ++i) {
                if (ss[i].live_bytes <= 0) break;
                ImGui::Text("%8.2f MB  x%-5lld %s", double(ss[i].live_bytes) / MB, static_cast<long long>(ss[i].live_count), ss[i].site);
            }
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Over minutes: what keeps growing");
    draw_over_minutes(s);
}

// Memory over minutes (profiler/memwatch.h): what rises steadily, and where
// a zone's memory is made.
void draw_over_minutes(State& s) {
    namespace mw = gws::memwatch;
    const double per = mw::period_s();
    const size_t n = mw::samples();
    ImGui::TextDisabled("A sample every %.1f s, %.1f min so far (an hour kept). Judged over the last 10 min once 3 are seen.",
                        per, double(std::min<size_t>(n, 3600)) * per / 60.0);
    const std::vector<mw::Growth> gs = mw::growth();
    const std::vector<mw::Series> ser = mw::snapshot(8);
    auto plot = [&](const mw::Series& x, float height) {
        float lo = 1e30f, hi = -1e30f;
        for (float v : x.values) if (std::isfinite(v)) { lo = std::min(lo, v); hi = std::max(hi, v); }
        if (lo > hi) return;
        std::vector<float> v(x.values);
        for (float& f : v) if (!std::isfinite(f)) f = lo;
        char ov[160];
        std::snprintf(ov, sizeof ov, "%s %s: %.1f %s", x.kind.c_str(), x.name.c_str(), v.back(), x.unit.c_str());
        const float pad = std::max(0.01f, (hi - lo) * 0.1f);
        ImGui::PlotLines((std::string("##mw") + x.kind + x.name).c_str(), v.data(), int(v.size()), 0, ov, lo - pad, hi + pad,
                         ImVec2(ImGui::GetContentRegionAvail().x, height));
    };
    if (gs.empty()) {
        ImGui::TextUnformatted("Nothing rises steadily.");
    } else {
        for (size_t i = 0; i < gs.size(); ++i) {
            const mw::Growth& g = gs[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s %s: %+.2f %s/min for %.1f min (%.1f -> %.1f)", g.kind.c_str(),
                               g.name.c_str(), g.rate_per_min, g.unit.c_str(), g.minutes, g.from, g.to);
            if (g.kind == "zone") {
                ImGui::SameLine();
                ImGui::BeginDisabled(mw::finding_sites());
                if (ImGui::SmallButton("Find where")) {
                    std::snprintf(s.site_zone, sizeof s.site_zone, "%s", g.name.c_str());
                    s.finding = mw::find_alloc_sites(s.site_zone, s.site_secs);
                }
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("Record the call stacks of the zone's allocations for a while,\nand name the lines that keep what they allocate.");
            }
            for (const mw::Series& x : ser)
                if (x.kind == g.kind && x.name == g.name) plot(x, 36);
            ImGui::PopID();
        }
    }
    if (ImGui::TreeNode("Totals and the largest")) {
        for (const mw::Series& x : ser) plot(x, 32);
        ImGui::TreePop();
    }

    ImGui::SeparatorText("Where a zone's memory is made");
    ImGui::SetNextItemWidth(260);
    ImGui::InputTextWithHint("Zone##sites", "the zone that allocates", s.site_zone, sizeof s.site_zone);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    schizo::editor::field::Number("seconds##sites", &s.site_secs, 2.0f, 60.0f, "%.0f s");
    ImGui::SameLine();
    const bool busy = mw::finding_sites();
    ImGui::BeginDisabled(busy || s.site_zone[0] == 0);
    if (ImGui::Button(busy ? "Recording..." : "Find where")) s.finding = mw::find_alloc_sites(s.site_zone, s.site_secs);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Record the call stack of one allocation in 16 made in this zone (the innermost zone open),\n"
                          "then say which lines allocated what is still held -- the line a leak comes from.");
    if (s.finding) {
        mw::Sites r;
        if (mw::take_alloc_sites(r)) { s.sites = std::move(r); s.have_sites = true; s.finding = false; }
    }
    if (!s.have_sites) return;
    const mw::Sites& r = s.sites;
    ImGui::TextDisabled("%s, %.0f s, 1 in %u: %zu allocations recorded -- %s", r.zone.c_str(), r.seconds, r.every, r.recorded, r.note.c_str());
    if (r.recorded == 0) { ImGui::TextUnformatted("Nothing was allocated in that zone meanwhile."); return; }
    if (ImGui::BeginTable("##sites", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                                            ImGuiTableFlags_Resizable, ImVec2(0, 220))) {
        ImGui::TableSetupColumn("share", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("held / made", ImGuiTableColumnFlags_WidthFixed, 140);
        ImGui::TableSetupColumn("where", ImGuiTableColumnFlags_WidthFixed, 300);
        ImGui::TableSetupColumn("function");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < r.sites.size() && i < 100; ++i) {
            const mw::Site& x = r.sites[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%5.1f%%", x.pct);
            ImGui::TableNextColumn();
            ImGui::Text("%.0f / %.0f KB", double(x.held) / 1024.0, double(x.bytes) / 1024.0);
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(i));
            if (x.where.find(".cpp:") != std::string::npos || x.where.find(".h:") != std::string::npos) {
                if (ImGui::SmallButton("open")) gws::sampler::open_in_editor(x.where);
                ImGui::SameLine();
            }
            const size_t a = x.where.find_last_of("/\\");
            ImGui::TextUnformatted(a == std::string::npos ? x.where.c_str() : x.where.c_str() + a + 1);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s%s%s", x.where.c_str(), x.callers.empty() ? "" : "\nfrom ", x.callers.c_str());
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(x.func.c_str());
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Copy as text##sites")) ImGui::SetClipboardText(mw::format_sites(r, 40).c_str());
}

// Inside a zone, down to the line: the sampler (profiler/sampler.h).
void draw_lines(State& s) {
    namespace sm = gws::sampler;
    if (s.sample_zone[0] == 0 && !s.highlight.empty())
        std::snprintf(s.sample_zone, sizeof s.sample_zone, "%s", s.highlight.c_str());
    ImGui::SetNextItemWidth(260);
    ImGui::InputTextWithHint("Zone", "empty: the whole main thread", s.sample_zone, sizeof s.sample_zone);
    ImGui::SetItemTooltip("Keep the samples taken while this zone is open (at any depth).\n"
                          "A zone clicked in the timeline or the Zones table is filled in here.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    schizo::editor::field::Number("seconds", &s.sample_secs, 1.0f, 15.0f, "%.0f s");
    ImGui::SameLine();
    const bool busy = sm::running();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(busy ? "Sampling..." : "Sample")) s.sampling = sm::start(s.sample_zone, s.sample_secs);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Stop the main thread about every 1 ms for a few microseconds, read its call stack,\n"
                          "and say which functions and lines the time went to -- at full speed.");
    if (s.sampling) {
        sm::Result r;
        if (sm::take_result(r)) { s.sample = std::move(r); s.have_sample = true; s.sampling = false; }
    }
    if (!s.have_sample) {
        ImGui::TextDisabled("Pick a zone (or none), then Sample. The result names functions and file:line from the build's line tables.");
        return;
    }
    const sm::Result& r = s.sample;
    ImGui::TextDisabled("%.0f s%s%s: %zu samples, %zu kept -- %s", r.seconds, r.zone.empty() ? "" : " in ", r.zone.c_str(),
                        r.taken, r.kept, r.symbols.c_str());
    if (r.kept == 0) { ImGui::TextUnformatted("No sample had the zone open: is it on the main thread, and running?"); return; }
    auto short_where = [](const std::string& w) {
        const size_t a = w.find_last_of("/\\");
        if (a == std::string::npos || a == 0) return w;
        const size_t b = w.find_last_of("/\\", a - 1);
        return b == std::string::npos ? w : w.substr(b + 1);
    };
    auto table = [&](const char* id, const std::vector<sm::LineStat>& rows, bool openable) {
        if (!ImGui::BeginTable(id, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                                          ImGuiTableFlags_Resizable, ImVec2(0, 220))) return;
        ImGui::TableSetupColumn("share", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("where", ImGuiTableColumnFlags_WidthFixed, 300);
        ImGui::TableSetupColumn("function");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < rows.size() && i < 200; ++i) {
            const auto& l = rows[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%5.1f%%", l.pct);
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(i));
            const bool has_line = openable && (l.where.find(".cpp:") != std::string::npos ||
                                  l.where.find(".h:") != std::string::npos);
            if (has_line) {
                if (ImGui::SmallButton("open")) sm::open_in_editor(l.where);
                ImGui::SetItemTooltip("%s\nOpen in VS Code (code -g)", l.where.c_str());
                ImGui::SameLine();
            }
            ImGui::TextUnformatted(short_where(l.where).c_str());
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(l.func.c_str());
        }
        ImGui::EndTable();
    };
    ImGui::SeparatorText("Lines in our code (the line that ran, or the call it was in)");
    table("##lines", r.lines, true);
    ImGui::SeparatorText("Innermost frame (the driver or the OS included)");
    table("##top", r.top, true);
    ImGui::SeparatorText("Functions");
    if (ImGui::BeginTable("##funcs", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, ImVec2(0, 220))) {
        ImGui::TableSetupColumn("total", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("self", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("function");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < r.funcs.size() && i < 200; ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%5.1f%%", r.funcs[i].total_pct);
            ImGui::TableNextColumn(); ImGui::Text("%5.1f%%", r.funcs[i].self_pct);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(r.funcs[i].func.c_str());
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Copy as text")) ImGui::SetClipboardText(sm::format(r, 40).c_str());
}

void draw_issues(State& s) {
    if (s.a.sum.issues.empty()) { ImGui::TextDisabled("Nothing found."); return; }
    for (size_t i = 0; i < s.a.sum.issues.size(); ++i) {
        const tr::Issue& is = s.a.sum.issues[i];
        const ImVec4 col = is.level >= 2 ? ImVec4(1.0f, 0.4f, 0.35f, 1) : is.level == 1 ? ImVec4(1.0f, 0.8f, 0.3f, 1) : ImVec4(0.7f, 0.75f, 0.8f, 1);
        ImGui::PushID(int(i));
        ImGui::TextColored(col, "%s", is.level >= 2 ? "[!!]" : is.level == 1 ? "[! ]" : "[  ]");
        ImGui::SameLine();
        if (is.ts_us >= 0.0) {
            if (ImGui::Selectable(is.text.c_str())) {
                select_frame(s, s.a.cap.frame_at(is.ts_us));
                s.goto_timeline = true;
            }
            ImGui::SetItemTooltip("Show it in the timeline");
        } else {
            ImGui::TextWrapped("%s", is.text.c_str());
        }
        ImGui::PopID();
    }
}

void draw_compare(State& s) {
    if (!s.a.ok || !s.b.ok) {
        ImGui::TextWrapped("Two captures: A is the one shown, B the one to compare it with. Take or open a capture, "
                           "\"Keep as B\", change something (a setting, a scene, a build), take or open another.");
        return;
    }
    if (s.cmp_dirty) { s.cmp = tr::compare(s.a.cap, s.b.cap); s.cmp_dirty = false; }
    const auto& c = s.cmp;
    ImGui::Text("A  %s: median %.3f ms, p95 %.3f, p99 %.3f, max %.3f; GPU busy %.3f ms", s.a.label.c_str(), c.a.frame_p50,
                c.a.frame_p95, c.a.frame_p99, c.a.frame_max, c.a.gpu_busy_ms);
    ImGui::Text("B  %s: median %.3f ms, p95 %.3f, p99 %.3f, max %.3f; GPU busy %.3f ms", s.b.label.c_str(), c.b.frame_p50,
                c.b.frame_p95, c.b.frame_p99, c.b.frame_max, c.b.gpu_busy_ms);
    const double dm = c.b.frame_p50 - c.a.frame_p50;
    ImGui::TextColored(dm > 0 ? ImVec4(1, 0.5f, 0.4f, 1) : ImVec4(0.5f, 1, 0.6f, 1), "B - A: median %+.3f ms (%+.1f%%)", dm,
                       c.a.frame_p50 > 0 ? 100.0 * dm / c.a.frame_p50 : 0.0);
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy as text")) ImGui::SetClipboardText(tr::format_comparison(c, 200).c_str());
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##cf", "filter zones", s.cmp_filter, sizeof s.cmp_filter);
    if (ImGui::BeginTable("##cmp", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                         ImGuiTableFlags_BordersInnerV, ImVec2(0, ImGui::GetContentRegionAvail().y * 0.7f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Zone (ms a frame)", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("A", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("B", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("B - A", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("%", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("calls A -> B", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableHeadersRow();
        const std::string f = s.cmp_filter;
        for (const auto& z : c.zones) {
            if (!f.empty() && z.name.find(f) == std::string::npos) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%s%s", z.gpu ? "[GPU] " : "", z.name.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%.3f", z.a_ms);
            ImGui::TableNextColumn(); ImGui::Text("%.3f", z.b_ms);
            ImGui::TableNextColumn();
            const double d = z.delta();
            const ImVec4 col = std::fabs(d) < 0.005 ? ImVec4(0.7f, 0.7f, 0.7f, 1) : d > 0 ? ImVec4(1, 0.5f, 0.4f, 1) : ImVec4(0.5f, 1, 0.6f, 1);
            ImGui::TextColored(col, "%+.3f", d);
            ImGui::TableNextColumn();
            if (z.a_ms > 1e-6) ImGui::TextColored(col, "%+.1f%%", 100.0 * d / z.a_ms);
            else ImGui::TextDisabled(z.b_ms > 0 ? "new" : "");
            ImGui::TableNextColumn(); ImGui::Text("%.1f -> %.1f", z.a_calls, z.b_calls);
        }
        ImGui::EndTable();
    }
    if (ImGui::TreeNode("Counters that changed (mean)")) {
        for (const auto& d : c.counters)
            if (d.a != d.b) ImGui::Text("%-32s %10.4g -> %10.4g", d.name.c_str(), d.a, d.b);
        ImGui::TreePop();
    }
}

}  // namespace

void ShowGpuMemoryKinds() {
    using gws::gpumem::Kind;
    static gws::profile::Calm<gws::gpumem::FrameGpu> held;
    const gws::gpumem::FrameGpu& g = held.get(ImGui::GetTime(), [] { return gws::gpumem::last_frame(); });
    constexpr double MB = 1024.0 * 1024.0;
    if (!ImGui::BeginTable("##gpumemkinds", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("Graphics memory for");
    ImGui::TableSetupColumn("On the card, MB");
    ImGui::TableSetupColumn("Main memory, MB");
    ImGui::TableSetupColumn("Pieces");
    ImGui::TableHeadersRow();
    const auto row = [&](const char* name, const gws::gpumem::KindMem& m) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
        ImGui::TableNextColumn(); ImGui::Text("%.1f", double(m.card) / MB);
        ImGui::TableNextColumn(); ImGui::Text("%.1f", double(m.host) / MB);
        ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(m.count));
    };
    for (size_t k = 0; k < size_t(Kind::Count); ++k) row(gws::gpumem::kind_name(Kind(k)), g.kinds[k]);
    row("unused in VMA's blocks", g.unused);
    ImGui::EndTable();
}

namespace {

/// Whose frames are looked at: this program's, or another's (profiler/watch.h).
void draw_whose(State& s) {
    using Far = gws::watch::Viewer::State;
    static const char* test = std::getenv("GWS_TEST_WATCH");     // "<address> <code>": connect, and take a capture
    if (static bool once = false; test && !std::exchange(once, true)) {
        std::sscanf(test, "%95s %31s", s.address, s.code);
        s.far = true;
        s.viewer.connect(s.address, s.code);
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Look at");
    ImGui::SameLine();
    if (ImGui::RadioButton("this program", !s.far) && s.far) { s.viewer.disconnect(); s.far = s.follow = s.far_was_on = false; }
    ImGui::SameLine();
    if (ImGui::RadioButton("another computer", s.far) && !s.far) { s.far = true; s.follow = false; }
    ImGui::SetItemTooltip("A game or a dedicated server that was started with --watch.\nIt writes the port and the code into its log.");
    if (!s.far) return;
    const Far state = s.viewer.state();
    ImGui::SameLine();
    ImGui::BeginDisabled(state != Far::Off);
    ImGui::SetNextItemWidth(190);
    ImGui::InputTextWithHint("##address", "address, 192.168.0.5", s.address, sizeof s.address);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    const bool enter = ImGui::InputTextWithHint("##code", "code", s.code, sizeof s.code, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (state == Far::Off) {
        s.far_was_on = false;
        if (ImGui::Button("Connect") || enter) s.viewer.connect(s.address, s.code);
        if (const std::string why = s.viewer.problem(); !why.empty()) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "%s", why.c_str());
        return;
    }
    if (ImGui::Button(state == Far::Connecting ? "Stop" : "Disconnect")) { s.viewer.disconnect(); return; }
    ImGui::SameLine();
    if (state == Far::Connecting) { ImGui::TextDisabled("connecting..."); return; }
    ImGui::TextDisabled("%s", s.viewer.name().c_str());
    if (!std::exchange(s.far_was_on, true)) s.viewer.record(true);      // (it stops again when nobody looks any more)
    if (test && !s.a.ok && s.viewer.status().frames >= 100) s.viewer.ask(100);
    tr::Capture c;
    if (s.viewer.take(c, &s.far_text)) {
        GWS_PROFILE_ZONE("tracking.arrived");
        s.status = c.empty() ? "Nothing recorded there yet." : "";
        set_a(s, std::move(c), s.viewer.name() + " " + now_label());
    }
}

}  // namespace

void ShowTrackingWindow(bool* open, const std::string& captures_dir) {
    if (!*open) return;
    State& s = st();
    ImGui::SetNextWindowSize(ImVec2(1100, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Tracking", open)) { ImGui::End(); return; }

    // ---- What is shown: the recorder's frames (here or on another computer), or a capture from disk ----
    draw_whose(s);
    const bool far = s.far, there = far && s.viewer.state() == gws::watch::Viewer::State::On;
    const auto far_now = s.viewer.status();
    const size_t recorded = far ? far_now.frames : tr::frames_recorded();
    ImGui::BeginDisabled(far && !there);
    bool rec = far ? there && far_now.recording : tr::enabled();
    if (ImGui::Checkbox("Record", &rec)) { if (far) s.viewer.record(rec); else tr::set_enabled(rec); }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Keep the last %zu frames: every thread's zones, the GPU's, counters, warnings.\n"
                          "One zone costs %.0f ns while recording; off, nothing.", tr::capacity(), tr::zone_cost_ns());
    ImGui::SameLine();
    ImGui::BeginDisabled(!rec);
    if (ImGui::Button(far && s.viewer.waiting() ? "Capture...###capture" : "Capture###capture")) {
        GWS_PROFILE_ZONE("tracking.snapshot");
        if (far) s.viewer.ask(0);
        else {
        set_a(s, tr::snapshot(), "live " + now_label());
        s.status = s.a.ok ? "" : "Nothing recorded yet.";
        }
    }
    ImGui::SetItemTooltip("The recorder's frames, now (A).");
    ImGui::SameLine();
    bool count_gpu = far ? far_now.gpu_work : ::gws::live::on(::gws::live::GpuStats);
    if (ImGui::Checkbox("Count GPU work", &count_gpu)) { if (far) s.viewer.count_gpu(count_gpu); else ::gws::live::set(::gws::live::GpuStats, count_gpu); }
    ImGui::SetItemTooltip("Every GPU pass's vertices, primitives and vertex, pixel and compute shader runs\n"
                          "(pipeline statistics, GWS_GPU_STATS), in the GPU work tab and the timeline.\n"
                          "Off by default: the queries can cost GPU time on some drivers.");
    if (!far) {
    ImGui::SameLine();
    bool catching = !::gws::live::on(::gws::live::NoSpikeCatcher);
    if (ImGui::Checkbox("Catch spikes", &catching)) ::gws::live::set(::gws::live::NoSpikeCatcher, !catching);
    ImGui::SetItemTooltip("Save the recorder's frames by themselves when a frame spikes, stalls, a run of hitches\n"
                          "or a memory jump happens: as many frames before as after, with why the frame was slow.\n"
                          "Into %s (the 10 newest kept); listed below with the saved captures.",
                          tr::spike_dir().empty() ? "diagnostics/spikes" : tr::spike_dir().c_str());
    }
    ImGui::SameLine();
    ImGui::Checkbox("Follow", &s.follow);
    ImGui::SetItemTooltip("Take a capture every second.");
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
        char name[64];
        std::snprintf(name, sizeof name, "capture_%lld.json",
                      static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch()).count()));
        if (far) {
            // What arrived last, as it is on the screen.
            std::error_code ec;
            std::filesystem::create_directories(captures_dir, ec);
            std::ofstream f(std::filesystem::path(captures_dir) / name, std::ios::binary);
            f << s.far_text;
            s.status = s.far_text.empty() ? "Take a capture first." : f.flush() ? std::string("Saved ") + name : std::string("Could not write ") + name;
            s.files_at = -1e9;
        } else {
        tr::request_write((std::filesystem::path(captures_dir) / name).string());
        s.files_at = -1e9;
        s.status = std::string("Saving ") + name + " (the recorder's frames)";
        s.saving = name;
        }
    }
    ImGui::SetItemTooltip("Write the recorder's frames to %s\n(Chrome trace JSON: also opens in ui.perfetto.dev).", captures_dir.c_str());
    ImGui::EndDisabled();
    // GWS_TEST_TRACKING=<timeline|zones|gpu_work|memory|issues|compare> (automation):
    // capture the last 100 frames at frame 350 (for compare: keep that as B
    // and capture again at 450), and show that tab.
    static const char* test_tab = std::getenv("GWS_TEST_TRACKING");
    static int test_step = 0;
    if (test_tab && rec && !far) {
        const std::string tab = test_tab;
        if (test_step == 0 && ImGui::GetFrameCount() >= 350) {
            set_a(s, tr::snapshot(100), "test A");
            if (tab == "compare") { s.b = s.a; s.b.label = "test B (earlier)"; s.cmp_dirty = true; }
            ++test_step;
        } else if (test_step == 1 && tab == "compare" && ImGui::GetFrameCount() >= 450) {
            set_a(s, tr::snapshot(100), "test A (later)");
            ++test_step;
        }
    }
    if (s.follow && rec && ImGui::GetTime() >= s.follow_next) {
        GWS_PROFILE_ZONE("tracking.snapshot");
        s.follow_next = ImGui::GetTime() + 1.0;
        if (far) s.viewer.ask(120);
        else     set_a(s, tr::snapshot(), "live " + now_label());
    }

    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    if (ImGui::GetTime() - s.files_at > 3.0) { refresh_files(s, captures_dir); s.files_at = ImGui::GetTime(); }
    ImGui::SetNextItemWidth(260);
    std::string preview = s.files.empty() ? "(no saved captures)" : s.files[s.file_sel].filename().string();
    if (ImGui::BeginCombo("##files", preview.c_str())) {
        for (int i = 0; i < int(s.files.size()); ++i)
            if (ImGui::Selectable(s.files[i].filename().string().c_str(), i == s.file_sel)) s.file_sel = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(s.files.empty());
    if (ImGui::Button("Open as A")) {
        Loaded l;
        if (load_into(l, s.files[s.file_sel], s.status)) { s.follow = false; set_a(s, std::move(l.cap), l.label); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Open as B")) { if (load_into(s.b, s.files[s.file_sel], s.status)) s.cmp_dirty = true; }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!s.a.ok);
    if (ImGui::Button("Keep as B")) { s.b = s.a; s.b.label += " (kept)"; s.cmp_dirty = true; }
    ImGui::SetItemTooltip("Hold what is shown as B, to compare the next capture with.");
    ImGui::EndDisabled();

    if (s.a.ok)
        ImGui::Text("A: %s -- %zu frames, median %.2f ms, p95 %.2f, max %.2f%s%s", s.a.label.c_str(), s.a.sum.frames,
                    s.a.sum.frame_p50, s.a.sum.frame_p95, s.a.sum.frame_max, s.b.ok ? "   B: " : "",
                    s.b.ok ? s.b.label.c_str() : "");
    else
        ImGui::TextDisabled(rec ? "Recording (%zu frames). Capture to look at them." : "Record, then Capture -- or open a saved capture.",
                            recorded);
    if (!s.status.empty()) { ImGui::SameLine(); ImGui::TextDisabled("  %s", s.status.c_str()); }
    if (!s.saving.empty()) {
        const std::string last = tr::last_written();
        if (last.size() >= s.saving.size() && last.compare(last.size() - s.saving.size(), s.saving.size(), s.saving) == 0) {
            s.status = "Saved " + last;
            s.saving.clear();
            s.files_at = -1e9;
        }
    }

    if (ImGui::BeginTabBar("##tracking")) {
        if (ImGui::BeginTabItem("Timeline", nullptr, s.goto_timeline ? ImGuiTabItemFlags_SetSelected : 0)) {
            s.goto_timeline = false;
            if (s.a.ok) {
                draw_frame_strip(s);
                ImGui::TextDisabled("Click a frame; wheel zooms, drag pans, double-click fits the frame, click a zone to mark it everywhere.");
                draw_timeline(s);
            }
            ImGui::EndTabItem();
        }
        auto test_sel = [&](const char* t) { return test_tab && std::string(test_tab) == t && (test_step > 0 || (far && s.a.ok)) ? ImGuiTabItemFlags_SetSelected : 0; };
        if (ImGui::BeginTabItem("Zones", nullptr, test_sel("zones"))) { if (s.a.ok) draw_zones(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("GPU work", nullptr, test_sel("gpu_work"))) { if (s.a.ok) draw_gpu_work(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Memory", nullptr, test_sel("memory"))) { draw_memory(s); ImGui::EndTabItem(); }
        char issues[48];
        std::snprintf(issues, sizeof issues, "Issues (%zu)###issues", s.a.sum.issues.size());
        if (ImGui::BeginTabItem(issues, nullptr, test_sel("issues"))) { if (s.a.ok) draw_issues(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Compare", nullptr, test_sel("compare"))) { draw_compare(s); ImGui::EndTabItem(); }
        if (!far && ImGui::BeginTabItem("Lines", nullptr, test_sel("lines"))) { draw_lines(s); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

}  // namespace schizo::editor
