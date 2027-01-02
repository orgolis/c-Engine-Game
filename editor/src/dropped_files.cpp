// Files dropped on the editor's window from outside. See dropped_files.h.

#include "dropped_files.h"

#include "asset_drop.h"        // which files belong in a project
#include "asset_path_util.h"   // utf8_path
#include "jobs/task_runner.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace schizo::editor {

namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

// The file's path from the project's folder; empty when it is somewhere else.
std::string path_in_project(const fs::path& file) {
    std::error_code ec;
    const fs::path rel = fs::relative(fs::weakly_canonical(file, ec), fs::weakly_canonical(fs::current_path(ec), ec), ec);
    const std::string s = utf8(rel);
    return ec || s.empty() || rel.is_absolute() || s.rfind("..", 0) == 0 ? std::string() : s;
}

// In pieces rather than fs::copy_file, so the task can report progress and be
// cancelled: a file can be hundreds of MB, and copying it on the editor's thread
// froze the editor for the whole transfer with no way out.
void copy_in_pieces(const fs::path& from, const fs::path& to, gws::tasks::TaskContext& ctx) {
    std::error_code ec;
    const auto total = fs::file_size(from, ec);
    ctx.set_progress(!ec && total ? 0.0f : -1.0f, "copying");

    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) throw std::runtime_error("could not open source or destination");

    std::vector<char> buf(1 << 20);
    uintmax_t copied = 0;
    while (in) {
        if (ctx.cancelled()) {
            out.close();
            std::error_code rm;
            fs::remove(to, rm);   // never leave a partial asset behind
            return;
        }
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto got = in.gcount();
        if (got <= 0) break;
        out.write(buf.data(), got);
        if (!out) throw std::runtime_error("write failed (disk full?)");
        copied += static_cast<uintmax_t>(got);
        if (!ec && total) ctx.set_progress(static_cast<float>(copied) / static_cast<float>(total));
    }
}

} // namespace

void copy_dropped_files(std::vector<std::string>& files, gws::tasks::TaskRunner& tasks,
                        std::function<void(const std::string& file)> on_copied) {
    if (files.empty()) return;
    const std::vector<std::string> dropped = std::exchange(files, {});
    const fs::path folder = "assets/models";
    std::error_code ec;
    fs::create_directories(folder, ec);

    for (const std::string& src : dropped) {
        const fs::path from = utf8_path(src);
        const std::string name = utf8(from.filename());
        if (!assetdrop::belongs_in_project(src)) {
            spdlog::warn("[Drop] Skipping unsupported file: {}", src);
            continue;
        }
        // Copied onto itself it would be emptied by being opened for writing.
        if (const std::string here = path_in_project(from); !here.empty()) {
            spdlog::info("[Drop] {} is in the project already", here);
            continue;
        }
        const fs::path to = folder / from.filename();
        tasks.submit("Import " + name,
            [from, to](gws::tasks::TaskContext& ctx) { copy_in_pieces(from, to, ctx); },
            [src, dst = utf8(to), on_copied](const gws::tasks::TaskInfo& info) {
                // Runs on the editor thread.
                using S = gws::tasks::TaskState;
                if (info.state == S::Succeeded) {
                    spdlog::info("[Drop] Imported {} -> {}", src, dst);
                    if (on_copied) on_copied(dst);
                } else if (info.state == S::Cancelled) {
                    spdlog::info("[Drop] Import cancelled: {}", src);
                } else {
                    spdlog::error("[Drop] Failed to import {} -> {}: {}", src, dst, info.error);
                }
            });
    }
}

} // namespace schizo::editor
