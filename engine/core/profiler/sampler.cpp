#include "profiler/sampler.h"
#include "profiler/profiler.h"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#endif

namespace gws::sampler {

namespace {

std::mutex        g_m;
std::atomic<bool> g_running{false};
bool              g_have = false;
Result            g_result;

std::string short_where(const std::string& w);

}  // namespace

#if defined(_WIN32)

namespace {

constexpr int kDepth = 48;

struct Module {
    uint64_t base = 0, end = 0;
    const RUNTIME_FUNCTION* rf = nullptr;   // the image's own .pdata, sorted by BeginAddress
    DWORD    count = 0;
    std::string name, path;
};

HANDLE                    g_thread = nullptr;
const profile::ZoneStack* g_zones = nullptr;
ULONG_PTR                 g_stack_lo = 0, g_stack_hi = 0;

std::vector<Module> list_modules() {
    std::vector<Module> mods;
    HMODULE hm[1024];
    DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), hm, sizeof hm, &need)) return mods;
    const DWORD n = std::min<DWORD>(need / sizeof(HMODULE), 1024);
    for (DWORD i = 0; i < n; ++i) {
        MODULEINFO mi{};
        if (!GetModuleInformation(GetCurrentProcess(), hm[i], &mi, sizeof mi)) continue;
        Module m;
        m.base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
        m.end = m.base + mi.SizeOfImage;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m.base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(m.base + dos->e_lfanew);
        const IMAGE_DATA_DIRECTORY& ex = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (ex.VirtualAddress && ex.Size) {
            m.rf = reinterpret_cast<const RUNTIME_FUNCTION*>(m.base + ex.VirtualAddress);
            m.count = ex.Size / sizeof(RUNTIME_FUNCTION);
        }
        char path[MAX_PATH] = {};
        GetModuleFileNameA(hm[i], path, MAX_PATH);
        m.path = path;
        m.name = std::filesystem::path(path).filename().string();
        mods.push_back(std::move(m));
    }
    std::sort(mods.begin(), mods.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    return mods;
}

const Module* module_of(const std::vector<Module>& mods, uint64_t pc) {
    auto it = std::upper_bound(mods.begin(), mods.end(), pc, [](uint64_t v, const Module& m) { return v < m.base; });
    if (it == mods.begin()) return nullptr;
    --it;
    return pc < it->end ? &*it : nullptr;
}

// The function entry for pc from the image's table: a binary search, no lock
// (RtlLookupFunctionEntry may take the loader's, which the stopped thread
// could be holding).
const RUNTIME_FUNCTION* entry_of(const Module& m, uint64_t pc) {
    if (!m.rf) return nullptr;
    const DWORD rva = static_cast<DWORD>(pc - m.base);
    size_t lo = 0, hi = m.count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const RUNTIME_FUNCTION& f = m.rf[mid];
        if (rva < f.BeginAddress) hi = mid;
        else if (rva >= f.EndAddress) lo = mid + 1;
        else return &f;
    }
    return nullptr;
}

// The stopped thread's stack, innermost first. Nothing here allocates or
// locks: the thread may hold the heap's lock.
int walk(HANDLE th, const std::vector<Module>& mods, uint64_t* out) {
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(th, &ctx)) return 0;
    int n = 0;
    while (n < kDepth && ctx.Rip) {
        out[n++] = ctx.Rip;
        if (ctx.Rsp < g_stack_lo || ctx.Rsp + 8 > g_stack_hi) break;
        const Module* m = module_of(mods, ctx.Rip);
        if (!m) break;                                    // code outside any image (JIT, a thunk): stop
        const RUNTIME_FUNCTION* fe = entry_of(*m, ctx.Rip);
        if (!fe) {                                        // a leaf: the return address is on top
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        } else {
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, m->base, ctx.Rip, const_cast<PRUNTIME_FUNCTION>(fe), &ctx,
                             &handler_data, &frame, nullptr);
        }
    }
    return n;
}

// The image's preferred base (from the file: a debugger's addresses are
// relative to it, not to where ASLR put it).
uint64_t preferred_base(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return 0;
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof dos);
    if (!f || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    f.seekg(dos.e_lfanew);
    IMAGE_NT_HEADERS64 nt{};
    f.read(reinterpret_cast<char*>(&nt), sizeof nt);
    if (!f || nt.Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt.OptionalHeader.ImageBase;
}

std::string find_addr2line() {
    if (const char* v = std::getenv("GWS_ADDR2LINE"); v && *v) return v;
    char buf[MAX_PATH] = {};
    if (SearchPathA(nullptr, "addr2line.exe", nullptr, MAX_PATH, buf, nullptr)) return buf;
    for (const char* p : {"C:/Strawberry/c/bin/addr2line.exe", "C:/msys64/mingw64/bin/addr2line.exe",
                          "C:/msys64/ucrt64/bin/addr2line.exe", "C:/mingw64/bin/addr2line.exe"})
        if (std::filesystem::exists(p)) return p;
    return {};
}

// Run a program with stdin and stdout redirected to files, no window.
bool run_redirected(const std::string& cmdline, const std::string& in, const std::string& out) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE hin = CreateFileA(in.c_str(), GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE hout = CreateFileA(out.c_str(), GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, 0, nullptr);
    if (hin == INVALID_HANDLE_VALUE || hout == INVALID_HANDLE_VALUE) {
        if (hin != INVALID_HANDLE_VALUE) CloseHandle(hin);
        if (hout != INVALID_HANDLE_VALUE) CloseHandle(hout);
        return false;
    }
    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = hout;
    PROCESS_INFORMATION pi{};
    std::string cl = cmdline;
    const BOOL ok = CreateProcessA(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hin);
    CloseHandle(hout);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 120000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

struct Named { std::string func, where; };

// Function and file:line for addresses in the executable, through addr2line.
std::unordered_map<uint64_t, Named> name_in_exe(const Module& exe, const std::vector<uint64_t>& addrs, std::string& note) {
    std::unordered_map<uint64_t, Named> out;
    const std::string tool = find_addr2line();
    if (tool.empty()) { note = "no addr2line found (set GWS_ADDR2LINE): addresses only"; return out; }
    const uint64_t pref = preferred_base(exe.path);
    if (!pref) { note = "could not read " + exe.path; return out; }
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec);
    static std::atomic<unsigned> run_no{0};   // the sampler and memwatch may name at once
    const std::string tag = std::to_string(GetCurrentProcessId()) + "_" + std::to_string(run_no.fetch_add(1));
    const std::string in = (dir / ("gws_names_in_" + tag + ".txt")).string(), res = (dir / ("gws_names_out_" + tag + ".txt")).string();
    {
        std::ofstream f(in);
        char b[32];
        for (uint64_t a : addrs) { std::snprintf(b, sizeof b, "0x%llx\n", static_cast<unsigned long long>(a - exe.base + pref)); f << b; }
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (!run_redirected("\"" + tool + "\" -f -C -e \"" + exe.path + "\"", in, res)) { note = "could not run " + tool; return out; }
    std::ifstream f(res);
    std::string fn, loc;
    size_t i = 0, named = 0;
    while (i < addrs.size() && std::getline(f, fn) && std::getline(f, loc)) {
        if (!fn.empty() && fn.back() == '\r') fn.pop_back();
        if (!loc.empty() && loc.back() == '\r') loc.pop_back();
        if (const size_t d = loc.find(" (discriminator"); d != std::string::npos) loc.resize(d);
        if (fn != "??") ++named;
        out[addrs[i++]] = {fn, loc};
    }
    std::filesystem::remove(in, ec);
    std::filesystem::remove(res, ec);
    char b[160];
    std::snprintf(b, sizeof b, "addr2line: %zu of %zu addresses named in %.1f s", named, addrs.size(),
                  std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    note = b;
    return out;
}

void run(std::string zone, double seconds, double interval_ms) {
    std::vector<Module> mods = list_modules();
    struct Sample { int n; uint64_t pc[kDepth]; };
    std::vector<Sample> samples;
    samples.reserve(static_cast<size_t>(seconds * 1000.0 / std::max(0.1, interval_ms)) + 64);
    size_t taken = 0;
    // A high-resolution timer: Sleep's 15.6 ms tick would give 64 samples a
    // second, and Windows 11 may ignore timeBeginPeriod for a process.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    timeBeginPeriod(1);
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    auto refresh = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < end) {
        if (std::chrono::steady_clock::now() > refresh) {   // DLLs loaded meanwhile (scripts, the shader compiler)
            mods = list_modules();
            refresh = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        Sample s;
        s.n = 0;
        if (SuspendThread(g_thread) != static_cast<DWORD>(-1)) {
            bool keep = zone.empty();
            if (!keep && g_zones) {
                const uint32_t d = std::min(g_zones->depth, profile::ZoneStack::kMax);
                for (uint32_t k = 0; k < d && !keep; ++k)
                    keep = g_zones->tags[k] && std::strcmp(g_zones->tags[k], zone.c_str()) == 0;
            }
            if (keep) s.n = walk(g_thread, mods, s.pc);
            ResumeThread(g_thread);
            ++taken;
            if (s.n > 0) samples.push_back(s);
        }
        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(interval_ms * 10000.0);   // 100 ns units, relative
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(interval_ms * 1000.0)));
        }
    }
    timeEndPeriod(1);
    if (timer) CloseHandle(timer);
    spdlog::info("[sampler] {} samples taken, {} kept; naming them", taken, samples.size());

    // Name every address once: in the executable through addr2line (the
    // frames above the innermost are return addresses: one byte back is the
    // call), elsewhere the module and offset.
    Result r;
    r.zone = zone;
    r.seconds = seconds;
    r.interval_ms = interval_ms;
    r.taken = taken;
    r.kept = samples.size();
    const HMODULE self = GetModuleHandleA(nullptr);
    const Module* exe = module_of(mods, reinterpret_cast<uint64_t>(self));
    std::set<uint64_t> in_exe;
    for (const Sample& s : samples)
        for (int k = 0; k < s.n; ++k) {
            const uint64_t a = k ? s.pc[k] - 1 : s.pc[k];
            if (exe && a >= exe->base && a < exe->end) in_exe.insert(a);
        }
    std::unordered_map<uint64_t, Named> names;
    if (exe && !in_exe.empty()) names = name_in_exe(*exe, std::vector<uint64_t>(in_exe.begin(), in_exe.end()), r.symbols);
    auto name = [&](uint64_t a, bool& ours) -> Named {
        ours = false;
        const Module* m = module_of(mods, a);
        if (m == exe && exe) {
            ours = true;
            auto it = names.find(a);
            if (it != names.end() && it->second.func != "??") return it->second;
            char b[64];
            std::snprintf(b, sizeof b, "%s+0x%llx", exe->name.c_str(), static_cast<unsigned long long>(a - exe->base));
            return {b, b};
        }
        char b[96];
        std::snprintf(b, sizeof b, "%s+0x%llx", m ? m->name.c_str() : "?", static_cast<unsigned long long>(m ? a - m->base : a));
        return {m ? m->name : std::string("?"), b};
    };
    std::map<std::string, std::pair<std::string, size_t>> lines, top;
    std::map<std::string, std::pair<size_t, size_t>> funcs;   // self, total
    for (const Sample& s : samples) {
        std::set<std::string> seen;
        bool ours_found = false;
        for (int k = 0; k < s.n; ++k) {
            bool ours = false;
            const Named nm = name(k ? s.pc[k] - 1 : s.pc[k], ours);
            if (k == 0) {
                auto& t = top[nm.where];
                t.first = nm.func;
                ++t.second;
                ++funcs[nm.func].first;
            }
            if (ours && !ours_found) {
                auto& l = lines[nm.where];
                l.first = nm.func;
                ++l.second;
                ours_found = true;
            }
            if (seen.insert(nm.func).second) ++funcs[nm.func].second;
        }
    }
    const double kept = std::max<double>(1.0, double(r.kept));
    auto to_list = [&](const std::map<std::string, std::pair<std::string, size_t>>& m, std::vector<LineStat>& outv) {
        for (const auto& [w, v] : m) outv.push_back({w, v.first, v.second, 100.0 * double(v.second) / kept});
        std::sort(outv.begin(), outv.end(), [](const LineStat& a, const LineStat& b) { return a.samples > b.samples; });
    };
    to_list(lines, r.lines);
    to_list(top, r.top);
    for (const auto& [f, v] : funcs)
        r.funcs.push_back({f, v.first, v.second, 100.0 * double(v.first) / kept, 100.0 * double(v.second) / kept});
    std::sort(r.funcs.begin(), r.funcs.end(), [](const FuncStat& a, const FuncStat& b) { return a.total > b.total; });
    if (r.symbols.empty()) r.symbols = exe ? "no frames in the executable" : "the executable was not found";
    {
        std::lock_guard<std::mutex> lk(g_m);
        g_result = std::move(r);
        g_have = true;
    }
    g_running.store(false);
}

}  // namespace

bool set_target_this_thread() {
    if (g_thread) return true;
    HANDLE h = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return false;
    g_thread = h;
    g_zones = profile::thread_buffer().zones;
    // The stack's bounds: its top from the thread block, its bottom the start
    // of the reservation it lives in (GetCurrentThreadStackLimits needs Windows 8 headers).
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    g_stack_hi = reinterpret_cast<ULONG_PTR>(tib->StackBase);
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(&mbi, &mbi, sizeof mbi);
    g_stack_lo = reinterpret_cast<ULONG_PTR>(mbi.AllocationBase);
    return true;
}

bool start(const std::string& zone, double seconds, double interval_ms) {
    if (!g_thread || g_running.exchange(true)) return false;
    // Detached: a run ends by itself; one still going at exit just stops.
    std::thread([zone, seconds, interval_ms] { run(zone, seconds, interval_ms); }).detach();
    return true;
}

std::vector<Name> name_addresses(const std::vector<unsigned long long>& addrs, std::string& note) {
    std::vector<Name> out(addrs.size());
    const std::vector<Module> mods = list_modules();
    const Module* exe = module_of(mods, reinterpret_cast<uint64_t>(GetModuleHandleA(nullptr)));
    std::set<uint64_t> in_exe;
    for (uint64_t a : addrs)
        if (exe && a >= exe->base && a < exe->end) in_exe.insert(a);
    std::unordered_map<uint64_t, Named> names;
    if (exe && !in_exe.empty()) names = name_in_exe(*exe, std::vector<uint64_t>(in_exe.begin(), in_exe.end()), note);
    for (size_t i = 0; i < addrs.size(); ++i) {
        const uint64_t a = addrs[i];
        const Module* m = module_of(mods, a);
        char b[96];
        if (m && m == exe) {
            out[i].ours = true;
            auto it = names.find(a);
            // addr2line may know the line but not the function (code without
            // a DWARF subprogram, the replaced operator new): keep the line.
            if (it != names.end() && (it->second.func != "??" || it->second.where.rfind("??", 0) != 0)) {
                out[i].where = it->second.where.rfind("??", 0) == 0 ? std::string() : it->second.where;
                out[i].func = it->second.func != "??" ? it->second.func : out[i].where;
                if (!out[i].where.empty()) continue;
            }
            std::snprintf(b, sizeof b, "%s+0x%llx", exe->name.c_str(), static_cast<unsigned long long>(a - exe->base));
            out[i].func = out[i].where = b;
            continue;
        }
        std::snprintf(b, sizeof b, "%s+0x%llx", m ? m->name.c_str() : "?", static_cast<unsigned long long>(m ? a - m->base : a));
        out[i].func = m ? m->name : std::string("?");
        out[i].where = b;
    }
    if (note.empty()) note = exe ? "no addresses in the executable" : "the executable was not found";
    return out;
}

bool open_in_editor(const std::string& where) {
    // "C:/x/file.cpp:123" -> code -g "C:/x/file.cpp:123" (code is a .cmd: through cmd, no window)
    std::string cl = "cmd.exe /c code -g \"" + where + "\"";
    STARTUPINFOA si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

#else   // not Windows

bool set_target_this_thread() { return false; }
bool start(const std::string&, double, double) { return false; }
bool open_in_editor(const std::string&) { return false; }
std::vector<Name> name_addresses(const std::vector<unsigned long long>& addrs, std::string& note) {
    note = "naming is Windows only";
    return std::vector<Name>(addrs.size());
}

#endif

bool running() { return g_running.load(); }

bool take_result(Result& out) {
    std::lock_guard<std::mutex> lk(g_m);
    if (!g_have) return false;
    out = g_result;
    g_have = false;
    return true;
}

namespace {
std::string short_where(const std::string& w) {
    // The last two parts of a path: "renderer/foo.cpp:12".
    const size_t s1 = w.find_last_of("/\\");
    if (s1 == std::string::npos || s1 == 0) return w;
    const size_t s2 = w.find_last_of("/\\", s1 - 1);
    return s2 == std::string::npos ? w : w.substr(s2 + 1);
}
}  // namespace

std::string format(const Result& r, size_t top) {
    std::string o;
    char b[512];
    std::snprintf(b, sizeof b, "sampled %.1f s every %.1f ms%s%s: %zu samples, %zu kept (%s)\n", r.seconds, r.interval_ms,
                  r.zone.empty() ? "" : " in zone ", r.zone.c_str(), r.taken, r.kept, r.symbols.c_str());
    o += b;
    o += "lines (our code):\n";
    for (size_t i = 0; i < r.lines.size() && i < top; ++i) {
        std::snprintf(b, sizeof b, "  %5.1f%%  %-48s %s\n", r.lines[i].pct, short_where(r.lines[i].where).c_str(),
                      r.lines[i].func.substr(0, 90).c_str());
        o += b;
    }
    o += "functions (total / self):\n";
    for (size_t i = 0; i < r.funcs.size() && i < top; ++i) {
        std::snprintf(b, sizeof b, "  %5.1f%% %5.1f%%  %s\n", r.funcs[i].total_pct, r.funcs[i].self_pct,
                      r.funcs[i].func.substr(0, 110).c_str());
        o += b;
    }
    return o;
}

}  // namespace gws::sampler
