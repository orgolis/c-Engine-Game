// Shader hot reload (shader_hot_reload.h): the wrapped Vulkan calls that
// remember how each pipeline was made, the watcher, the compiler runs, and the
// remaking of pipelines.

#include "gws_vk_track.h"
#include "gws_vk_untrack.h"

#include <vulkan/vulkan.h>

#include "shader_hot_reload.h"
#include "shader_table.h"
#include "logging/logger.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <condition_variable>
#include <future>
#include <thread>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gws::shaderhot {

namespace fs = std::filesystem;

namespace {

// ---- the shipped shaders --------------------------------------------------

struct Entry {
    const char*     file;
    const char*     flags;
    const uint32_t* words;
    uint32_t        bytes;
    uint64_t        hash = 0;
    std::string     source;          // resolved path (empty: not found)
};

uint64_t hash_bytes(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

std::vector<Entry>& table() {
    static std::vector<Entry> t = [] {
        std::vector<Entry> v;
#define GWS_HOT_ROW(file, flags, words, bytes) v.push_back({file, flags, words, bytes});
        GWS_SHADER_TABLE(GWS_HOT_ROW)
#undef GWS_HOT_ROW
        for (auto& e : v) e.hash = hash_bytes(e.words, e.bytes);
        return v;
    }();
    return t;
}

std::string label_of(const Entry& e) {
    return *e.flags ? std::string(e.file) + " [" + e.flags + "]" : std::string(e.file);
}

// ---- a pipeline's create info, kept so it can be made again ---------------

struct GfxCopy {
    VkGraphicsPipelineCreateInfo ci{};
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    std::vector<std::string> names;
    VkPipelineVertexInputStateCreateInfo vi{};
    std::vector<VkVertexInputBindingDescription> vib;
    std::vector<VkVertexInputAttributeDescription> via;
    VkPipelineInputAssemblyStateCreateInfo ia{};
    VkPipelineTessellationStateCreateInfo ts{};
    VkPipelineViewportStateCreateInfo vp{};
    std::vector<VkViewport> viewports;
    std::vector<VkRect2D> scissors;
    VkPipelineRasterizationStateCreateInfo rs{};
    VkPipelineMultisampleStateCreateInfo ms{};
    std::vector<VkSampleMask> masks;
    VkPipelineDepthStencilStateCreateInfo ds{};
    VkPipelineColorBlendStateCreateInfo cb{};
    std::vector<VkPipelineColorBlendAttachmentState> cba;
    VkPipelineDynamicStateCreateInfo dyn{};
    std::vector<VkDynamicState> dyns;
    bool has_vi = false, has_ia = false, has_ts = false, has_vp = false, has_rs = false, has_ms = false,
         has_ds = false, has_cb = false, has_dyn = false;
};

template <class T> bool take(const T* src, T& dst, bool& has) {
    if (!src) return true;
    if (src->pNext) return false;            // an extension struct: not copied, so not remade
    dst = *src;
    has = true;
    return true;
}

bool copy_graphics(const VkGraphicsPipelineCreateInfo& in, GfxCopy& c) {
    if (in.pNext) return false;
    if (in.flags & (VK_PIPELINE_CREATE_DERIVATIVE_BIT | VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT)) return false;
    c.ci = in;
    for (uint32_t i = 0; i < in.stageCount; ++i) {
        const auto& s = in.pStages[i];
        if (s.pNext || s.pSpecializationInfo) return false;
        c.stages.push_back(s);
        c.names.emplace_back(s.pName ? s.pName : "main");
    }
    if (!take(in.pVertexInputState, c.vi, c.has_vi)) return false;
    if (c.has_vi) {
        c.vib.assign(c.vi.pVertexBindingDescriptions, c.vi.pVertexBindingDescriptions + c.vi.vertexBindingDescriptionCount);
        c.via.assign(c.vi.pVertexAttributeDescriptions,
                     c.vi.pVertexAttributeDescriptions + c.vi.vertexAttributeDescriptionCount);
    }
    if (!take(in.pInputAssemblyState, c.ia, c.has_ia)) return false;
    if (!take(in.pTessellationState, c.ts, c.has_ts)) return false;
    if (!take(in.pViewportState, c.vp, c.has_vp)) return false;
    if (c.has_vp) {
        if (c.vp.pViewports) c.viewports.assign(c.vp.pViewports, c.vp.pViewports + c.vp.viewportCount);
        if (c.vp.pScissors) c.scissors.assign(c.vp.pScissors, c.vp.pScissors + c.vp.scissorCount);
    }
    if (!take(in.pRasterizationState, c.rs, c.has_rs)) return false;
    if (!take(in.pMultisampleState, c.ms, c.has_ms)) return false;
    if (c.has_ms && c.ms.pSampleMask) {
        const uint32_t words = (static_cast<uint32_t>(c.ms.rasterizationSamples) + 31u) / 32u;
        c.masks.assign(c.ms.pSampleMask, c.ms.pSampleMask + words);
    }
    if (!take(in.pDepthStencilState, c.ds, c.has_ds)) return false;
    if (!take(in.pColorBlendState, c.cb, c.has_cb)) return false;
    if (c.has_cb && c.cb.pAttachments) c.cba.assign(c.cb.pAttachments, c.cb.pAttachments + c.cb.attachmentCount);
    if (!take(in.pDynamicState, c.dyn, c.has_dyn)) return false;
    if (c.has_dyn && c.dyn.pDynamicStates)
        c.dyns.assign(c.dyn.pDynamicStates, c.dyn.pDynamicStates + c.dyn.dynamicStateCount);
    return true;
}

// The create info again, pointing into the copy, with these modules.
VkGraphicsPipelineCreateInfo rebuild(GfxCopy& c, const std::vector<VkShaderModule>& modules) {
    VkGraphicsPipelineCreateInfo ci = c.ci;
    for (size_t i = 0; i < c.stages.size(); ++i) {
        c.stages[i].module = modules[i];
        c.stages[i].pName = c.names[i].c_str();
    }
    ci.pStages = c.stages.data();
    c.vi.pVertexBindingDescriptions = c.vib.data();
    c.vi.pVertexAttributeDescriptions = c.via.data();
    ci.pVertexInputState = c.has_vi ? &c.vi : nullptr;
    ci.pInputAssemblyState = c.has_ia ? &c.ia : nullptr;
    ci.pTessellationState = c.has_ts ? &c.ts : nullptr;
    if (c.has_vp) {
        c.vp.pViewports = c.viewports.empty() ? nullptr : c.viewports.data();
        c.vp.pScissors = c.scissors.empty() ? nullptr : c.scissors.data();
    }
    ci.pViewportState = c.has_vp ? &c.vp : nullptr;
    ci.pRasterizationState = c.has_rs ? &c.rs : nullptr;
    if (c.has_ms) c.ms.pSampleMask = c.masks.empty() ? nullptr : c.masks.data();
    ci.pMultisampleState = c.has_ms ? &c.ms : nullptr;
    ci.pDepthStencilState = c.has_ds ? &c.ds : nullptr;
    if (c.has_cb) c.cb.pAttachments = c.cba.empty() ? nullptr : c.cba.data();
    ci.pColorBlendState = c.has_cb ? &c.cb : nullptr;
    if (c.has_dyn) c.dyn.pDynamicStates = c.dyns.empty() ? nullptr : c.dyns.data();
    ci.pDynamicState = c.has_dyn ? &c.dyn : nullptr;
    ci.basePipelineHandle = VK_NULL_HANDLE;
    ci.basePipelineIndex = -1;
    return ci;
}

struct Rec {
    bool compute = false;
    GfxCopy gfx;
    VkComputePipelineCreateInfo comp{};
    std::string comp_name;
    std::vector<int> stage_entry;            // per stage: the shipped shader it runs
    VkPipeline replacement = VK_NULL_HANDLE;
    bool stale = false;                      // its render pass or layout is gone: cannot be remade
};

// ---- compiling ------------------------------------------------------------

struct Job {
    int idx = -1;
    std::string label, source, flags, stage, out;
};
struct Compiled {
    int idx = -1;
    std::string label;
    bool ok = false;
    std::vector<uint32_t> words;
    std::string output;
};

bool run_capture(const std::string& cmd, std::string& out) {
    out.clear();
#ifdef _WIN32
    FILE* p = _popen(cmd.c_str(), "r");
#else
    FILE* p = popen(cmd.c_str(), "r");
#endif
    if (!p) return false;
    std::array<char, 512> buf{};
    while (std::fgets(buf.data(), static_cast<int>(buf.size()), p)) out += buf.data();
#ifdef _WIN32
    return _pclose(p) == 0;
#else
    return pclose(p) == 0;
#endif
}

std::vector<uint32_t> read_spv(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const auto n = static_cast<size_t>(f.tellg());
    if (n < 20 || n % 4) return {};
    f.seekg(0);
    std::vector<uint32_t> w(n / 4);
    f.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(n));
    if (!f || w[0] != 0x07230203u) return {};
    return w;
}

Compiled compile_one(const std::string& compiler, const Job& j) {
    Compiled c;
    c.idx = j.idx;
    c.label = j.label;
    std::error_code ec;
    fs::remove(j.out, ec);
    const std::string env = j.flags.find("--target-env") == std::string::npos ? "--target-env vulkan1.2 " : "";
    std::string cmd = "\"" + compiler + "\" -V " + env + j.flags + " -S " + j.stage + " \"" + j.source + "\" -o \"" +
                      j.out + "\" 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";                  // cmd.exe strips the outer pair
#endif
    const bool ran = run_capture(cmd, c.output);
    c.words = read_spv(j.out);
    c.ok = ran && !c.words.empty();
    return c;
}

// ---- state ----------------------------------------------------------------

struct WatchedFile {
    fs::file_time_type time{};
    std::set<int> entries;                    // shipped shaders built from it (directly or by #include)
};

struct State {
    std::mutex m;                             // the wrapped calls (any thread)
    std::atomic<bool> on{false};
    std::atomic<bool> remapped{false};
    std::unordered_map<uint64_t, int> by_hash;
    std::vector<std::vector<uint32_t>> code;  // per shipped shader: recompiled words (empty: shipped)
    std::unordered_map<VkShaderModule, int> modules;
    std::unordered_map<VkPipeline, Rec> pipes;

    // The watcher thread only (it looks at the files' times, off the frame).
    std::map<std::string, WatchedFile> files;
    std::atomic<size_t> file_count{0};
    // Between the watcher and the main thread.
    std::mutex wm;
    std::condition_variable wcv;
    bool stop = false;
    std::atomic<bool> has_pending{false};
    std::set<int> pending;
    std::vector<std::string> pending_files;
    std::thread watcher;

    // The main thread only.
    std::string source_dir, compiler, temp_dir;
    std::future<std::vector<Compiled>> job;
    bool job_running = false;
    std::vector<std::string> job_sources;
    std::chrono::steady_clock::time_point job_start{};
    bool revert = false, all = false;
};

// Never freed: a pipeline destroyed by another static's destructor at exit
// still calls through here. Only the watcher thread is stopped (and joined)
// when the program ends.
State& st() {
    static State* s = new State;
    static struct WatcherStop {
        ~WatcherStop() {
            { std::lock_guard<std::mutex> lk(s->wm); s->stop = true; }
            s->wcv.notify_all();
            if (s->watcher.joinable()) s->watcher.join();
        }
    } stop_at_exit;
    return *s;
}

std::vector<std::string> includes_of(const fs::path& file) {
    std::vector<std::string> out;
    std::ifstream f(file);
    std::string line;
    while (std::getline(f, line)) {
        const size_t h = line.find_first_not_of(" \t");
        if (h == std::string::npos || line.compare(h, 8, "#include") != 0) continue;
        const size_t a = line.find('"', h), b = a == std::string::npos ? a : line.find('"', a + 1);
        if (b == std::string::npos) continue;
        out.push_back((file.parent_path() / line.substr(a + 1, b - a - 1)).lexically_normal().string());
    }
    return out;
}

// Every file each shipped shader is built from, with its time now.
void build_watch(State& s) {
    s.files.clear();
    auto& t = table();
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i].source.empty()) continue;
        std::vector<std::string> todo = {fs::path(t[i].source).lexically_normal().string()};
        std::set<std::string> seen;
        while (!todo.empty()) {
            const std::string f = todo.back();
            todo.pop_back();
            if (!seen.insert(f).second) continue;
            std::error_code ec;
            auto& w = s.files[f];
            w.time = fs::last_write_time(f, ec);
            w.entries.insert(static_cast<int>(i));
            for (auto& inc : includes_of(f)) todo.push_back(inc);
        }
    }
    s.file_count.store(s.files.size());
}

// A few times a second, off the main thread: which files were saved, and so
// which shipped shaders to compile. (On the frame this cost ~1 ms every
// 300 ms -- ninety file times.)
void watch(State& s) {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(s.wm);
            if (s.wcv.wait_for(lk, std::chrono::milliseconds(300), [&] { return s.stop; })) return;
        }
        std::set<int> entries;
        std::vector<std::string> changed;
        for (auto& [path, w] : s.files) {
            std::error_code ec;
            const auto t = fs::last_write_time(path, ec);
            if (ec || t == w.time) continue;
            w.time = t;
            changed.push_back(fs::path(path).filename().string());
            entries.insert(w.entries.begin(), w.entries.end());
        }
        if (entries.empty()) continue;
        build_watch(s);                          // its #includes may have changed
        std::lock_guard<std::mutex> lk(s.wm);
        s.pending.insert(entries.begin(), entries.end());
        for (auto& f : changed)
            if (std::find(s.pending_files.begin(), s.pending_files.end(), f) == s.pending_files.end())
                s.pending_files.push_back(f);
        s.has_pending.store(true, std::memory_order_release);
    }
}

fs::path find_sources(const std::string& exe_dir) {
    std::error_code ec;
    if (const char* e = std::getenv("GWS_SHADER_SOURCE"); e && *e) return fs::path(e);
    for (fs::path d = fs::absolute(exe_dir, ec); !d.empty(); d = d.parent_path()) {
        if (fs::exists(d / "tools" / "water.frag", ec) && fs::exists(d / "engine" / "renderer" / "gpu" / "vulkan", ec))
            return d / "tools";
        if (d == d.parent_path()) break;
    }
    return {};
}

std::string find_compiler(const std::string& exe_dir) {
#ifdef _WIN32
    const char* name = "glslangValidator.exe";
    const char* bin = "Bin";
#else
    const char* name = "glslangValidator";
    const char* bin = "bin";
#endif
    std::error_code ec;
    std::vector<fs::path> c = {fs::path(exe_dir) / name};
    if (const char* sdk = std::getenv("VULKAN_SDK")) c.push_back(fs::path(sdk) / bin / name);
    for (const auto& p : c)
        if (fs::exists(p, ec)) return p.string();
    std::string ignored;
    if (run_capture(std::string(name) + " --version 2>&1", ignored)) return name;
    return {};
}

const char* stage_of(const std::string& file) {
    const std::string ext = fs::path(file).extension().string();
    if (ext == ".vert") return "vert";
    if (ext == ".frag") return "frag";
    if (ext == ".comp") return "comp";
    if (ext == ".geom") return "geom";
    return "frag";
}

void launch(State& s, const std::set<int>& entries, std::vector<std::string> sources) {
    auto& t = table();
    std::vector<Job> jobs;
    for (int i : entries) {
        Job j;
        j.idx = i;
        j.label = label_of(t[i]);
        j.source = t[i].source;
        j.flags = t[i].flags;
        j.stage = stage_of(t[i].file);
        j.out = (fs::path(s.temp_dir) / (std::to_string(i) + ".spv")).string();
        jobs.push_back(std::move(j));
    }
    const std::string compiler = s.compiler;
    s.job_sources = std::move(sources);
    s.job_start = std::chrono::steady_clock::now();
    s.job_running = true;
    s.job = std::async(std::launch::async, [compiler, jobs] {
        // The compiler is a process each: all at once, the slowest sets the time.
        std::vector<std::future<Compiled>> parts;
        for (const auto& j : jobs) parts.push_back(std::async(std::launch::async, compile_one, compiler, j));
        std::vector<Compiled> out;
        for (auto& p : parts) out.push_back(p.get());
        return out;
    });
}

// One pipeline made again from its record, with the shaders' current code.
VkPipeline make_again(State& s, VkDevice device, Rec& rec) {
    auto& t = table();
    std::vector<VkShaderModule> mods;
    bool ok = true;
    for (int e : rec.stage_entry) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        if (!s.code[e].empty()) { mi.codeSize = s.code[e].size() * 4; mi.pCode = s.code[e].data(); }
        else { mi.codeSize = t[e].bytes; mi.pCode = t[e].words; }
        VkShaderModule m = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &mi, nullptr, &m) != VK_SUCCESS) { ok = false; break; }
        mods.push_back(m);
    }
    VkPipeline np = VK_NULL_HANDLE;
    if (ok) {
        VkResult res;
        if (rec.compute) {
            VkComputePipelineCreateInfo ci = rec.comp;
            ci.stage.module = mods[0];
            ci.stage.pName = rec.comp_name.c_str();
            ci.basePipelineHandle = VK_NULL_HANDLE;
            ci.basePipelineIndex = -1;
            res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &np);
        } else {
            const VkGraphicsPipelineCreateInfo ci = rebuild(rec.gfx, mods);
            res = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &np);
        }
        if (res != VK_SUCCESS) np = VK_NULL_HANDLE;
    }
    for (VkShaderModule m : mods) vkDestroyShaderModule(device, m, nullptr);
    return np;
}

// Remake the pipelines that run any of `changed` (the GPU is idle). Lock held.
// The driver compiles each from scratch, so they are made side by side.
void remake(State& s, VkDevice device, const std::set<int>& changed, Report& r) {
    std::vector<Rec*> todo;
    for (auto& [pipe, rec] : s.pipes) {
        bool hit = false;
        for (int e : rec.stage_entry) hit |= changed.count(e) > 0;
        if (!hit) continue;
        if (rec.stale) { ++r.pipelines_stale; continue; }
        todo.push_back(&rec);
    }
    std::vector<std::future<VkPipeline>> made;
    for (Rec* rec : todo) made.push_back(std::async(std::launch::async, make_again, std::ref(s), device, std::ref(*rec)));
    for (size_t i = 0; i < todo.size(); ++i) {
        const VkPipeline np = made[i].get();
        if (!np) { ++r.pipelines_failed; continue; }
        if (todo[i]->replacement) vkDestroyPipeline(device, todo[i]->replacement, nullptr);
        todo[i]->replacement = np;
        ++r.pipelines;
    }
    bool any = false;
    for (auto& [p, rec] : s.pipes) any |= rec.replacement != VK_NULL_HANDLE;
    s.remapped.store(any, std::memory_order_release);
}

// The words that matter to the GPU: without the debug instructions and the
// header (compiler id), which differ between compiler builds and nothing else.
// The same rule shadersource_check uses.
bool same_code(const uint32_t* a, size_t na, const uint32_t* b, size_t nb) {
    auto sig = [](const uint32_t* w, size_t n) {
        std::vector<uint32_t> out;
        size_t i = 5;
        while (i < n) {
            const uint32_t len = w[i] >> 16, op = w[i] & 0xFFFFu;
            if (len == 0 || i + len > n) break;
            const bool debug = op == 3 || op == 4 || op == 5 || op == 6 || op == 7 || op == 8 || op == 317 || op == 330;
            if (!debug) out.insert(out.end(), w + i, w + i + len);
            i += len;
        }
        return out;
    };
    return na >= 5 && nb >= 5 && sig(a, na) == sig(b, nb);
}

int entry_of(State& s, const VkShaderModuleCreateInfo* info) {
    if (!info || !info->pCode || info->codeSize < 20) return -1;
    if (s.by_hash.empty()) {
        auto& t = table();
        for (size_t i = 0; i < t.size(); ++i) s.by_hash.emplace(t[i].hash, static_cast<int>(i));
    }
    const auto it = s.by_hash.find(hash_bytes(info->pCode, info->codeSize));
    if (it == s.by_hash.end()) return -1;
    return table()[it->second].bytes == info->codeSize ? it->second : -1;
}

}  // namespace

// ---- the wrapped calls ----------------------------------------------------

VkResult create_shader_module(VkDevice device, const VkShaderModuleCreateInfo* info,
                              const VkAllocationCallbacks* cb, VkShaderModule* module) {
    State& s = st();
    if (!s.on.load(std::memory_order_acquire)) return vkCreateShaderModule(device, info, cb, module);
    std::lock_guard<std::mutex> lk(s.m);
    const int idx = entry_of(s, info);
    VkShaderModuleCreateInfo ci = *info;
    if (idx >= 0 && !s.code[idx].empty()) {         // recompiled: run that
        ci.codeSize = s.code[idx].size() * 4;
        ci.pCode = s.code[idx].data();
    }
    const VkResult r = vkCreateShaderModule(device, &ci, cb, module);
    if (r == VK_SUCCESS && idx >= 0) s.modules[*module] = idx;
    return r;
}

void destroy_shader_module(VkDevice device, VkShaderModule module, const VkAllocationCallbacks* cb) {
    State& s = st();
    if (s.on.load(std::memory_order_acquire) && module) {
        std::lock_guard<std::mutex> lk(s.m);
        s.modules.erase(module);
    }
    vkDestroyShaderModule(device, module, cb);
}

static std::atomic<VkPipelineCache> g_pipeline_cache{VK_NULL_HANDLE};
void set_pipeline_cache(VkPipelineCache cache) { g_pipeline_cache.store(cache, std::memory_order_release); }
static VkPipelineCache or_shared(VkPipelineCache cache) {
    return cache ? cache : g_pipeline_cache.load(std::memory_order_acquire);
}

VkResult create_graphics_pipelines(VkDevice device, VkPipelineCache cache, uint32_t n,
                                   const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* cb,
                                   VkPipeline* out) {
    const VkResult r = vkCreateGraphicsPipelines(device, or_shared(cache), n, infos, cb, out);
    State& s = st();
    if (!s.on.load(std::memory_order_acquire) || r != VK_SUCCESS) return r;
    std::lock_guard<std::mutex> lk(s.m);
    for (uint32_t i = 0; i < n; ++i) {
        if (!out[i]) continue;
        Rec rec;
        bool known = infos[i].stageCount > 0;
        for (uint32_t k = 0; k < infos[i].stageCount && known; ++k) {
            const auto it = s.modules.find(infos[i].pStages[k].module);
            known = it != s.modules.end();
            if (known) rec.stage_entry.push_back(it->second);
        }
        if (!known || !copy_graphics(infos[i], rec.gfx)) continue;
        s.pipes[out[i]] = std::move(rec);
    }
    return r;
}

VkResult create_compute_pipelines(VkDevice device, VkPipelineCache cache, uint32_t n,
                                  const VkComputePipelineCreateInfo* infos, const VkAllocationCallbacks* cb,
                                  VkPipeline* out) {
    const VkResult r = vkCreateComputePipelines(device, or_shared(cache), n, infos, cb, out);
    State& s = st();
    if (!s.on.load(std::memory_order_acquire) || r != VK_SUCCESS) return r;
    std::lock_guard<std::mutex> lk(s.m);
    for (uint32_t i = 0; i < n; ++i) {
        if (!out[i] || infos[i].pNext || infos[i].stage.pNext || infos[i].stage.pSpecializationInfo) continue;
        const auto it = s.modules.find(infos[i].stage.module);
        if (it == s.modules.end()) continue;
        Rec rec;
        rec.compute = true;
        rec.comp = infos[i];
        rec.comp_name = infos[i].stage.pName ? infos[i].stage.pName : "main";
        rec.stage_entry.push_back(it->second);
        s.pipes[out[i]] = std::move(rec);
    }
    return r;
}

void destroy_pipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* cb) {
    State& s = st();
    if (s.on.load(std::memory_order_acquire) && pipeline) {
        std::lock_guard<std::mutex> lk(s.m);
        if (const auto it = s.pipes.find(pipeline); it != s.pipes.end()) {
            if (it->second.replacement) vkDestroyPipeline(device, it->second.replacement, nullptr);
            s.pipes.erase(it);
        }
    }
    vkDestroyPipeline(device, pipeline, cb);
}

void destroy_render_pass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks* cb) {
    State& s = st();
    if (s.on.load(std::memory_order_acquire) && pass) {
        std::lock_guard<std::mutex> lk(s.m);
        for (auto& [p, rec] : s.pipes)
            if (!rec.compute && rec.gfx.ci.renderPass == pass) rec.stale = true;
    }
    vkDestroyRenderPass(device, pass, cb);
}

void destroy_pipeline_layout(VkDevice device, VkPipelineLayout layout, const VkAllocationCallbacks* cb) {
    State& s = st();
    if (s.on.load(std::memory_order_acquire) && layout) {
        std::lock_guard<std::mutex> lk(s.m);
        for (auto& [p, rec] : s.pipes)
            if ((rec.compute ? rec.comp.layout : rec.gfx.ci.layout) == layout) rec.stale = true;
    }
    vkDestroyPipelineLayout(device, layout, cb);
}

VkPipeline bound(VkPipeline pipeline) {
    State& s = st();
    if (!s.remapped.load(std::memory_order_acquire)) return pipeline;
    std::lock_guard<std::mutex> lk(s.m);
    const auto it = s.pipes.find(pipeline);
    return it != s.pipes.end() && it->second.replacement ? it->second.replacement : pipeline;
}

// ---- the editor's side ----------------------------------------------------

bool start(const std::string& exe_dir) {
    State& s = st();
    if (s.on) return true;
    if (const char* e = std::getenv("GWS_SHADER_HOT"); e && e[0] == '0') return false;
    const fs::path dir = find_sources(exe_dir);
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) return false;    // an installed engine: no sources
    s.compiler = find_compiler(exe_dir);
    if (s.compiler.empty()) {
        GWS_LOG_WARN("[shaders] hot reload off: glslangValidator not found (VULKAN_SDK)");
        return false;
    }
    s.source_dir = dir.string();
    const fs::path extracted = dir.parent_path() / "engine" / "renderer" / "gpu" / "vulkan" / "shaders";
    size_t found = 0;
    for (auto& e : table()) {
        for (const fs::path& p : {dir / e.file, extracted / e.file})
            if (fs::exists(p, ec)) { e.source = p.lexically_normal().string(); break; }
        found += !e.source.empty();
    }
    s.code.assign(table().size(), {});
    s.temp_dir = (fs::temp_directory_path(ec) / "gws_shaderhot").string();
    fs::create_directories(s.temp_dir, ec);
    build_watch(s);
    s.watcher = std::thread(watch, std::ref(s));
    s.on.store(true, std::memory_order_release);
    GWS_LOG_INFO("[shaders] hot reload on: {} of {} shaders from {} ({} files watched)", found, table().size(),
                 s.source_dir, s.file_count.load());
    return true;
}

bool active() { return st().on.load(std::memory_order_acquire); }
bool busy() { return st().job_running; }

void reload_all() {
    State& s = st();
    if (s.on) s.all = true;
}

void revert_all() {
    State& s = st();
    if (s.on) s.revert = true;
}

bool update(VkDevice device, Report& r) {
    State& s = st();
    if (!s.on.load(std::memory_order_acquire)) return false;
    using clock = std::chrono::steady_clock;

    // A compile finished: swap it in.
    if (s.job_running && s.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const std::vector<Compiled> done = s.job.get();
        s.job_running = false;
        r = Report{};
        r.sources = s.job_sources;
        r.compile_ms = std::chrono::duration<double, std::milli>(clock::now() - s.job_start).count();
        std::set<int> changed;
        {
            std::lock_guard<std::mutex> lk(s.m);
            for (const auto& c : done) {
                r.shaders.push_back(c.label);
                if (!c.ok) {
                    ++r.failed;
                    std::string out = c.output;
                    if (out.size() > 4000) out = out.substr(0, 4000) + "\n...";
                    r.errors += c.label + ":\n" + out + (out.empty() || out.back() == '\n' ? "" : "\n");
                    continue;
                }
                const Entry& e = table()[c.idx];
                const bool shipped = same_code(c.words.data(), c.words.size(), e.words, e.bytes / 4);
                // Shaders that ship the very same words (three fullscreen
                // vertex shaders do) cannot be told apart by a module made from
                // them: the edit runs for all of them.
                std::string same;
                for (size_t k = 0; k < table().size(); ++k) {
                    const Entry& o = table()[k];
                    if (o.hash != e.hash || o.bytes != e.bytes) continue;
                    s.code[k] = shipped ? std::vector<uint32_t>{} : c.words;
                    changed.insert(static_cast<int>(k));
                    if (static_cast<int>(k) != c.idx) same += (same.empty() ? "" : ", ") + label_of(o);
                }
                if (!same.empty() && !shipped)
                    GWS_LOG_INFO("[shaders] {} ships the same code as {}: the change runs for those too", c.label, same);
            }
        }
        const auto t0 = clock::now();
        if (!changed.empty()) {
            vkDeviceWaitIdle(device);
            std::lock_guard<std::mutex> lk(s.m);
            remake(s, device, changed, r);
        }
        r.apply_ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        if (r.failed)
            GWS_LOG_WARN("[shaders] {} of {} shader(s) did not compile; the running code is kept:\n{}", r.failed,
                         r.shaders.size(), r.errors);
        GWS_LOG_INFO("[shaders] {} shader(s) recompiled in {:.0f} ms, {} pipeline(s) remade in {:.0f} ms{}{}",
                     r.shaders.size() - static_cast<size_t>(r.failed), r.compile_ms, r.pipelines, r.apply_ms,
                     r.pipelines_failed ? ", " + std::to_string(r.pipelines_failed) + " failed" : std::string(),
                     r.pipelines_stale ? ", " + std::to_string(r.pipelines_stale) +
                                             " left for their pass to make again (render pass or layout gone)"
                                       : std::string());
        return true;
    }

    if (s.revert && !s.job_running) {
        s.revert = false;
        r = Report{};
        std::set<int> changed;
        {
            std::lock_guard<std::mutex> lk(s.m);
            for (size_t i = 0; i < s.code.size(); ++i)
                if (!s.code[i].empty()) { s.code[i].clear(); changed.insert(static_cast<int>(i)); }
        }
        if (!changed.empty()) {
            vkDeviceWaitIdle(device);
            std::lock_guard<std::mutex> lk(s.m);
            remake(s, device, changed, r);
        }
        r.sources.push_back("(back to the shipped shaders)");
        GWS_LOG_INFO("[shaders] back to the shipped code: {} pipeline(s) remade", r.pipelines);
        return true;
    }

    if (s.job_running) return false;
    if (s.all) {
        s.all = false;
        std::set<int> all;
        for (size_t i = 0; i < table().size(); ++i)
            if (!table()[i].source.empty()) all.insert(static_cast<int>(i));
        launch(s, all, {"(every shader)"});
        return false;
    }

    // Saved files (the watcher thread noticed them).
    if (!s.has_pending.load(std::memory_order_acquire)) return false;
    std::set<int> entries;
    std::vector<std::string> changed_files;
    {
        std::lock_guard<std::mutex> lk(s.wm);
        entries.swap(s.pending);
        changed_files.swap(s.pending_files);
        s.has_pending.store(false, std::memory_order_release);
    }
    if (!entries.empty()) launch(s, entries, changed_files);
    return false;
}

Status status() {
    State& s = st();
    Status out;
    out.source_dir = s.source_dir;
    out.compiler = s.compiler;
    out.files = s.file_count.load();
    std::lock_guard<std::mutex> lk(s.m);
    for (const auto& e : table()) out.shaders += !e.source.empty();
    out.pipelines = s.pipes.size();
    for (const auto& [p, rec] : s.pipes) out.remade += rec.replacement != VK_NULL_HANDLE;
    for (const auto& c : s.code) out.replaced_shaders += !c.empty();
    return out;
}

}  // namespace gws::shaderhot
