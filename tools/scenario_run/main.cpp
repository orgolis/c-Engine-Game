// scenario_run: render a project's scenarios and compare them to their baselines.
//
//   scenario_run <project folder | file.scenario>... [options]
//
//     --only <name>     just this scenario (more than one: repeat it)
//     --accept          run, then keep what came out as the new baseline
//     --accept-last     keep the last run's results as the baseline (no run)
//     --validation      also run each with the Vulkan validation layers
//     --editor <exe>    the editor to run (default: the one beside this tool)
//     --against <exe>   only measure: this older editor and ours by turns, on this
//                       machine, and what got slower or faster (results/against.txt)
//     --rounds <n>      how often each with --against (3); the middle value counts
//
// For a project folder it runs every <project>/scenarios/*.scenario. Each run
// writes <project>/scenarios/results/<name>/ (the shots, the viewport cropped
// out of them, a diff picture, the trace, the log) and the whole run
// results/report.txt and results/report.html. Baselines are kept in
// <project>/scenarios/baselines/<name>/. They belong to this machine: a
// different GPU or driver draws slightly differently and times differently.
//
// A scenario that presses and expects something (press, expect, never) is played
// by the editor, which judges it and writes results/<name>/play_result.txt. One
// that only expects needs no picture and no baseline. `gws run --headless` plays
// the same files without a window.
//
// Exit code: 0 everything passed (or is new), 1 something failed, 2 bad input.

#include "scenario.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
namespace sc = gws::scenario;
namespace tr = gws::trace;

namespace {

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool write_file(const fs::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
    return static_cast<bool>(f);
}

fs::path self_dir(const char* argv0) {
#ifdef _WIN32
    char buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    if (n > 0 && n < sizeof buf) return fs::path(buf).parent_path();
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return p.parent_path();
#endif
    return fs::absolute(argv0).parent_path();
}

// Every GWS_ switch this process was started with, so a scenario renders with
// what its file says and nothing left over in the shell.
std::vector<std::string> inherited_switches() {
    std::vector<std::string> names;
#ifdef _WIN32
    if (char* block = GetEnvironmentStringsA()) {
        for (const char* e = block; *e; e += std::strlen(e) + 1)
            if (std::strncmp(e, "GWS_", 4) == 0) names.emplace_back(e, std::strcspn(e, "="));
        FreeEnvironmentStringsA(block);
    }
#else
    for (char** e = environ; e && *e; ++e)
        if (std::strncmp(*e, "GWS_", 4) == 0) names.emplace_back(*e, std::strcspn(*e, "="));
#endif
    return names;
}

void set_env(const std::string& k, const std::string* v) {
#ifdef _WIN32
    SetEnvironmentVariableA(k.c_str(), v ? v->c_str() : nullptr);
#else
    if (v) setenv(k.c_str(), v->c_str(), 1); else unsetenv(k.c_str());
#endif
}

struct RunResult {
    bool   started = false, timed_out = false;
    int    exit_code = 0;
    double seconds = 0.0;
};

// Runs exe with args in dir, its output (both streams) into log, these
// variables set for it. Killed after timeout_s.
RunResult run_process(const fs::path& exe, const std::vector<std::string>& args, const fs::path& dir,
                      const fs::path& log, const std::vector<std::pair<std::string, std::string>>& env, int timeout_s) {
    RunResult r;
    for (const auto& [k, v] : env) set_env(k, &v);
    const auto t0 = std::chrono::steady_clock::now();
#ifdef _WIN32
    std::string cmd = "\"" + exe.string() + "\"";
    for (const auto& a : args) cmd += " \"" + a + "\"";
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE out = CreateFileA(log.string().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out;
    si.hStdError = out;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<char> line(cmd.begin(), cmd.end());
    line.push_back('\0');
    if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, dir.string().c_str(), &si, &pi)) {
        r.started = true;
        if (WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeout_s) * 1000u) == WAIT_TIMEOUT) {
            r.timed_out = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 10000);
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        r.exit_code = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
#else
    const pid_t pid = fork();
    if (pid == 0) {
        if (chdir(dir.c_str()) != 0) _exit(127);
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
        std::vector<std::string> keep;
        keep.push_back(exe.string());
        for (const auto& a : args) keep.push_back(a);
        std::vector<char*> argv;
        for (auto& a : keep) argv.push_back(a.data());
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    if (pid > 0) {
        r.started = true;
        int status = 0;
        for (;;) {
            const pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) break;
            if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(timeout_s)) {
                r.timed_out = true;
                kill(pid, SIGKILL);
                waitpid(pid, &status, 0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    }
#endif
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const auto& [k, v] : env) set_env(k, nullptr);
    return r;
}

std::string pct(double f) {
    char b[32];
    std::snprintf(b, sizeof b, f < 0.0001 && f > 0 ? "%.4f%%" : "%.2f%%", f * 100.0);
    return b;
}

std::string html_escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;"; else o += c;
    }
    return o;
}

struct ShotOutcome {
    int frame = 0;
    bool missing = false, is_new = false, failed = false;
    sc::ImageDiff diff;
    std::string note;
};

struct Outcome {
    std::string name;
    enum Status { Pass, Fail, New, Error } status = Pass;
    std::vector<std::string> lines;      // the report, first line the headline
    std::vector<ShotOutcome> shots;
    double seconds = 0.0;
    fs::path results;
};

const char* status_word(Outcome::Status s) {
    switch (s) {
        case Outcome::Pass: return "PASS";
        case Outcome::Fail: return "FAIL";
        case Outcome::New: return "NEW ";
        default: return "ERR ";
    }
}

struct Options {
    fs::path editor, against;
    int      rounds = 3;
    bool accept = false, accept_last = false, validation = false;
    bool strict = false;   // without a baseline a scenario fails (CI)
    std::vector<std::string> only;
};

fs::path project_of(const fs::path& scenario_file) {
    // <project>/scenarios/x.scenario
    return fs::absolute(scenario_file).parent_path().parent_path();
}

std::vector<std::string> read_shapes(const fs::path& p) {
    std::vector<std::string> v;
    std::istringstream in(read_file(p));
    std::string l;
    while (std::getline(in, l)) if (!l.empty()) v.push_back(l);
    return v;
}

/// What an editor is started with to show a scenario: everything but what is pressed and photographed,
/// and its own `env` lines, which come last.
std::vector<std::pair<std::string, std::string>> switches_of(const sc::Scenario& s, const fs::path& res, const fs::path& trace) {
    std::vector<std::pair<std::string, std::string>> env = {
        {"GWS_TEST_ASSUME_FOCUS", "1"},
        {"GWS_TRACE", trace.string()},
        {"GWS_TRACE_SPIKES", (res / "spikes").string()},   // the catcher's files with the run's, not the user's
        {"GWS_RENDER_SETTINGS_FILE", (res / "render_settings.txt").string()},
        {"GWS_EDITOR_INI", (res / "editor.ini").string()},
    };
    if (s.fixed_dt > 0.0) { char b[32]; std::snprintf(b, sizeof b, "%.9g", s.fixed_dt); env.emplace_back("GWS_FIXED_DT", b); }
    env.emplace_back("GWS_VSYNC", s.vsync ? "1" : "0");
    if (!s.camera.empty()) env.emplace_back("GWS_TEST_CAMERA", s.camera);
    if (s.play > 0) env.emplace_back("GWS_TEST_PLAY", std::to_string(s.play));
    if (!s.settings.empty()) env.emplace_back("GWS_RENDER_SETTINGS_OVERRIDE", s.settings);
    return env;
}

/// The older editor and ours by turns, and what became slower or faster. A slower zone is
/// news and not a failure; an editor that does not run is one.
Outcome run_against(const fs::path& file, const Options& opt) {
    Outcome o;
    o.name = file.stem().string();
    const fs::path project = project_of(file);
    o.results = project / "scenarios" / "results" / o.name;
    const fs::path res = o.results / "against", base = project / "scenarios" / "baselines" / o.name;
    const auto error = [&](const std::string& why) { o.status = Outcome::Error; o.lines.push_back(why); return o; };
    sc::Scenario s;
    std::string err;
    if (!sc::parse(read_file(file), s, err)) return error(file.filename().string() + ": " + err);
    std::error_code ec;
    fs::remove_all(res, ec);
    const uint64_t warm = static_cast<uint64_t>(s.warmup_frame());
    std::vector<tr::Comparison> runs;
    for (int round = 0; round < opt.rounds; ++round) {
        tr::Capture cap[2];
        for (int turn = 0; turn < 2; ++turn) {
            const int  ours = (round + turn) % 2;        // (whoever is first differs from round to round)
            const std::string who = std::string(ours ? "new_" : "old_") + std::to_string(round + 1);
            const fs::path dir = res / who;
            fs::create_directories(dir, ec);
            for (const char* keep : {"render_settings.txt", "editor.ini"})
                if (fs::exists(base / keep)) fs::copy_file(base / keep, dir / keep, fs::copy_options::overwrite_existing, ec);
            std::printf("  %-24s %s, round %d of %d...\n", o.name.c_str(), ours ? "new" : "old", round + 1, opt.rounds);
            std::fflush(stdout);
            auto env = switches_of(s, dir, dir / "trace.json");
            env.insert(env.end(), s.env.begin(), s.env.end());
            const RunResult run = run_process(ours ? opt.editor : opt.against, {"--scene", s.scene, "--frames", std::to_string(s.frames)}, project,
                                              dir / "editor.log", env, s.timeout_s);
            o.seconds += run.seconds;
            tr::Capture whole;
            if (!run.started || run.timed_out || run.exit_code != 0 || !tr::load((dir / "trace.json").string(), whole))
                return error(std::string("the ") + (ours ? "new" : "old") + " editor did not finish (results/" + o.name + "/against/" + who + "/editor.log)");
            cap[ours] = sc::from_frame(whole, warm);
        }
        runs.push_back(tr::compare(cap[0], cap[1]));
    }
    const tr::Comparison all = sc::middle_of(runs);
    const sc::PerfVerdict v = sc::judge_perf(all, s, true);
    char b[200];
    std::snprintf(b, sizeof b, "frame median %.2f -> %.2f ms (%d round(s), frames %d on)", v.p50_a, v.p50_b, opt.rounds, s.warmup_frame());
    o.lines.push_back(b);
    for (const auto& l : v.slower) o.lines.push_back("slower  " + l);
    for (const auto& l : v.faster) o.lines.push_back("faster  " + l);
    for (const char* n : {"cmd.draws", "gpu.mem_live_MB", "mem.heap_live_MB"})
        for (const auto& c : all.counters)
            if (c.name == n && std::abs(c.b - c.a) > 0.02 * std::max(c.a, 1.0)) {
                std::snprintf(b, sizeof b, "%s: %.0f -> %.0f", n, c.a, c.b);
                o.lines.push_back(b);
            }
    write_file(res / "compare.txt", tr::format_comparison(all, 60));
    return o;
}

Outcome run_one(const fs::path& file, const Options& opt) {
    Outcome o;
    o.name = file.stem().string();
    const fs::path project = project_of(file);
    const fs::path base = project / "scenarios" / "baselines" / o.name;
    const fs::path res = project / "scenarios" / "results" / o.name;
    o.results = res;
    auto error = [&](const std::string& why) {
        o.status = Outcome::Error;
        o.lines.insert(o.lines.begin(), why);
        return o;
    };

    sc::Scenario s;
    std::string err;
    if (!sc::parse(read_file(file), s, err)) return error(file.filename().string() + ": " + err);
    s.name = o.name;

    std::error_code ec;
    if (opt.accept_last) {
        if (!fs::exists(res / "shots.txt")) {
            o.status = Outcome::New;
            o.lines.push_back("no results to keep yet: run it first");
            return o;
        }
        fs::remove_all(base, ec);
        fs::create_directories(base, ec);
        for (const auto& e : fs::directory_iterator(res, ec)) {
            const std::string n = e.path().filename().string();
            if (n.rfind("shot_", 0) == 0 || n == "trace.json" || n == "problems.txt" || n == "render_settings.txt" || n == "editor.ini" ||
                n == "shots.txt")
                fs::copy_file(e.path(), base / n, fs::copy_options::overwrite_existing, ec);
        }
        o.status = Outcome::New;
        o.lines.push_back("the last results are now the baseline");
        return o;
    }

    fs::remove_all(res, ec);
    fs::create_directories(res / "raw", ec);
    // Results are this run's, not something to commit (baselines may be).
    if (const fs::path gi = project / "scenarios" / ".gitignore"; !fs::exists(gi)) write_file(gi, "results/\n");
    // The render settings the baseline was made with; a first run writes the
    // machine's own here (GWS_RENDER_SETTINGS_FILE).
    // And the panel layout it was made with (GWS_EDITOR_INI), so the viewport
    // is the same size however the panels have been moved since.
    for (const char* keep : {"render_settings.txt", "editor.ini"})
        if (fs::exists(base / keep))
            fs::copy_file(base / keep, res / keep, fs::copy_options::overwrite_existing, ec);

    const std::vector<int> frames = s.pictures() ? s.shot_frames() : std::vector<int>{};
    std::string shots_env;
    for (int f : frames)
        if (f < s.frames) shots_env += (shots_env.empty() ? "" : ",") + std::to_string(f);
    const fs::path raw = res / "raw" / "shot.tga";

    std::vector<std::pair<std::string, std::string>> env = switches_of(s, res, res / "trace.json");
    const bool plays = !s.play_test.empty(), pictures = s.pictures();
    const fs::path play_result = res / "play_result.txt";
    if (plays) {
        // Chance starts from the same number, and what a person has saved and set for this game stays out of it.
        if (!write_file(res / "play_test.txt", schizo::playtest::to_text(s.play_test))) return error("cannot write into " + res.string());
        env.emplace_back("GWS_PLAY_TEST", (res / "play_test.txt").string());
        env.emplace_back("GWS_PLAY_TEST_RESULT", play_result.string());
        env.emplace_back("GWS_TEST_SEED", "1");
        env.emplace_back("GWS_SAVE_DIR", (res / "save").string());
        env.emplace_back("GWS_SETTINGS_DIR", (res / "settings").string());
    }
    if (pictures && !shots_env.empty()) env.emplace_back("GWS_TEST_SHOTS", shots_env);
    env.insert(env.end(), s.env.begin(), s.env.end());

    std::vector<std::string> args = {"--scene", s.scene, "--frames", std::to_string(s.frames)};
    if (pictures) args.insert(args.end(), {"--screenshot", raw.string()});
    std::printf("  %-24s %s %d frames...\n", o.name.c_str(), pictures ? "rendering" : "playing", s.frames);
    std::fflush(stdout);
    const RunResult run = run_process(opt.editor, args, project, res / "editor.log", env, s.timeout_s);
    o.seconds = run.seconds;
    if (!run.started) return error("could not start " + opt.editor.string());

    bool failed = false;
    std::vector<std::string> notes;
    if (run.timed_out) { failed = true; notes.push_back("the editor did not finish in " + std::to_string(s.timeout_s) + " s (stopped)"); }
    else if (run.exit_code != 0) {
        failed = true;
        char b[96];
        std::snprintf(b, sizeof b, "the editor exited with code %d (0x%X)", run.exit_code, static_cast<unsigned>(run.exit_code));
        notes.push_back(b);
    }

    // ---- what it expected of the game ----
    std::vector<std::string> play_lines;
    if (plays) {
        schizo::playtest::Report report;
        if (schizo::playtest::from_text(read_file(play_result), report)) {
            play_lines = schizo::playtest::lines_of(report);
            failed |= !report.passed();
        } else {
            failed = true;
            play_lines.push_back("x the editor did not say how the test went: it ended before frame " + std::to_string(s.play_test.frames) + " of Play (results/" +
                                 o.name + "/editor.log), or it is too old for tests that play");
        }
    }

    // ---- pictures ----
    const bool have_base = fs::exists(base / "shots.txt");
    std::string shots_list;
    for (int f : frames) {
        ShotOutcome so;
        so.frame = f;
        fs::path shot = raw;
        if (f < s.frames) shot = res / "raw" / ("shot_" + std::to_string(f) + ".tga");
        sc::Image full;
        if (!sc::read_tga(shot.string(), full)) {
            so.missing = so.failed = true;
            so.note = "no picture of frame " + std::to_string(f);
            failed = true;
            o.shots.push_back(so);
            continue;
        }
        sc::Image view = full;
        std::ifstream rect(shot.string() + ".rect");
        int rx = 0, ry = 0, rw = 0, rh = 0;
        if (rect >> rx >> ry >> rw >> rh && rw > 16 && rh > 16) view = sc::crop(full, rx, ry, rw, rh);
        const std::string fname = "shot_" + std::to_string(f) + ".tga";
        sc::write_tga((res / fname).string(), view);
        shots_list += std::to_string(f) + "\n";
        sc::Image old;
        if (!have_base || !sc::read_tga((base / fname).string(), old)) {
            so.is_new = true;
            so.note = "no baseline picture";
        } else {
            so.diff = sc::diff_images(old, view, s.pixel_delta);
            if (so.diff.size_mismatch) {
                so.failed = true;
                char b[160];
                std::snprintf(b, sizeof b, "frame %d: the viewport is %dx%d, the baseline's %dx%d (the window or the panels moved?)",
                              f, view.w, view.h, old.w, old.h);
                so.note = b;
            } else {
                so.failed = so.diff.changed_frac > s.max_changed;
                char b[256];
                if (so.diff.changed == 0)
                    std::snprintf(b, sizeof b, "frame %d: same (largest change %d/255)", f, so.diff.max_delta);
                else
                    std::snprintf(b, sizeof b, "frame %d: %s of the view changed (allowed %s), around x %d-%d, y %d-%d, largest %d/255",
                                  f, pct(so.diff.changed_frac).c_str(), pct(s.max_changed).c_str(), so.diff.x0, so.diff.x1,
                                  so.diff.y0, so.diff.y1, so.diff.max_delta);
                so.note = b;
                if (so.diff.changed) sc::write_tga((res / ("diff_" + std::to_string(f) + ".tga")).string(), so.diff.picture);
            }
            failed |= so.failed;
            // For the HTML report (a browser shows BMP as it is).
            const bool big = view.w > 1000;
            sc::write_bmp((res / ("base_" + std::to_string(f) + ".bmp")).string(), big ? sc::half(old) : old);
            if (!so.diff.size_mismatch)
                sc::write_bmp((res / ("diff_" + std::to_string(f) + ".bmp")).string(),
                              big ? sc::half(so.diff.picture) : so.diff.picture);
        }
        sc::write_bmp((res / ("now_" + std::to_string(f) + ".bmp")).string(), view.w > 1000 ? sc::half(view) : view);
        o.shots.push_back(so);
    }
    write_file(res / "shots.txt", shots_list);

    // ---- the log ----
    const sc::LogScan scan = sc::scan_log(read_file(res / "editor.log"));
    {
        std::string text;
        for (const auto& sh : scan.shapes) text += sh + "\n";
        write_file(res / "problems.txt", text);
    }
    std::vector<std::string> new_problems;
    if (have_base) {
        const std::vector<std::string> before = read_shapes(base / "problems.txt");
        for (const auto& sh : scan.shapes)
            if (std::find(before.begin(), before.end(), sh) == before.end()) new_problems.push_back(sh);
    }
    if (!new_problems.empty()) {
        failed = true;
        notes.push_back(std::to_string(new_problems.size()) + " new error(s) in the log:");
        for (size_t i = 0; i < new_problems.size() && i < 6; ++i) notes.push_back("    " + new_problems[i]);
    }

    // ---- validation (its own run: the layers slow everything down) ----
    if (opt.validation || s.validation) {
        auto venv = env;
        venv.erase(std::remove_if(venv.begin(), venv.end(), [](const auto& kv) { return kv.first == "GWS_TRACE" || kv.first == "GWS_PLAY_TEST_RESULT"; }), venv.end());
        fs::remove_all(res / "save", ec);   // (what the first run saved is not there for this one either)
        venv.emplace_back("GWS_VALIDATION", "1");
        std::vector<std::string> vargs = {"--scene", s.scene, "--frames", std::to_string(s.frames)};
        std::printf("  %-24s again with validation...\n", o.name.c_str());
        std::fflush(stdout);
        const RunResult vr = run_process(opt.editor, vargs, project, res / "validation.log", venv, s.timeout_s * 3);
        o.seconds += vr.seconds;
        const sc::LogScan vs = sc::scan_log(read_file(res / "validation.log"));
        if (vs.validation > 0) {
            failed = true;
            notes.push_back(std::to_string(vs.validation) + " validation message(s), " + std::to_string(vs.shapes.size()) +
                            " kind(s) -- results/" + o.name + "/validation.log:");
            for (size_t i = 0; i < vs.shapes.size() && i < 4; ++i) notes.push_back("    " + vs.shapes[i]);
        } else if (vr.timed_out || vr.exit_code != 0) {
            failed = true;
            notes.push_back("the validation run did not finish cleanly");
        }
    }

    // ---- timings ----
    std::vector<std::string> perf_lines;
    bool perf_failed = false;
    tr::Capture now_cap, old_cap;
    const bool have_now = tr::load((res / "trace.json").string(), now_cap);
    if (!have_now) notes.push_back("no trace written");
    if (!s.budgets.empty()) {
        const tr::Summary used = have_now ? tr::summarize(sc::from_frame(now_cap, static_cast<uint64_t>(s.warmup_frame()))) : tr::Summary{};
        for (const auto& v : sc::judge_budgets(used, s)) {
            perf_lines.push_back((v.failed ? "x " : "  ") + v.text);
            failed |= v.failed;
        }
    }
    if (have_now && s.perf != "off" && have_base && tr::load((base / "trace.json").string(), old_cap)) {
        const uint64_t warm = static_cast<uint64_t>(s.warmup_frame());
        const tr::Comparison cmp = tr::compare(sc::from_frame(old_cap, warm), sc::from_frame(now_cap, warm));
        const sc::PerfVerdict pv = sc::judge_perf(cmp, s);
        char b[200];
        std::snprintf(b, sizeof b, "frame median %.2f -> %.2f ms (frames %d on)", pv.p50_a, pv.p50_b, s.warmup_frame());
        perf_lines.push_back(b);
        if (pv.machine_slow) {
            std::snprintf(b, sizeof b, "timings not judged: everything took about %.1fx as long (the machine was slower, not one part)", pv.scale);
            perf_lines.push_back(b);
        }
        for (const auto& l : pv.slower) perf_lines.push_back("slower  " + l);
        for (size_t i = 0; i < pv.faster.size() && i < 4; ++i) perf_lines.push_back("faster  " + pv.faster[i]);
        perf_failed = pv.regressed() && s.perf == "fail";
        write_file(res / "compare.txt", tr::format_comparison(cmp, 40));
    }
    failed |= perf_failed;

    // ---- the verdict ----
    bool any_new = pictures && !have_base;
    for (const auto& so : o.shots) any_new |= so.is_new;
    failed |= any_new && opt.strict;
    o.status = failed ? Outcome::Fail : (any_new ? Outcome::New : Outcome::Pass);
    char head[256];
    std::snprintf(head, sizeof head, "%zu shot(s), %d error line(s) in the log, %.0f s", o.shots.size(),
                  scan.errors + scan.criticals, o.seconds);
    o.lines.push_back(head);
    o.lines.insert(o.lines.end(), play_lines.begin(), play_lines.end());
    if (any_new && !have_base) o.lines.push_back("no baseline yet: look at results/" + o.name + "/ and keep it with --accept-last");
    for (const auto& so : o.shots) o.lines.push_back((so.failed ? "x " : "  ") + so.note);
    for (const auto& n : notes) o.lines.push_back(n);
    for (const auto& l : perf_lines) o.lines.push_back(l);

    if (opt.accept) {
        fs::remove_all(base, ec);
        fs::create_directories(base, ec);
        for (const auto& e : fs::directory_iterator(res, ec)) {
            const std::string n = e.path().filename().string();
            if ((n.rfind("shot_", 0) == 0 && e.path().extension() == ".tga") || n == "trace.json" || n == "problems.txt" ||
                n == "render_settings.txt" || n == "editor.ini" || n == "shots.txt")
                fs::copy_file(e.path(), base / n, fs::copy_options::overwrite_existing, ec);
        }
        o.lines.push_back("kept as the baseline");
    }
    return o;
}

void write_html(const fs::path& path, const std::vector<Outcome>& all) {
    std::ostringstream h;
    h << "<!DOCTYPE html><html><head><meta charset='utf-8'><title>Scenarios</title><style>"
         "body{font:14px system-ui,sans-serif;background:#16181c;color:#d8dade;margin:24px}"
         "h2{margin:28px 0 6px;font-size:17px}.PASS{color:#6fcf7f}.FAIL,.ERR{color:#ff7a70}.NEW{color:#e9c46a}"
         "pre{background:#202329;padding:8px 10px;border-radius:6px;white-space:pre-wrap;margin:4px 0}"
         ".row{display:flex;gap:8px;flex-wrap:wrap}.row figure{margin:0}.row img{max-width:31vw;border:1px solid #333}"
         "figcaption{font-size:12px;color:#9aa0a6}</style></head><body><h1>Scenarios</h1>";
    for (const auto& o : all) {
        std::string st = status_word(o.status);
        st.erase(st.find_last_not_of(' ') + 1);
        h << "<h2><span class='" << st << "'>" << st << "</span> " << html_escape(o.name) << "</h2><pre>";
        for (const auto& l : o.lines) h << html_escape(l) << "\n";
        h << "</pre>";
        for (const auto& so : o.shots) {
            if (so.missing) continue;
            const std::string f = std::to_string(so.frame), dir = o.name + "/";
            h << "<div class='row'>";
            if (!so.is_new) h << "<figure><img src='" << dir << "base_" << f << ".bmp'><figcaption>baseline, frame " << f << "</figcaption></figure>";
            h << "<figure><img src='" << dir << "now_" << f << ".bmp'><figcaption>now</figcaption></figure>";
            if (!so.is_new && !so.diff.size_mismatch)
                h << "<figure><img src='" << dir << "diff_" << f << ".bmp'><figcaption>changed pixels in red</figcaption></figure>";
            h << "</div>";
        }
    }
    h << "</body></html>\n";
    write_file(path, h.str());
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    std::vector<fs::path> inputs;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--accept") opt.accept = true;
        else if (a == "--accept-last") opt.accept_last = true;
        else if (a == "--validation") opt.validation = true;
        else if (a == "--strict") opt.strict = true;
        else if (a == "--only" && i + 1 < argc) opt.only.push_back(argv[++i]);
        else if (a == "--editor" && i + 1 < argc) opt.editor = fs::absolute(argv[++i]);
        else if (a == "--against" && i + 1 < argc) opt.against = fs::absolute(argv[++i]);
        else if (a == "--rounds" && i + 1 < argc) opt.rounds = std::clamp(std::atoi(argv[++i]), 1, 50);
        else if (a == "-h" || a == "--help") { inputs.clear(); break; }
        else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
        else inputs.emplace_back(a);
    }
    if (inputs.empty()) {
        std::printf("scenario_run <project folder | file.scenario>... [--only name] [--accept] [--accept-last]\n"
                    "             [--validation] [--strict] [--editor path] [--against older-editor [--rounds 3]]\n"
                    "Renders each scenario (<project>/scenarios/*.scenario) and compares it to its baseline.\n"
                    "--strict: a scenario without a baseline fails.\n"
                    "What a scenario expects of the game (expect, never) is judged too; one that only expects needs no baseline.\n");
        return 2;
    }
    if (opt.editor.empty()) {
#ifdef _WIN32
        opt.editor = self_dir(argv[0]) / "editor.exe";
#else
        opt.editor = self_dir(argv[0]) / "editor";
#endif
    }
    if (!opt.accept_last && !fs::exists(opt.editor)) {
        std::fprintf(stderr, "no editor at %s (--editor <path>)\n", opt.editor.string().c_str());
        return 2;
    }

    if (!opt.against.empty() && !fs::exists(opt.against)) {
        std::fprintf(stderr, "no editor at %s (--against <path>)\n", opt.against.string().c_str());
        return 2;
    }

    std::vector<fs::path> files;
    for (const auto& in : inputs) {
        std::error_code ec;
        if (fs::is_directory(in, ec)) {
            std::vector<fs::path> found;
            for (const auto& e : fs::directory_iterator(in / "scenarios", ec))
                if (e.path().extension() == ".scenario") found.push_back(fs::absolute(e.path()));
            std::sort(found.begin(), found.end());
            if (found.empty()) std::fprintf(stderr, "no scenarios in %s\n", (in / "scenarios").string().c_str());
            files.insert(files.end(), found.begin(), found.end());
        } else if (fs::exists(in, ec)) {
            files.push_back(fs::absolute(in));
        } else {
            std::fprintf(stderr, "not found: %s\n", in.string().c_str());
            return 2;
        }
    }
    if (!opt.only.empty())
        files.erase(std::remove_if(files.begin(), files.end(), [&](const fs::path& p) {
                        return std::find(opt.only.begin(), opt.only.end(), p.stem().string()) == opt.only.end();
                    }), files.end());
    if (files.empty()) { std::fprintf(stderr, "no scenario to run\n"); return 2; }

    if (!opt.accept_last) {
        const auto inherited = inherited_switches();
        for (const auto& n : inherited) set_env(n, nullptr);
        if (!inherited.empty()) std::printf("(ignoring %zu GWS_ switch(es) from the shell: a scenario sets its own)\n", inherited.size());
    }

    std::vector<Outcome> all;
    for (const auto& f : files) all.push_back(opt.against.empty() ? run_one(f, opt) : run_against(f, opt));

    // The report: on screen, results/report.txt, results/report.html (per project).
    std::string text;
    int failed = 0, passed = 0, fresh = 0;
    for (const auto& o : all) {
        failed += o.status == Outcome::Fail || o.status == Outcome::Error;
        passed += o.status == Outcome::Pass;
        fresh += o.status == Outcome::New;
        text += std::string(status_word(o.status)) + "  " + o.name + "\n";
        for (const auto& l : o.lines) text += "      " + l + "\n";
    }
    char tail[160];
    std::snprintf(tail, sizeof tail, "\n%d passed, %d failed, %d new (of %zu)\n", passed, failed, fresh, all.size());
    text += tail;
    std::printf("\n%s", text.c_str());
    std::map<fs::path, std::vector<Outcome>> by_project;
    for (const auto& o : all) by_project[o.results.parent_path()].push_back(o);
    for (const auto& [dir, list] : by_project) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::string t;
        for (const auto& o : list) {
            t += std::string(status_word(o.status)) + "  " + o.name + "\n";
            for (const auto& l : o.lines) t += "      " + l + "\n";
        }
        if (!opt.against.empty()) {
            write_file(dir / "against.txt", t);
            std::printf("report: %s\n", (dir / "against.txt").string().c_str());
            continue;
        }
        write_file(dir / "report.txt", t);
        write_html(dir / "report.html", list);
        std::printf("report: %s\n", (dir / "report.html").string().c_str());
    }
    return failed ? 1 : 0;
}
