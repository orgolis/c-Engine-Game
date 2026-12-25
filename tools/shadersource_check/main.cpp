// ============================================================================
// shadersource_check — the GLSL a human edits must still be the SPIR-V that runs.
//
// The engine ships precompiled SPIR-V baked into the binary as generated header
// arrays. Nothing connected those arrays to the GLSL anyone edits, and that gap
// is not hypothetical: `lighting_pass.frag` had been sitting in the tree in a
// state where it did not even COMPILE, because the engine runs the baked array
// and nobody ever fed the file to a compiler.
//
// A stale shader source is a nasty kind of wrong. It does not fail — you edit
// it, rebuild, see no change, and conclude the edit did nothing. Then you edit
// harder.
//
// So: compile each source and compare it to the array that actually ships.
//
// ONE SOURCE FOR EACH SHADER. The sources are the files in tools/, which
// regen_spirv.py compiles into the arrays. There used to be more: a folder of
// copies below engine/, and shader texts inside the renderer's .cpp files,
// which nothing compiled. They drifted, and an edit of one did nothing. So a
// shader file below engine/, editor/ or game/, a shader file in a folder below
// tools/, and a shader text in the renderer's code all fail here, by name. This
// part needs no compiler.
//
// WHAT COUNTS AS EQUAL. SPIR-V carries debug annotations (OpSource, OpName,
// OpLine, OpSourceExtension…) and a header word identifying which compiler
// produced it. Those change with the toolchain and change nothing about what
// the GPU does — three of these shaders were originally built by glslc rather
// than glslangValidator and differ in exactly that way. Comparing raw bytes
// would report drift on every SDK upgrade, and a check that cries wolf gets
// switched off. So this walks the instruction stream and compares everything
// EXCEPT debug instructions, which is the strongest claim that is also stable.
//
// The comparison is skipped (it does not fail) when glslangValidator is absent.
// ============================================================================
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The arrays that actually ship, each with its source (shared with the
// editor's shader hot reload).
#include "shader_table.h"

namespace fs = std::filesystem;

namespace {

int g_pass = 0, g_fail = 0, g_skip = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

// SPIR-V debug instructions: present or absent, the GPU behaves identically.
bool is_debug_opcode(uint16_t op) {
    switch (op) {
        case 3:   // OpSource
        case 4:   // OpSourceExtension
        case 5:   // OpName
        case 6:   // OpMemberName
        case 7:   // OpString
        case 8:   // OpLine
        case 317: // OpNoLine
        case 330: // OpModuleProcessed
            return true;
        default:  return false;
    }
}

// Instruction stream with debug info and the header stripped. Two modules with
// the same significant stream do the same thing.
std::vector<uint32_t> significant(const std::vector<uint32_t>& words) {
    std::vector<uint32_t> out;
    if (words.size() < 5 || words[0] != 0x07230203u) return out;
    size_t i = 5;                                  // skip magic/version/generator/bound/schema
    while (i < words.size()) {
        const uint32_t first = words[i];
        const uint16_t len   = static_cast<uint16_t>(first >> 16);
        const uint16_t op    = static_cast<uint16_t>(first & 0xFFFFu);
        if (len == 0 || i + len > words.size()) break;   // malformed; stop rather than guess
        if (!is_debug_opcode(op))
            out.insert(out.end(), words.begin() + static_cast<long>(i),
                       words.begin() + static_cast<long>(i + len));
        i += len;
    }
    return out;
}

std::vector<uint32_t> read_spv(const fs::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const auto n = static_cast<size_t>(f.tellg());
    f.seekg(0);
    if (n < 20 || (n % 4) != 0) return {};
    std::vector<uint32_t> w(n / 4);
    f.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(n));
    return f ? w : std::vector<uint32_t>{};
}

fs::path find_glslang() {
    if (const char* sdk = std::getenv("VULKAN_SDK")) {
        std::error_code ec;
        const fs::path c = fs::path(sdk) /
#ifdef _WIN32
            "Bin" / "glslangValidator.exe";
#else
            "bin" / "glslangValidator";
#endif
        if (fs::exists(c, ec)) return c;
    }
    return {};
}

// The repo root, found by walking up from the executable looking for a marker
// that only the source checkout has. An installed engine has neither.
fs::path find_repo_root(const fs::path& exe_dir) {
    std::error_code ec;
    for (fs::path d = exe_dir; !d.empty(); d = d.parent_path()) {
        if (fs::exists(d / "engine" / "renderer" / "gpu" / "vulkan" / "shader_table.h", ec) &&
            fs::is_directory(d / "tools", ec))
            return d;
        if (d == d.parent_path()) break;
    }
    return {};
}

struct Case {
    const char*     file;      // in tools/
    const uint32_t* shipped;
    uint32_t        shipped_bytes;
    const char*     defines = "";   // e.g. "-DGWS_RAY_QUERY" for a variant
};

bool is_shader_file(const fs::path& p) {
    const std::string e = p.extension().string();
    for (const char* s : {".vert", ".frag", ".comp", ".geom", ".tesc", ".tese", ".glsl"})
        if (e == s) return true;
    return false;
}

// Every shader has its one source in tools/ itself (see the top).
void check_one_source(const fs::path& root) {
    std::error_code ec;
    std::vector<std::string> found;
    const auto name = [&](const fs::path& p) { return p.lexically_relative(root).generic_string(); };
    size_t in_tools = 0, code_files = 0;

    for (const char* top : {"engine", "editor", "game", "tools"}) {
        for (auto it = fs::recursive_directory_iterator(root / top, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const fs::path& p = it->path();
            if (!is_shader_file(p)) continue;
            if (p.parent_path() == root / "tools") ++in_tools;
            else found.push_back(name(p));
        }
    }
    for (auto it = fs::recursive_directory_iterator(root / "engine" / "renderer", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string e = it->path().extension().string();
        if (e != ".cpp" && e != ".h") continue;
        ++code_files;
        std::ifstream f(it->path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.find("#version ") != std::string::npos) found.push_back(name(it->path()) + " (a shader text in the code)");
    }
    std::sort(found.begin(), found.end());

    // Nothing found because nothing was looked at would not be a pass.
    check(in_tools > 0 && code_files > 0, "looked at " + std::to_string(in_tools) + " shaders in tools/ and " +
                                              std::to_string(code_files) + " files of the renderer");
    std::string msg = "every shader has its one source in tools/";
    for (const auto& s : found) msg += "\n         also: " + s;
    check(found.empty(), msg);
}

}  // namespace

int main(int argc, char** argv) {
    std::printf("=== shadersource_check ===\n\n");

    const fs::path exe_dir = fs::absolute(fs::path(argv[0])).parent_path();
    const fs::path glslang = find_glslang();
    const fs::path root    = find_repo_root(exe_dir);

    if (root.empty()) {
        std::printf("SKIP shadersource_check: needs a source checkout, not an installed engine\n");
        return 0;
    }

    check_one_source(root);
    const int source_fail = g_fail;   // everything after this is drift
    if (source_fail)
        std::printf("FAIL shadersource_check: a shader has a source outside tools/. Nothing builds it.\n"
                    "Keep the one in tools/ and delete the other.\n");

    if (glslang.empty()) {
        std::printf("SKIP the comparison with what ships: glslangValidator not found (set VULKAN_SDK)\n");
        return source_fail ? 1 : 0;
    }

    // Shader hot reload tells which shipped shader a module was made from by
    // its words. Rows that ship the very same words from different sources
    // cannot be told apart: an edit of one reloads them all (it says so).
    // Listed here so that is known, not a surprise.
    {
        struct Row { const char* file; const char* flags; const uint32_t* w; uint32_t n; };
        const Row rows[] = {
#define GWS_ROW(file, flags, words, bytes) {file, flags, words, bytes},
            GWS_SHADER_TABLE(GWS_ROW)
#undef GWS_ROW
        };
        std::string clash;
        const size_t count = sizeof rows / sizeof rows[0];
        for (size_t i = 0; i < count; ++i)
            for (size_t k = i + 1; k < count; ++k)
                if (rows[i].n == rows[k].n && std::memcmp(rows[i].w, rows[k].w, rows[i].n) == 0 &&
                    (std::strcmp(rows[i].file, rows[k].file) != 0 || std::strcmp(rows[i].flags, rows[k].flags) != 0))
                    clash += std::string("\n         ") + rows[i].file + " [" + rows[i].flags + "] = " + rows[k].file +
                             " [" + rows[k].flags + "]";
        if (!clash.empty())
            std::printf("  NOTE shipped shaders with the same words (hot reload reloads them together):%s\n", clash.c_str());
    }

    const Case cases[] = {
#define GWS_CASE(file, defines, words, bytes) {file, words, bytes, defines},
        GWS_SHADER_TABLE(GWS_CASE)
#undef GWS_CASE
    };

    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path() / "gws_shadersource_check";
    fs::create_directories(tmp, ec);

    for (const auto& c : cases) {
        // One source feeds two variants, so the file name alone is ambiguous
        // in the output. Name the variant by the define that selects it.
        const std::string label =
            *c.defines ? std::string(c.file) + " [" + c.defines + "]" : std::string(c.file);

        const fs::path src = root / "tools" / c.file;
        if (!fs::exists(src, ec)) {
            check(false, label + ": there is no such source in tools/");
            continue;
        }

        // vulkan1.2 => SPIR-V 1.5, which is what the shipped arrays declare.
        // Targeting a different version changes the OpEntryPoint interface
        // rules and would report a difference that is purely about flags.
        //
        // -S <stage> rather than relying on the extension: a variant compiled
        // to a temp name keeps its stage explicit.
        const std::string stage = fs::path(c.file).extension().string().substr(1);
        const fs::path out = tmp / (label + ".spv");
        const std::string cmd = "\"\"" + glslang.string() + "\" -V " +
                                (std::string(c.defines).find("--target-env") == std::string::npos ? "--target-env vulkan1.2 " : "") +
                                (*c.defines ? std::string(c.defines) + " " : std::string()) +
                                "-S " + stage + " \"" +
                                src.string() + "\" -o \"" + out.string() + "\" >nul 2>&1\"";
        if (std::system(cmd.c_str()) != 0) {
            check(false, label + ": does not compile");
            continue;
        }

        const auto built   = read_spv(out);
        const auto a       = significant(built);
        std::vector<uint32_t> shipped_words(c.shipped, c.shipped + c.shipped_bytes / sizeof(uint32_t));
        const auto b       = significant(shipped_words);

        if (a.empty() || b.empty()) {
            check(false, label + ": could not parse one of the modules");
            continue;
        }
        check(a == b, label + ": compiles to the SPIR-V that ships");
        fs::remove(out, ec);
    }

    fs::remove_all(tmp, ec);

    std::printf("\n%d passed, %d failed", g_pass, g_fail);
    if (g_skip) std::printf(", %d skipped", g_skip);
    std::printf("\n");
    if (g_fail > source_fail)
        std::printf("FAIL shadersource_check — a shader source no longer matches the shipped SPIR-V.\n"
                    "After an edit, run: python tools/regen_spirv.py\n");
    return g_fail ? 1 : 0;
}
