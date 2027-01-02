// ============================================================================
// gws — the engine command line.
//
// One entry point to everything the engine can do without a GUI. This exists
// because three separate consumers all needed the same thing and none of them
// can drive an editor window:
//
//   * CI, which until now had to hand-roll a shell loop over the check binaries
//   * automation and scripts
//   * external AI agents — an agent that
//     can run the game, read the failure and try again is worth far more than
//     one that autocompletes, and this is the interface that makes it possible
//
// Design rules:
//   * every subcommand supports --json, because a machine is a first-class
//     caller here, not an afterthought
//   * exit code is the contract: 0 = success, non-zero = failure, always
//   * no subcommand lies about what it did — anything unimplemented says so and
//     exits non-zero rather than silently succeeding
// ============================================================================
#include "gws/platform/local_link.h"
#include "gws/platform/copy_file.h"
#include "gws/platform/user_dirs.h"
#include "asset_credits.h"
#include "project_links.h"
#include "receive.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>

#ifndef GWS_ENGINE_VERSION
#define GWS_ENGINE_VERSION "unknown"
#endif

namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------- utilities

fs::path g_exe_dir;   // directory holding gws.exe — sibling tools live here too

fs::path sibling_tool(const std::string& name) {
#ifdef _WIN32
    return g_exe_dir / (name + ".exe");
#else
    return g_exe_dir / name;
#endif
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else {
                    o += c;
                }
        }
    }
    return o;
}

// Run a command, capture its combined output, return its exit code.
// Output is captured rather than inherited so that --json stays parseable.
int run_capture(const std::string& cmd, std::string& out) {
    out.clear();
    // `cmd` must arrive with its own internal quoting already correct.
    // 2>&1 so a tool that reports failures on stderr is not silently lost.
    std::string full = cmd + " 2>&1";
#ifdef _WIN32
    // cmd.exe strips the OUTERMOST pair of quotes from the command line. With a
    // quoted program path and a quoted argument, that strip lands on the wrong
    // pair and a path containing a space ("ProjectSchizo - Copy") breaks apart.
    // Wrapping the whole line in one more pair is the documented remedy.
    full = "\"" + full + "\"";
#endif
#ifdef _WIN32
    FILE* p = _popen(full.c_str(), "r");
#else
    FILE* p = popen(full.c_str(), "r");
#endif
    if (!p) return 127;
    char buf[4096];
    while (std::fgets(buf, sizeof buf, p)) out += buf;
#ifdef _WIN32
    const int rc = _pclose(p);
#else
    const int rc = pclose(p);
#endif
    return rc;
}

std::string last_line(const std::string& s) {
    if (s.empty()) return {};
    size_t end = s.find_last_not_of("\r\n");
    if (end == std::string::npos) return {};
    size_t begin = s.find_last_of('\n', end);
    return s.substr(begin == std::string::npos ? 0 : begin + 1,
                    end - (begin == std::string::npos ? 0 : begin));
}

bool has_flag(int argc, char** argv, const char* flag) {
    for (int i = 0; i < argc; ++i)
        if (std::strcmp(argv[i], flag) == 0) return true;
    return false;
}

const char* opt_value(int argc, char** argv, const char* name) {
    for (int i = 0; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], name) == 0) return argv[i + 1];
    return nullptr;
}

// ------------------------------------------------------------------- version

int cmd_version(bool json) {
    if (json) std::printf("{\"engine\":\"%s\"}\n", GWS_ENGINE_VERSION);
    else      std::printf("GameWorldshaper engine %s\n", GWS_ENGINE_VERSION);
    return 0;
}

// ---------------------------------------------------------------------- test

// The GPU-requiring checks. They create a Vulkan instance and enumerate
// physical devices, so on a machine with no GPU or ICD they fail regardless of
// the engine's health. `test` skips them there rather than reporting a false
// failure — the same policy CI applies, now owned by the tool instead of by a
// copy of the list living in a YAML file.
bool needs_gpu(const std::string& name) {
    return name == "texture_check" || name == "model_check" || name == "skinning_check" ||
           name == "gbufferresize_check" || name == "terraingpu_check" || name == "scenedraws_check";
}

int cmd_test(int argc, char** argv) {
    const bool json     = has_flag(argc, argv, "--json");
    const bool list     = has_flag(argc, argv, "--list");
    const bool with_gpu = has_flag(argc, argv, "--gpu");
    const char* filter  = opt_value(argc, argv, "--filter");

    std::vector<std::string> checks;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(g_exe_dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        std::string stem = e.path().stem().string();
        if (stem.size() > 6 && stem.rfind("_check") == stem.size() - 6) {
            if (filter && stem.find(filter) == std::string::npos) continue;
            checks.push_back(stem);
        }
    }
    std::sort(checks.begin(), checks.end());

    if (checks.empty()) {
        std::fprintf(stderr, "gws test: no *_check binaries found next to %s\n",
                     g_exe_dir.string().c_str());
        return 1;
    }

    if (list) {
        if (json) {
            std::printf("{\"checks\":[");
            for (size_t i = 0; i < checks.size(); ++i)
                std::printf("%s\"%s\"", i ? "," : "", checks[i].c_str());
            std::printf("]}\n");
        } else {
            for (const auto& c : checks) std::printf("%s\n", c.c_str());
        }
        return 0;
    }

    struct Result { std::string name, summary; int rc = 0; bool skipped = false; };
    std::vector<Result> results;
    int pass = 0, fail = 0, skip = 0;

    for (const auto& name : checks) {
        Result r; r.name = name;
        if (needs_gpu(name) && !with_gpu) {
            r.skipped = true; r.summary = "needs a Vulkan device (pass --gpu to run anyway)";
            ++skip;
        } else {
            const fs::path exe = sibling_tool(name);
            std::string out;
            r.rc = run_capture("\"" + exe.string() + "\"", out);
            r.summary = last_line(out);
            if (r.rc == 0) ++pass; else ++fail;
            if (!json) {
                std::printf("%-6s %-22s %s\n", r.rc == 0 ? "PASS" : "FAIL",
                            name.c_str(), r.summary.c_str());
                if (r.rc != 0) std::printf("%s\n", out.c_str());
            }
        }
        if (!json && r.skipped)
            std::printf("%-6s %-22s %s\n", "SKIP", name.c_str(), r.summary.c_str());
        results.push_back(std::move(r));
    }

    if (json) {
        std::printf("{\"passed\":%d,\"failed\":%d,\"skipped\":%d,\"checks\":[", pass, fail, skip);
        for (size_t i = 0; i < results.size(); ++i) {
            const auto& r = results[i];
            std::printf("%s{\"name\":\"%s\",\"status\":\"%s\",\"exit\":%d,\"summary\":\"%s\"}",
                        i ? "," : "", r.name.c_str(),
                        r.skipped ? "skipped" : (r.rc == 0 ? "passed" : "failed"),
                        r.rc, json_escape(r.summary).c_str());
        }
        std::printf("]}\n");
    } else {
        std::printf("\n%d passed, %d failed, %d skipped\n", pass, fail, skip);
    }
    return fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------- cook

int cmd_cook(int argc, char** argv) {
    const bool json = has_flag(argc, argv, "--json");
    const std::string src = argc > 2 && argv[2][0] != '-' ? argv[2] : "assets/models";
    const std::string out = argc > 3 && argv[3][0] != '-' ? argv[3] : "cooked";

    const fs::path cooker = sibling_tool("assetcook");
    if (!fs::exists(cooker)) {
        std::fprintf(stderr, "gws cook: assetcook not found next to gws (build it first)\n");
        return 1;
    }
    std::string output;
    const int rc = run_capture("\"" + cooker.string() + "\" \"" + src + "\" \"" + out + "\"", output);
    if (json) {
        std::printf("{\"ok\":%s,\"exit\":%d,\"src\":\"%s\",\"out\":\"%s\",\"summary\":\"%s\"}\n",
                    rc == 0 ? "true" : "false", rc,
                    json_escape(src).c_str(), json_escape(out).c_str(),
                    json_escape(last_line(output)).c_str());
    } else {
        std::printf("%s", output.c_str());
    }
    return rc == 0 ? 0 : 1;
}

// ------------------------------------------------------------------ validate

// Every file the project names is there (assets/project_links.h). Loads nothing: fast
// enough for every save, and it runs in CI, where there is no graphics card. `--unused`
// lists the files that nothing names as well; those are no mistake. What a script
// names is told, but does not fail: it may never be used.
int cmd_validate(int argc, char** argv) {
    const bool json = has_flag(argc, argv, "--json");
    const std::string dir = argc > 2 && argv[2][0] != '-' ? argv[2] : ".";

    std::vector<std::string> problems, hints;
    gws::assets::ProjectLinks links;
    if (!fs::exists(fs::path(dir) / "project.schizo")) {
        problems.push_back("no project.schizo in " + dir);
    } else {
        links = gws::assets::check_links(dir);
        for (const auto& m : links.broken) (m.in_script ? hints : problems).push_back(gws::assets::in_words(m));
    }
    const bool unused = has_flag(argc, argv, "--unused");
    if (json) {
        const auto list = [](const char* name, const std::vector<std::string>& l) {
            std::printf(",\"%s\":[", name);
            for (size_t i = 0; i < l.size(); ++i) std::printf("%s\"%s\"", i ? "," : "", json_escape(l[i]).c_str());
            std::printf("]");
        };
        std::printf("{\"ok\":%s", problems.empty() ? "true" : "false");
        list("problems", problems);
        list("hints", hints);
        if (unused) {
            std::vector<std::string> names;
            for (const auto& u : links.unused) names.push_back(u.file);
            list("unused", names);
        }
        std::printf("}\n");
    } else {
        for (const auto& p : problems) std::printf("problem: %s\n", p.c_str());
        for (const auto& h : hints) std::printf("hint: %s\n", h.c_str());
        if (unused) for (const auto& u : links.unused) std::printf("unused: %s (%llu bytes)\n", u.file.c_str(), static_cast<unsigned long long>(u.bytes));
        if (problems.empty()) std::printf("validate: ok (%zu files read, %zu names in them)\n", links.files, links.mentions);
        else std::printf("validate: %zu problems\n", problems.size());
    }
    return problems.empty() ? 0 : 1;
}

// ------------------------------------------------------------------- credits

// Who made the project's models, pictures and sounds (assets/asset_credits.h): prints what an
// exported game gets as CREDITS.txt, and what is missing. Ends with 1 when something is.
int cmd_credits(int argc, char** argv) {
    const fs::path dir = argc > 2 && argv[2][0] != '-' ? argv[2] : ".";
    std::vector<std::string> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir / "assets", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) files.push_back(it->path().lexically_relative(dir).generic_string());
    const auto r = gws::assets::credit_report(gws::assets::Credits::read(dir), files);
    const fs::path name = fs::absolute(dir, ec).lexically_normal();
    std::printf("%s", gws::assets::credits_text((name.has_filename() ? name : name.parent_path()).filename().string(), r).c_str());
    for (const auto& w : gws::assets::credit_warnings(r)) std::fprintf(stderr, "credits: %s\n", w.c_str());
    return r.nothing_said.empty() && r.no_maker.empty() ? 0 : 1;
}

// ---------------------------------------------------------------------- docs

// Generated from the authorable component registry — see tools/docgen. Kept as
// a separate binary because it must LINK the ECS to read the registry, while
// gws itself deliberately links nothing and only drives sibling tools.
int cmd_docs(int argc, char** argv) {
    const char* out = opt_value(argc, argv, "--out");
    const fs::path gen = sibling_tool("docgen");
    if (!fs::exists(gen)) {
        std::fprintf(stderr, "gws docs: docgen not found next to gws (build it first)\n");
        return 1;
    }
    std::string cmd = "\"" + gen.string() + "\"";
    if (out) { cmd += " --out \""; cmd += out; cmd += "\""; }

    // The script API reference comes from parsing the shared C table's header —
    // it carries no runtime metadata, so it cannot be walked like the component
    // registry. Same single-source-of-truth guarantee, different mechanism.
    if (const char* sh = opt_value(argc, argv, "--script-api")) {
        cmd += " --script-api \""; cmd += sh; cmd += "\"";
        if (const char* so = opt_value(argc, argv, "--script-out")) {
            cmd += " --script-out \""; cmd += so; cmd += "\"";
        }
    }
    std::string output;
    const int rc = run_capture(cmd, output);
    std::printf("%s", output.c_str());
    return rc == 0 ? 0 : 1;
}

// --------------------------------------------------------------------- world
// A whole world from a preset, written as a scene (worldgen does the work).
int cmd_world(int argc, char** argv, bool json) {
    const fs::path gen = sibling_tool("worldgen");
    if (!fs::exists(gen)) {
        std::fprintf(stderr, "gws world: worldgen not found next to gws (build it first)\n");
        return 1;
    }
    std::string cmd = "\"" + gen.string() + "\"";
    for (const char* o : {"--save", "--preset", "--size", "--resolution", "--seed", "--rivers", "--height", "--materials"})
        if (const char* v = opt_value(argc, argv, o)) { cmd += " "; cmd += o; cmd += " \""; cmd += v; cmd += "\""; }
    if (json) cmd += " --json";
    if (!opt_value(argc, argv, "--save")) cmd += " --help";
    std::string output;
    const int rc = run_capture(cmd, output);
    std::printf("%s", output.c_str());
    return rc == 0 ? 0 : 1;
}

// --------------------------------------------------------------------- crash

// Crash reports -> a grouped, filable bug (issue #11).
//
// Deliberately NOT filed by the engine at crash time. Two reasons: a shipped
// game must not carry credentials, and the moment of a crash is the worst
// possible time to depend on the network. Instead the reports sit on disk and a
// developer (or CI) files them with `gh`, which is already authenticated.
//
// Grouping is by SIGNATURE — a hash of the crashing frames — so one bug is one
// issue no matter how many times it fires. Without that, an auto-filer is just
// a way to create a hundred duplicate issues.

// Frames from the OS, the driver and the validation layer are where a crash
// SURFACES, not where it comes from. Including them in the signature would make
// every unrelated crash inside ntdll look like the same bug.
bool is_system_module(const std::string& m) {
    static const char* sys[] = { "ntdll", "kernel32", "kernelbase", "user32", "gdi32",
                                 "nvoglv", "amdvlk", "igdrcl", "vklayer", "vulkan-1",
                                 "msvcrt", "ucrtbase", "combase", "win32u",
                                 "libc.so", "libstdc++", "libgcc_s", "ld-linux", "linux-vdso", "libvulkan", "libm.so" };
    std::string lower;
    for (char c : m) lower += static_cast<char>(std::tolower(c));
    for (const char* s : sys)
        if (lower.find(s) != std::string::npos) return true;
    return false;
}

struct CrashReport {
    std::string path, time, app, reason, signature, top_frame;
    std::string game, player;      // one that a player sent: which game, and what the player says
};

// FNV-1a over the first few non-system "module+RVA" pairs. RVA rather than the
// absolute address, because ASLR makes absolute addresses differ every run —
// hashing those would give every crash a unique signature and group nothing.
std::string crash_signature(const std::vector<std::pair<std::string, std::string>>& frames) {
    uint64_t h = 1469598103934665603ULL;
    int used = 0;
    for (const auto& f : frames) {
        if (is_system_module(f.first)) continue;
        for (char c : f.first + "+" + f.second) {
            h ^= static_cast<unsigned char>(c);
            h *= 1099511628211ULL;
        }
        if (++used == 5) break;   // the top few frames identify the bug
    }
    if (used == 0) return "unknown";
    char buf[24];
    std::snprintf(buf, sizeof buf, "%08x", static_cast<unsigned>(h & 0xffffffffu));
    return buf;
}

bool parse_crash_report(const fs::path& p, CrashReport& out) {
    std::ifstream f(p);
    if (!f) return false;
    out.path = p.string();
    std::string line;
    std::vector<std::pair<std::string, std::string>> frames;
    while (std::getline(f, line)) {
        if (line.rfind("=== other threads", 0) == 0) break;   // not where it crashed
        auto field = [&](const char* key, std::string& dst) {
            const std::string k = std::string(key) + ":";
            if (line.rfind(k, 0) == 0) {
                std::string v = line.substr(k.size());
                while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
                while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
                dst = v;
            }
        };
        field("time", out.time);
        field("app", out.app);
        field("game", out.game);
        field("player", out.player);
        field("reason", out.reason);

        // "#00  editor.exe  +0x00298541  symbol  [0x...]"
        if (line.size() > 3 && line[0] == '#') {
            std::istringstream is(line);
            std::string idx, mod, rva;
            is >> idx >> mod >> rva;
            if (!mod.empty() && rva.rfind("+0x", 0) == 0) {
                frames.emplace_back(mod, rva);
                if (out.top_frame.empty() && !is_system_module(mod))
                    out.top_frame = mod + " " + rva;
            }
        }
    }
    out.signature = crash_signature(frames);
    return !out.time.empty() || !frames.empty();
}

fs::path crash_dir(int argc, char** argv) {
    if (const char* d = opt_value(argc, argv, "--dir")) return d;
    // The same function the editor writes through, so the two cannot disagree.
    const fs::path d = gws::platform::user_dir(gws::platform::UserDir::Diagnostics);
    return d.empty() ? fs::path("diagnostics") : d;
}

int cmd_crash(int argc, char** argv) {
    const std::string sub  = argc > 2 && argv[2][0] != '-' ? argv[2] : "list";
    const bool        json = has_flag(argc, argv, "--json");
    const fs::path    dir  = crash_dir(argc, argv);
    if (sub == "receive") {
        const char* port = opt_value(argc, argv, "--port");
        const char* most = opt_value(argc, argv, "--count");
        return receive_reports(dir, port ? std::atoi(port) : 7780, most ? std::atoi(most) : 0);
    }

    std::error_code ec;
    std::vector<CrashReport> reports;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        const std::string name = e.path().filename().string();
        if (name.rfind("crash_report_", 0) != 0) continue;
        CrashReport r;
        if (parse_crash_report(e.path(), r)) reports.push_back(std::move(r));
    }
    std::sort(reports.begin(), reports.end(),
              [](const CrashReport& a, const CrashReport& b) { return a.time > b.time; });

    if (sub == "list") {
        if (json) {
            std::printf("{\"dir\":\"%s\",\"reports\":[", json_escape(dir.string()).c_str());
            for (size_t i = 0; i < reports.size(); ++i) {
                const auto& r = reports[i];
                std::printf("%s{\"signature\":\"%s\",\"time\":\"%s\",\"app\":\"%s\","
                            "\"reason\":\"%s\",\"top_frame\":\"%s\",\"path\":\"%s\"}",
                            i ? "," : "", r.signature.c_str(), json_escape(r.time).c_str(),
                            json_escape(r.app).c_str(), json_escape(r.reason).c_str(),
                            json_escape(r.top_frame).c_str(), json_escape(r.path).c_str());
            }
            std::printf("]}\n");
        } else if (reports.empty()) {
            std::printf("no crash reports in %s\n", dir.string().c_str());
        } else {
            std::printf("%zu crash report(s) in %s\n\n", reports.size(), dir.string().c_str());
            for (const auto& r : reports) {
                std::printf("  [%s]  %s  %-22s  %s%s%s\n", r.signature.c_str(), r.time.c_str(),
                            r.reason.c_str(), r.top_frame.c_str(), r.game.empty() ? "" : "  -- ", r.game.c_str());
                if (!r.player.empty()) std::printf("              the player: %s\n", r.player.c_str());
            }
            std::printf("\ngrouped by signature: identical signatures are the same bug.\n");
        }
        return 0;
    }

    if (sub == "file") {
        const char* repo = opt_value(argc, argv, "--repo");
        if (!repo) repo = "orgolis/c-Engine-Game";
        if (reports.empty()) { std::printf("nothing to file\n"); return 0; }

        // One issue per signature, not per crash.
        std::vector<std::string> seen;
        int filed = 0, skipped = 0;
        for (const auto& r : reports) {
            if (std::find(seen.begin(), seen.end(), r.signature) != seen.end()) { ++skipped; continue; }
            seen.push_back(r.signature);

            std::string q;
            const int rc = run_capture("gh issue list --repo " + std::string(repo) +
                                       " --search \"crash-sig:" + r.signature +
                                       "\" --state all --json number --jq \".[0].number\"", q);
            const bool exists = (rc == 0 && !last_line(q).empty() && last_line(q) != "null");
            if (exists) {
                std::printf("  [%s] already filed as #%s\n", r.signature.c_str(), last_line(q).c_str());
                ++skipped;
                continue;
            }
            if (has_flag(argc, argv, "--dry-run")) {
                std::printf("  [%s] would file: %s in %s\n", r.signature.c_str(),
                            r.reason.c_str(), r.top_frame.c_str());
                ++filed;
                continue;
            }
            std::string body = "Auto-filed from a local crash report.\n\ncrash-sig:" + r.signature +
                               "\n\n| | |\n|---|---|\n| time | " + r.time + " |\n| app | " + r.app +
                               " |\n| reason | " + r.reason + " |\n| top frame | `" + r.top_frame +
                               "` |\n\nSymbolize against the matching release's symbols asset.\n";
            std::string bodyfile = (fs::temp_directory_path() / ("gws_crash_" + r.signature + ".md")).string();
            { std::ofstream bf(bodyfile); bf << body; }
            std::string out2;
            const int rc2 = run_capture("gh issue create --repo " + std::string(repo) +
                                        " --title \"Crash: " + r.reason + " [" + r.signature + "]\"" +
                                        " --body-file \"" + bodyfile + "\" --label bug", out2);
            std::printf("  [%s] %s\n", r.signature.c_str(),
                        rc2 == 0 ? last_line(out2).c_str() : "FAILED to file");
            if (rc2 == 0) ++filed;
        }
        std::printf("\n%d filed, %d skipped (already known or duplicate signature)\n", filed, skipped);
        return 0;
    }

    std::fprintf(stderr, "gws crash: unknown subcommand '%s' (expected list, file or receive)\n", sub.c_str());
    return 2;
}

// ------------------------------------------------------------------- project

// Read/modify gameplay state from outside the editor — the agent-facing
// surface. Separate binary because it links the ECS.
int cmd_project(int argc, char** argv) {
    const fs::path exe = sibling_tool("projectctl");
    if (!fs::exists(exe)) {
        std::fprintf(stderr, "gws project: projectctl not found next to gws (build it first)\n");
        return 1;
    }
    std::string cmd = "\"" + exe.string() + "\"";
    for (int i = 2; i < argc; ++i) {
        cmd += " ";
        const std::string a = argv[i];
        cmd += (a.find(' ') != std::string::npos) ? ("\"" + a + "\"") : a;
    }
    std::string output;
    const int rc = run_capture(cmd, output);
    std::printf("%s", output.c_str());
    return rc == 0 ? 0 : 1;
}

// ----------------------------------------------------------------------- run

// Headless simulation. Separate binary because it must LINK the ECS; gws itself
// deliberately links nothing and drives sibling tools.
int cmd_run(int argc, char** argv) {
    const fs::path exe = sibling_tool("headless");
    if (!fs::exists(exe)) {
        std::fprintf(stderr, "gws run: headless not found next to gws (build it first)\n");
        return 1;
    }
    std::string cmd = "\"" + exe.string() + "\"";
    // Forward everything after `run` except --headless, which is the default
    // and only mode: there is no windowed mode to select here.
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) continue;
        cmd += " ";
        const std::string a = argv[i];
        cmd += (a.find(' ') != std::string::npos) ? ("\"" + a + "\"") : a;
    }
    std::string output;
    const int rc = run_capture(cmd, output);
    std::printf("%s", output.c_str());
    return rc == 0 ? 0 : 1;
}

// --------------------------------------------------------------------- build

int cmd_build(int argc, char** argv) {
    const char* preset = opt_value(argc, argv, "--preset");
    const char* target = opt_value(argc, argv, "--target");
    std::string cmd = "cmake --build --preset ";
    cmd += preset ? preset : "windows-debug";
    if (target) { cmd += " --target "; cmd += target; }
    std::printf("+ %s\n", cmd.c_str());
    return std::system(cmd.c_str()) == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- screenshot

// A picture of a scene without a person at the editor: starts the editor
// outside the screen, which writes the 3D picture once everything has loaded.
int cmd_screenshot(int argc, char** argv) {
    const bool json = has_flag(argc, argv, "--json");
    auto fail = [&](const std::string& why) {
        if (json) std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(why).c_str());
        else      std::fprintf(stderr, "gws screenshot: %s\n", why.c_str());
        return 1;
    };
    // cmd.exe gets the line: a quote inside a name would end it early.
    for (int i = 2; i < argc; ++i)
        if (std::strchr(argv[i], '"')) return fail("a name cannot contain a quote");

    if (argc < 3 || argv[2][0] == '-') return fail("which scene? gws screenshot <file.scene> --out <file.png>");
    std::error_code ec;
    const fs::path scene = fs::absolute(argv[2], ec);
    if (!fs::is_regular_file(scene, ec)) return fail("no such scene: " + scene.string());

    const char*    o   = opt_value(argc, argv, "--out");
    const fs::path out = fs::absolute(o ? fs::path(o) : fs::path(scene.stem().string() + ".png"), ec);

    // The project the scene belongs to: named, or the nearest folder above it.
    fs::path manifest;
    if (const char* p = opt_value(argc, argv, "--project")) {
        manifest = fs::absolute(p, ec);
        if (fs::is_directory(manifest, ec)) manifest /= "project.schizo";
        if (!fs::is_regular_file(manifest, ec)) return fail("no such project: " + manifest.string());
    } else {
        for (fs::path d = scene.parent_path(); !d.empty(); d = d.parent_path()) {
            if (fs::is_regular_file(d / "project.schizo", ec)) { manifest = d / "project.schizo"; break; }
            if (d == d.root_path()) break;
        }
    }

    const fs::path editor = sibling_tool("editor");
    if (!fs::exists(editor)) return fail("the editor is not next to gws (build it first)");
    std::string line = "\"" + editor.string() + "\" --scene \"" + scene.string() + "\" --picture \"" + out.string() + "\"";
    if (!manifest.empty()) line += " --project \"" + manifest.string() + "\"";
    if (const char* size = opt_value(argc, argv, "--size")) {
        unsigned w = 0, h = 0;
        if (std::sscanf(size, "%ux%u", &w, &h) != 2 || w < 64 || h < 64 || w > 8192 || h > 8192)
            return fail("--size is <width>x<height>, each 64 to 8192");
        line += " --picture-size " + std::to_string(w) + "x" + std::to_string(h);
    }
    if (const char* cam = opt_value(argc, argv, "--camera")) {
        float v[6];
        if (std::sscanf(cam, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
            return fail("--camera is x,y,z,tx,ty,tz: where it is and what it looks at");
        char b[192];
        std::snprintf(b, sizeof b, " --picture-camera %.6g,%.6g,%.6g,%.6g,%.6g,%.6g", v[0], v[1], v[2], v[3], v[4], v[5]);
        line += b;
    }

    std::string log;
    const int  rc    = run_capture(line, log);
    const bool wrote = log.find("[picture] wrote ") != std::string::npos;
    if (rc != 0 || !wrote) {
        if (log.find("No Vulkan devices found") != std::string::npos || log.find("vkCreateInstance") != std::string::npos)
            return fail("needs a graphics card with Vulkan, and this computer shows none");
        // The last thing the editor called an error says most.
        std::string why;
        for (size_t at = 0; at < log.size();) {
            const size_t end = std::min(log.find('\n', at), log.size());
            const std::string l = log.substr(at, end - at);
            if (l.find("[error]") != std::string::npos || l.find("[critical]") != std::string::npos) why = l;
            at = end + 1;
        }
        return fail("the editor wrote no picture (exit code " + std::to_string(rc) + "): " + (why.empty() ? last_line(log) : why));
    }
    if (json) std::printf("{\"ok\":true,\"file\":\"%s\"}\n", json_escape(out.string()).c_str());
    else      std::printf("%s\n", out.string().c_str());
    return 0;
}

// ---- editor: the open editor, from outside ------------------------------------

const char* const kEditorHelp =
    "gws editor <request> -- works in the editor that is open. A change is on the screen with\n"
    "the next frame; nothing is saved or loaded for it. The editor asks its user the first time\n"
    "(View > AI assistant).\n"
    "\n"
    "see:\n"
    "  state                      project, scene, selection, windows, camera, last step\n"
    "  events [since]             what has happened: steps, selection, Play, windows, messages\n"
    "  watch                      the same as it happens, until Ctrl+C\n"
    "  log [n] [warnings|errors]  the Output panel\n"
    "  find [name=part] [has=Light] [model=part] [tag=part] [under=#12]\n"
    "       [near=x,y,z,metres] [selected] [limit=50]\n"
    "  show [object] [all]        its settings, those that are not as always; none: the selected one\n"
    "  show scene                 sky, fog, wind\n"
    "  ground x,z                 how high the ground is there\n"
    "  picture [window] [--out <file.png>]   the 3D view, or the whole window\n"
    "\n"
    "change (each is one step for Ctrl+Z):\n"
    "  do < file                  blocks as below, all of them or none\n"
    "  undo, redo                 only steps that were made this way\n"
    "  select <object|none>       look x,y,z,tx,ty,tz    look <object> from=10\n"
    "  play, pause, stop          save    open <scene>\n"
    "  commands, run <command>    what the command palette (Ctrl+P) has\n"
    "\n"
    "An object is #12 (from `find`), its ID in the scene file (x871), or a name only it has.\n"
    "\n"
    "blocks:\n"
    "  [SET #12]            also [SET #12 #13] and [SET where has=Light near=0,0,0,20]\n"
    "  AT=4,0,2             where it is in the world     TURN=0,90,0  degrees    SIZE=2 or 1,2,1\n"
    "  ON_GROUND=0.5        so far above the ground      PARENT=#7 or none\n"
    "  LIGHT_INTENSITY=5    any line that `show` lists; a component it lacks comes with its lines\n"
    "  Health.current=50    the gameplay components      ADD=Health    REMOVE=Light\n"
    "  [ADD]                a new object: NAME=, MODEL=assets/models/crate.glb or SHAPE=cube, ...\n"
    "  [COPY #12]           a copy of it, with the lines below changed\n"
    "  [PREFAB assets/prefabs/House.prefab]\n"
    "  [DELETE #12]\n"
    "  [SCENE]              FOG=..., as `show scene` lists them\n"
    "\n"
    "  --pid <n>            which editor, when more than one is open\n"
    "  --wait <seconds>     for the answer (default 120: its user may have to allow it first)\n";

struct OpenEditor { std::string pid, version, project, scene; };
std::vector<OpenEditor> open_editors() {
    std::vector<OpenEditor> out;
    const fs::path cache = gws::platform::user_dir(gws::platform::UserDir::Cache);
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(cache / "assistant", ec)) {
        if (f.path().extension() != ".txt") continue;
        OpenEditor e;
        std::ifstream in(f.path());
        for (std::string l; std::getline(in, l);) {
            const auto equals = l.find('=');
            const std::string key = l.substr(0, equals), value = equals == std::string::npos ? "" : l.substr(equals + 1);
            if (key == "pid") e.pid = value;
            else if (key == "version") e.version = value;
            else if (key == "project") e.project = value;
            else if (key == "scene") e.scene = value;
        }
        in.close();
        if (!e.pid.empty() && gws::platform::local_server_there("editor-" + e.pid)) out.push_back(std::move(e));
        else fs::remove(f.path(), ec);      // of one that went down
    }
    return out;
}

int cmd_editor(int argc, char** argv, bool json) {
    const auto fail = [&](const std::string& why) {
        if (json) std::printf("{\"ok\":false,\"answer\":\"%s\"}\n", json_escape(why).c_str());
        else      std::fprintf(stderr, "gws editor: %s%s", why.c_str(), !why.empty() && why.back() == '\n' ? "" : "\n");
        return 1;
    };
    std::string request, blocks, out_file, pid;
    bool        in_brackets = false;
    double      wait = 120.0;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--json") continue;
        if ((a == "--out" || a == "--pid" || a == "--wait") && i + 1 < argc) {
            const std::string v = argv[++i];
            if (a == "--out") out_file = v;
            else if (a == "--pid") pid = v;
            else wait = std::max(1.0, std::atof(v.c_str()));
            continue;
        }
        if (request == "do") {         // blocks on the command line: a line for each word, but [SET Old Lamp] is one
            blocks += blocks.empty() ? "" : in_brackets ? " " : "\n";
            blocks += a;
            in_brackets = blocks.rfind('[') != std::string::npos && blocks.find(']', blocks.rfind('[')) == std::string::npos;
            continue;
        }
        // name="Old Lamp" comes here without its quotes.
        const auto equals = a.find('=');
        const bool space = a.find(' ') != std::string::npos;
        request += (request.empty() ? "" : " ");
        request += !space ? a : equals != std::string::npos ? a.substr(0, equals + 1) + "\"" + a.substr(equals + 1) + "\"" : argc == 3 || request.empty() ? a : "\"" + a + "\"";
    }
    if (request.empty() || request == "help") { std::printf("%s", kEditorHelp); return 0; }
    if (request == "do") {
        std::string body = blocks;
        char part[4096];
        for (size_t n; blocks.empty() && (n = std::fread(part, 1, sizeof part, stdin)) > 0;) body.append(part, n);
        request += "\n" + body;
    }

    const auto editors = open_editors();
    if (editors.empty())
        return fail("no editor is open that can be asked. One is needed from version 0.9.55 on, with View > AI assistant not on Never");
    const OpenEditor* to = nullptr;
    for (const auto& e : editors) if (pid.empty() ? editors.size() == 1 : e.pid == pid) to = &e;
    if (!to) {
        std::string all = "which one? --pid ...\n";
        for (const auto& e : editors) all += "  " + e.pid + "  " + (e.project.empty() ? "no project" : e.project) + "  " + e.scene + "\n";
        return fail(all);
    }

    const auto ask = [&](const std::string& what, std::string& answer) {
        std::string text;
        switch (gws::platform::ask_local("editor-" + to->pid, what, text, wait)) {
            case gws::platform::LinkResult::Ok: break;
            case gws::platform::LinkResult::NobodyThere: answer = "the editor is gone"; return false;
            case gws::platform::LinkResult::TimedOut:    answer = "the editor did not answer in time"; return false;
            case gws::platform::LinkResult::Failed:      answer = "the editor broke off"; return false;
        }
        answer = text.size() > 3 ? text.substr(3) : std::string();
        return text.compare(0, 3, "OK\n") == 0;
    };
    std::string answer;
    if (request == "watch") {
        for (std::string since = "0";;) {
            if (!ask("events " + since, answer)) return fail(answer);
            if (answer.compare(0, 13, "nothing since") != 0) {
                std::printf("%s", answer.c_str());
                std::fflush(stdout);
                const auto line = answer.rfind('\n', answer.size() - 2);
                const std::string last = answer.substr(line == std::string::npos ? 0 : line + 1);
                since = last.substr(0, last.find(' '));
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    if (!ask(request, answer)) return fail(answer);
    if (request.compare(0, 7, "picture") == 0 && !out_file.empty()) {
        const fs::path made(answer.substr(0, answer.find('\n')));
        std::error_code ec;
        if (!gws::platform::copy_over(made, out_file, ec)) return fail("the picture is " + made.string() + ", and could not be copied to " + out_file);
        answer = out_file + "\n";
    }
    if (json) std::printf("{\"ok\":true,\"answer\":\"%s\"}\n", json_escape(answer).c_str());
    else      std::printf("%s", answer.c_str());
    return 0;
}

int usage() {
    std::printf(
        "gws — GameWorldshaper engine CLI (%s)\n"
        "\n"
        "usage: gws <command> [options]\n"
        "\n"
        "commands:\n"
        "  version              print the engine version\n"
        "  test                 run the headless check suite\n"
        "     --json              machine-readable results\n"
        "     --list              list checks without running them\n"
        "     --filter <substr>   only checks whose name contains <substr>\n"
        "     --gpu               also run checks that need a Vulkan device\n"
        "  cook [src] [out]     run the asset pipeline (default assets/models -> cooked)\n"
        "  validate [dir]       check a project manifest and the files it references\n"
        "  credits [dir]        who made the project's models, pictures and sounds, and what is missing\n"
        "  docs                 generate the component reference from the registry\n"
        "     --out <file>        write markdown to a file instead of stdout\n"
        "  project <sub>        read/modify gameplay state outside the editor\n"
        "     list    --load <f> [--json]\n"
        "     add|remove --load <f> --save <f> --entity <id|name> --component <name>\n"
        "     set     ... --field <name> --value <value>\n"
        "     <f> is a scene's .gameplay file (an object goes by its ID, x123, or its\n"
        "     name) or a saved game (by its Save Id). One line of it changes.\n"
        "     (no --save means nothing is written: queries are read-only)\n"
        "  run [--headless]     run the gameplay simulation with no window\n"
        "     --frames <n>        frames to simulate (default 60)\n"
        "     --rate <hz>         fixed timestep rate (default 60)\n"
        "     --load <file>       load a .gameplay / save file\n"
        "     --project <dir>     load the gameplay of the scene the project starts with\n"
        "     --save-to <file>    write what the run has made of it\n"
        "     --demo              seed a small world, as a self-check\n"
        "     <project> --scenarios          play the project's scenarios that expect something\n"
        "     <project> --scenario <file>    play this one (press, expect and never lines)\n"
        "     --log               with scenarios: what the engine and the scripts say\n"
        "  world                a whole world from a preset, written as a scene\n"
        "     --save <file>       the .scene to write (the heightmap etc. beside it)\n"
        "     --preset <name>     Rolling hills (default), Mountains, Islands, Plain\n"
        "     --size <m>          the land's side (keeps the preset's cell size)\n"
        "     --resolution <n>    cells a side   --seed <n>   --rivers <n>   --height <m>\n"
        "     --materials <dir>   write ground materials there (default: none)\n"
        "  build                build via a CMake preset\n"
        "     --preset <name>     default: windows-debug\n"
        "     --target <name>     default: all\n"
        "  screenshot <scene>   a picture of a scene as .png, without opening the editor\n"
        "                       (needs a graphics card with Vulkan)\n"
        "     --out <file>        default: the scene's name, in this folder\n"
        "     --camera <x,y,z,tx,ty,tz>  where the camera is and what it looks at\n"
        "                         (default: the editor's own start view)\n"
        "     --size <w>x<h>      default 1920x1080\n"
        "     --project <dir>     default: the project the scene lies in\n"
        "  editor <request>     see and change what is open in the editor right now\n"
        "                       (`gws editor help`)\n"
        "\n"
        "every command accepts --json. exit code is the contract: 0 = success.\n",
        GWS_ENGINE_VERSION);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    g_exe_dir = fs::absolute(fs::path(argv[0])).parent_path();

    if (argc > 1 && std::strcmp(argv[1], "editor") == 0) return cmd_editor(argc, argv, has_flag(argc, argv, "--json"));
    if (argc < 2 || has_flag(argc, argv, "--help") || has_flag(argc, argv, "-h"))
        return usage();

    const std::string cmd  = argv[1];
    const bool        json = has_flag(argc, argv, "--json");

    if (cmd == "version")    return cmd_version(json);
    if (cmd == "test")       return cmd_test(argc, argv);
    if (cmd == "cook")       return cmd_cook(argc, argv);
    if (cmd == "validate")   return cmd_validate(argc, argv);
    if (cmd == "credits")    return cmd_credits(argc, argv);
    if (cmd == "docs")       return cmd_docs(argc, argv);
    if (cmd == "project")    return cmd_project(argc, argv);
    if (cmd == "crash")      return cmd_crash(argc, argv);
    if (cmd == "build")      return cmd_build(argc, argv);
    if (cmd == "run")        return cmd_run(argc, argv);
    if (cmd == "world")      return cmd_world(argc, argv, json);
    if (cmd == "screenshot") return cmd_screenshot(argc, argv);

    std::fprintf(stderr, "gws: unknown command '%s' (try --help)\n", cmd.c_str());
    return 2;
}
