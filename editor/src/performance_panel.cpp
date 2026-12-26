#include "performance_panel.h"

#include "editor_rest.h"
#include "editor_state.h"
#include "frame_start.h"
#include "tracking_panel.h"

#include "gws/platform/user_dirs.h"
#include "memory/memory_snapshot.h"
#include "net_profiler.h"
#include "profiler/calm_times.h"
#include "profiler/frame_capture.h"
#include "profiler/gpumem.h"
#include "profiler/memtrack.h"
#include "profiler/profiler.h"
#include "profiler/trace.h"
#include "vulkan/gpu_profiler.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

ImU32 tag_color(const char* tag) {
    // A hue of its own for each part, from its name.
    uint32_t h = 2166136261u;
    for (const char* c = tag; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u;
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(static_cast<float>(h % 360) / 360.0f, 0.55f, 0.55f, r, g, b);
    return ImGui::GetColorU32(ImVec4(r, g, b, 1.0f));
}

void bytes_text(char* buf, size_t n, uint64_t bytes) {
    const char* unit[] = {"B", "KB", "MB", "GB"};
    double v = static_cast<double>(bytes);
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    std::snprintf(buf, n, "%.1f %s", v, unit[i]);
}

/// Everything the window shows, as it was at the last half second.
struct Numbers {
    bool                    hold = false;
    gws::profile::CalmTimes cpu, others, gpu;
    float                   gpu_load = 0.0f;
    double                  input_ms = 0.0, input_sum = 0.0;   // from the hand to the screen
    int                     input_n = 0;
    gws::mem::FrameMem      heap{};
    decltype(gws::mem::zones()) heap_zones;
    gws::gpumem::FrameGpu   gpu_memory{};
    decltype(gws::gpumem::sites()) gpu_sites;
    gws::memory::MemorySnapshot tags{};
    decltype(gws::memory::AllocatorRegistry::instance().snapshot()) allocators;
};

/// One more frame (the last one that is complete).
void gather(Numbers& n) {
    const double now = ImGui::GetTime();
    n.cpu.hold = n.others.hold = n.gpu.hold = n.hold;
    auto& cpu = gws::profile::Profiler::instance();
    for (const auto& [tag, s] : cpu.last_frame()) {
        if (s.main_ns) n.cpu.add(tag, s.under, s.main_ns / 1.0e6, s.own_ns / 1.0e6, s.calls);
        if (s.total_ns > s.main_ns) {
            const double ms = static_cast<double>(s.total_ns - s.main_ns) / 1.0e6;
            n.others.add(tag, nullptr, ms, ms, s.calls);
        }
    }
    auto& gpu = engine::vulkan::GPUProfiler::instance();
    for (const auto& [name, p] : gpu.get_all_timings()) n.gpu.add(name, nullptr, p.duration_ms, p.duration_ms, 1.0);
    const double frame = static_cast<double>(cpu.last_frame_ns()) / 1.0e6;
    n.others.end_frame(frame, now);
    n.gpu.end_frame(gpu.get_total_gpu_time_ms(), now);
    if (const auto& d = frame_start().delay(); d.shown()) { n.input_sum += d.ms(); ++n.input_n; }
    if (!n.cpu.end_frame(frame, now)) return;
    if (n.input_n) n.input_ms = n.input_sum / n.input_n;
    n.input_sum = 0.0;
    n.input_n = 0;

    n.gpu_load = gpu.get_gpu_load_percent();
    if (gws::mem::active()) {
        n.heap       = gws::mem::last_frame();
        n.heap_zones = gws::mem::zones();
    }
    if (gws::gpumem::active()) {
        n.gpu_memory = gws::gpumem::last_frame();
        n.gpu_sites  = gws::gpumem::sites();
        std::sort(n.gpu_sites.begin(), n.gpu_sites.end(), [](const auto& a, const auto& b) { return a.live_bytes > b.live_bytes; });
    }
    n.tags       = gws::memory::snapshot_memory();
    n.allocators = gws::memory::AllocatorRegistry::instance().snapshot();
}

/// A row: how long, and what. The words stand in the same place however long the bar is.
void cost_bar(const gws::profile::CalmTimes::Row& r, double whole) {
    const float  indent = static_cast<float>(r.depth) * ImGui::GetFontSize() * 0.9f;
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    const ImVec2 size(std::max(40.0f, ImGui::GetContentRegionAvail().x), ImGui::GetTextLineHeight() + 4.0f);
    ImGui::Dummy(size);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s: %.3f ms a frame, %.3f of it itself, the rest in what stands beneath it.\n%.1f times a frame.", r.name.c_str(), r.ms, r.own, r.calls);
    auto* draw = ImGui::GetWindowDrawList();
    const float left = at.x + indent, right = at.x + size.x, low = at.y + size.y - 1.0f;
    draw->AddRectFilled(ImVec2(left, at.y), ImVec2(right, low), ImGui::GetColorU32(ImGuiCol_FrameBg));
    const float share = whole > 0.0 ? static_cast<float>(std::clamp(r.ms / whole, 0.0, 1.0)) : 0.0f;
    draw->AddRectFilled(ImVec2(left, at.y), ImVec2(left + (right - left) * share, low), tag_color(r.name.c_str()));
    char ms[32];
    std::snprintf(ms, sizeof ms, "%.2f", r.ms);
    const float  column = ImGui::CalcTextSize("000.00").x;
    const ImU32  ink    = ImGui::GetColorU32(ImGuiCol_Text);
    draw->PushClipRect(at, ImVec2(right, low), true);
    draw->AddText(ImVec2(left + 4.0f + column - ImGui::CalcTextSize(ms).x, at.y + 1.0f), ink, ms);
    char what[128];
    if (r.calls >= 1.5) std::snprintf(what, sizeof what, "%s  x%.0f", r.name.c_str(), r.calls);
    else                std::snprintf(what, sizeof what, "%s", r.name.c_str());
    draw->AddText(ImVec2(left + 12.0f + column, at.y + 1.0f), ink, what);
    draw->PopClipRect();
}

}  // namespace

void draw_performance_panel(EditorState& editor_state, const engine::network::NetProfileView& net) {
    if (!editor_state.show_performance) return;

    ImGui::SetNextWindowPos(ImVec2(1090, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(410, 580), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Performance", &editor_state.show_performance)) { ImGui::End(); return; }

    // ---- The frame: the curve moves with every one, the numbers twice a second ----
    static Numbers n;
    gather(n);
    static float hist[120] = {};
    static int   hist_i = 0;
    hist[hist_i] = static_cast<float>(gws::profile::Profiler::instance().last_frame_ns() / 1.0e6);
    hist_i = (hist_i + 1) % IM_ARRAYSIZE(hist);
    char overlay[96];
    const double frame_ms = n.cpu.frame_ms();
    const bool resting = schizo::editor::editor_rest().resting() > 0.0;
    std::snprintf(overlay, sizeof overlay, "%.1f ms  (%.0f FPS), longest %.1f ms%s",
                  frame_ms, frame_ms > 0.0 ? 1000.0 / frame_ms : 0.0, n.cpu.longest_ms(), resting ? ", resting" : "");
    ImGui::PlotLines("##frame", hist, IM_ARRAYSIZE(hist), hist_i, overlay, 0.0f, 33.0f, ImVec2(0.0f, 45.0f));
    if (n.input_ms > 0.0) ImGui::Text("From the hand to the screen: %.0f ms", n.input_ms);
    else                  ImGui::TextDisabled("From the hand to the screen: not known yet");
    ImGui::SetItemTooltip("From a key, a click or a movement of the mouse to the picture that shows it.\n"
                          "What the mouse and the screen take themselves comes on top.\n"
                          "With vsync a finished picture waits for the screen's next refresh.");
    ImGui::Checkbox("Hold the numbers", &n.hold);
    ImGui::SetItemTooltip("They are averages of half a second, and change twice a second.\nHeld, they stay as they are: to read them, or to compare.");
    // ---- Trace (the tracking tool, trace.h): the raw timeline of the last frames ----
    {
        bool rec = gws::trace::enabled();
        if (ImGui::Checkbox("Record trace", &rec)) gws::trace::set_enabled(rec);
        ImGui::SameLine();
        ImGui::BeginDisabled(!rec);
        if (ImGui::Button("Save trace")) {
            std::string dir = gws::platform::user_dir(gws::platform::UserDir::Diagnostics).string();
            if (dir.empty()) dir = "diagnostics";
            char name[64];
            std::snprintf(name, sizeof name, "/traces/trace_%lld.json",
                          static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch()).count()));
            gws::trace::request_write(dir + name);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("The last frames' zones on every thread, the GPU's, counters and warnings,\n"
                              "as Chrome trace JSON: open it in ui.perfetto.dev.");
        ImGui::SameLine();
        if (ImGui::Button("Tracking...")) editor_state.show_tracking = true;
        ImGui::SetItemTooltip("The timeline, each zone's cost, memory over time, the issues found,\n"
                              "and two captures compared zone by zone.");
        if (rec)
            ImGui::TextDisabled("%zu / %zu frames, one zone %.0f ns", gws::trace::frames_recorded(),
                                gws::trace::capacity(), gws::trace::zone_cost_ns());
        const std::string last = gws::trace::last_written();
        if (!last.empty()) ImGui::TextWrapped("Saved: %s", last.c_str());
    }
    // ---- Memory (memtrack.h): every C++ allocation, by the zone that made it ----
    if (gws::mem::active() && ImGui::CollapsingHeader("Memory (CPU)")) {
        const gws::mem::FrameMem& m = n.heap;
        constexpr double MB = 1024.0 * 1024.0;
        ImGui::Text("Heap %.1f MB in %lld blocks (peak %.1f MB)", double(m.live_bytes) / MB,
                    static_cast<long long>(m.live_count), double(m.peak_bytes) / MB);
        ImGui::Text("This frame: %lld allocations (%.1f KB), %lld frees", static_cast<long long>(m.allocs),
                    double(m.alloc_bytes) / 1024.0, static_cast<long long>(m.frees));
        if (m.process_private)
            ImGui::Text("Process %.1f MB private, %.1f MB in RAM; not seen here %.1f MB", double(m.process_private) / MB,
                        double(m.process_working_set) / MB, double(m.untracked) / MB);
        ImGui::SetItemTooltip("Not seen here: memory C libraries, the graphics driver and the OS took without\n"
                              "operator new (the process's private bytes less the tracked heap).");
        static bool by_frame = false;
        ImGui::Checkbox("Sort by this frame's allocations", &by_frame);
        auto zs = n.heap_zones;
        if (by_frame)
            std::sort(zs.begin(), zs.end(), [](const auto& a, const auto& b) { return a.frame_alloc_bytes > b.frame_alloc_bytes; });
        if (ImGui::BeginTable("##memzones", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Zone");
            ImGui::TableSetupColumn("Live MB");
            ImGui::TableSetupColumn("Blocks");
            ImGui::TableSetupColumn("Allocs/frame");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < zs.size() && i < 20; ++i) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(zs[i].zone);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", double(zs[i].live_bytes) / MB);
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(zs[i].live_count));
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(zs[i].frame_allocs));
            }
            ImGui::EndTable();
        }
    }
    // ---- GPU memory and commands (gpumem.h, gws_vk_track.h) ----
    if (gws::gpumem::active() && ImGui::CollapsingHeader("Memory and commands (GPU)")) {
        const gws::gpumem::FrameGpu& g = n.gpu_memory;
        constexpr double MB = 1024.0 * 1024.0;
        ImGui::Text("Device memory %.1f MB in %lld allocations (%.1f MB on the GPU's own heaps; peak %.1f MB)",
                    double(g.live_bytes) / MB, static_cast<long long>(g.live_count),
                    double(g.live_device_local) / MB, double(g.peak_bytes) / MB);
        if (g.vma_blocks)
            ImGui::Text("VMA: %.1f MB used of %.1f MB in its blocks", double(g.vma_used) / MB, double(g.vma_blocks) / MB);
        if (g.budget_known) {
            ImGui::Text("Driver: %.1f MB used of a %.1f MB budget; not seen here %.1f MB",
                        double(g.usage_device_local) / MB, double(g.budget_device_local) / MB, double(g.untracked) / MB);
            ImGui::SetItemTooltip("The driver's own count for this process on the GPU's heaps (VK_EXT_memory_budget),\n"
                                  "less what the engine allocated: the swapchain, driver internals.");
        }
        ShowGpuMemoryKinds();
        const gws::gpumem::CmdFrame& c = g.cmd;
        ImGui::Text("This frame: %llu draws (%llu indexed, %llu indirect), %llu dispatches",
                    static_cast<unsigned long long>(c.draws + c.draws_indexed + c.draws_indirect),
                    static_cast<unsigned long long>(c.draws_indexed), static_cast<unsigned long long>(c.draws_indirect),
                    static_cast<unsigned long long>(c.dispatches));
        ImGui::Text("  %llu copies (%.1f KB of buffers), %llu clears, %llu barriers (%llu items)",
                    static_cast<unsigned long long>(c.copies), double(c.copy_bytes) / 1024.0,
                    static_cast<unsigned long long>(c.clears), static_cast<unsigned long long>(c.barriers),
                    static_cast<unsigned long long>(c.barrier_items));
        ImGui::Text("  %llu render passes, %llu pipeline binds, %llu descriptor binds, %llu push constants",
                    static_cast<unsigned long long>(c.render_passes), static_cast<unsigned long long>(c.pipeline_binds),
                    static_cast<unsigned long long>(c.descriptor_binds), static_cast<unsigned long long>(c.push_constants));
        const auto& sites = n.gpu_sites;
        if (ImGui::BeginTable("##gpumemsites", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Allocated at");
            ImGui::TableSetupColumn("Live MB");
            ImGui::TableSetupColumn("Allocations");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < sites.size() && i < 20; ++i) {
                if (sites[i].live_count <= 0) break;
                const char* site = sites[i].site;
                for (const char* q = site; *q; ++q)
                    if (*q == '/' || *q == '\\') site = q + 1;
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(site);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", double(sites[i].live_bytes) / MB);
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(sites[i].live_count));
            }
            ImGui::EndTable();
        }
    }
    ImGui::Separator();

    // ---- N1 CPU: what the main thread did, each part beneath the one it belongs to ----
    if (ImGui::CollapsingHeader("CPU", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::TextDisabled("What stands further in is a part of the row above it.");
        if (n.cpu.rows().empty()) ImGui::TextDisabled("no zones yet");
        for (const auto& r : n.cpu.rows()) cost_bar(r, n.cpu.usual_ms());
    }
    if (!n.others.rows().empty() && ImGui::CollapsingHeader("CPU, on the other cores")) {
        ImGui::TextDisabled("Added up over all of them. The frame does not wait for all of it.");
        for (const auto& r : n.others.rows()) cost_bar(r, n.cpu.usual_ms());
    }

    // ---- N2 GPU (per-pass timestamps) ----
    if (ImGui::CollapsingHeader("GPU", ImGuiTreeNodeFlags_DefaultOpen)) {
        const double total = n.gpu.frame_ms();
        ImGui::Text("total %.2f ms   load %.0f%%", total, n.gpu_load);
        ImGui::SameLine();
        // The exact numbers for a report, instead of what is read off a screen; the log has them too.
        if (ImGui::SmallButton("Copy breakdown")) {
            std::string rep = "GPU breakdown - total " + std::to_string(total) + " ms\n";
            for (const auto& r : n.gpu.rows()) {
                char row[160];
                std::snprintf(row, sizeof row, "  %-18s %7.3f ms  %5.1f%%\n", r.name.c_str(), r.ms, total > 0.0 ? 100.0 * r.ms / total : 0.0);
                rep += row;
            }
            ImGui::SetClipboardText(rep.c_str());
            spdlog::info("[perf] {}", rep);
            editor_state.set_status("GPU breakdown copied to the clipboard");
        }
        if (n.gpu.rows().empty()) ImGui::TextDisabled("no GPU timings (timestamps disabled?)");
        for (const auto& r : n.gpu.rows()) cost_bar(r, n.gpu.usual_ms());
    }

    // ---- N3 Memory (per-tag attribution + registered allocators) ----
    if (ImGui::CollapsingHeader("Memory", ImGuiTreeNodeFlags_DefaultOpen)) {
        const gws::memory::MemorySnapshot& snap = n.tags;
        char tb[32];
        bytes_text(tb, sizeof tb, snap.total_live_bytes);
        ImGui::Text("live %s in %zu allocs", tb, snap.total_live_count);
        bool any = false;
        for (const auto& u : snap.tags) {
            if (u.stats.live_bytes == 0 && u.stats.peak_bytes == 0) continue;
            any = true;
            char lb[32], pb[32];
            bytes_text(lb, sizeof lb, u.stats.live_bytes);
            bytes_text(pb, sizeof pb, u.stats.peak_bytes);
            ImGui::BulletText("%-9s %s  (peak %s, x%zu)", u.name, lb, pb, u.stats.live_count);
        }
        if (!any) {
#if GWS_MEMORY_TRACKING
            ImGui::TextDisabled("per-tag tracking on; nothing routed through allocate_tracked yet");
#else
            ImGui::TextDisabled("per-tag tracking compiled out (release build)");
#endif
        }

        const auto& allocs = n.allocators;
        if (!allocs.empty()) {
            ImGui::Separator();
            ImGui::TextDisabled("allocators (used / reserved, frag):");
            for (const auto& [name, st] : allocs) {
                const float occ = st.total_reserved
                    ? static_cast<float>(st.total_allocated) / static_cast<float>(st.total_reserved) : 0.0f;
                char ub[32], rb[32];
                bytes_text(ub, sizeof ub, st.total_allocated);
                bytes_text(rb, sizeof rb, st.total_reserved);
                char lbl[112];
                std::snprintf(lbl, sizeof lbl, "%s  %s/%s  frag %zu%%", name.c_str(), ub, rb, st.fragmentation);
                ImGui::ProgressBar(occ, ImVec2(-FLT_MIN, 0.0f), lbl);
            }
        }
    }

    // ---- N4 Network (bandwidth / RTT / loss / rollback) ----
    if (ImGui::CollapsingHeader("Network", ImGuiTreeNodeFlags_DefaultOpen)) {
        static gws::profile::Calm<engine::network::NetProfileView> held;
        const engine::network::NetProfileView& v = held.get(ImGui::GetTime(), [&] { return net; }, n.hold ? 1e9 : 0.5);
        if (v.peers == 0 && v.total_bytes_sent == 0 && v.total_bytes_recv == 0) {
            ImGui::TextDisabled("offline — no active transport in this session");
        } else {
            ImGui::Text("peers %zu   RTT %u ms   loss %.1f%%", v.peers, v.rtt_ms, v.packet_loss * 100.0f);
            ImGui::Text("up %.1f kbit/s   down %.1f kbit/s",
                        v.send_bps * 8.0 / 1000.0, v.recv_bps * 8.0 / 1000.0);
            ImGui::Text("rollback last %zu (max %zu)", v.rollback_last, v.rollback_max);
        }
    }

    // ---- N5 Frame capture (one-frame draw/dispatch-list snapshot) ----
    if (ImGui::CollapsingHeader("Frame Capture", ImGuiTreeNodeFlags_DefaultOpen)) {
        auto& fc = gws::profile::FrameCapture::instance();
        if (ImGui::Button(fc.armed() ? "Arming... (next frame)" : "Capture Next Frame"))
            fc.arm();
        if (fc.has_capture()) {
            const gws::profile::CapturedFrame& cap = fc.last();
            ImGui::SameLine();
            if (ImGui::Button("Save .txt")) {
                const std::string txt = fc.to_text();
                if (std::FILE* f = std::fopen("frame_capture.txt", "wb")) {
                    std::fwrite(txt.data(), 1, txt.size(), f);
                    std::fclose(f);
                    spdlog::info("[frame-capture] wrote frame_capture.txt ({} bytes)", txt.size());
                }
            }
            ImGui::Text("frame #%llu  -  %zu draws, %llu tris",
                        static_cast<unsigned long long>(cap.frame_index), cap.draw_count(),
                        static_cast<unsigned long long>(cap.total_triangles()));
            ImGui::BeginChild("##capture_list", ImVec2(0.0f, 160.0f), true);
            for (const gws::profile::CapturedDraw& d : cap.draws) {
                ImGui::Text("%-11s %-16s sm%u  v%u i%u%s",
                            d.pass.c_str(), d.label.c_str(), d.submesh,
                            d.vertices, d.indices, d.blend ? " [blend]" : "");
            }
            ImGui::EndChild();
        } else {
            ImGui::TextDisabled("no capture yet - click Capture Next Frame");
        }
    }

    ImGui::End();
}

}  // namespace schizo::editor
