// Finished work that several computers have together (engine/core/assets/shared_store.h): what one
// has made the next one finds, a damaged file counts for nothing, and a place that is not there
// holds nobody up.
//
//   sharedstore_check [<http address that takes PUT>]    with one: the same over the web

#include "kept_files.h"
#include "shared_store.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

using namespace gws::assets;
namespace fs = std::filesystem;

namespace {

int g_failed = 0, g_done = 0;
void check(bool ok, const std::string& what) {
    ++g_done;
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++g_failed;
}

ContentHash key_of(const std::string& s) { ContentHash h; h.add(s.data(), s.size()); return h; }
std::vector<unsigned char> bytes_of(size_t n, unsigned seed) {
    std::vector<unsigned char> b(n);
    for (size_t i = 0; i < n; ++i) b[i] = static_cast<unsigned char>((i * 2654435761u + seed) >> 13);
    return b;
}
// A computer: a folder of its own, and the place they share.
struct Computer {
    SharedStore store;
    KeptFiles   files{"GWSTEST1", ".test", "test"};
    explicit Computer(const fs::path& own, const std::string& place, bool give = true) {
        store.use(place, give);
        if (!own.empty()) files.use(own);
        files.share(&store);
    }
};
size_t count_files(const fs::path& dir) {
    std::error_code ec;
    return static_cast<size_t>(std::distance(fs::directory_iterator(dir, ec), fs::directory_iterator{}));
}

void share(const fs::path& dir, const std::string& place, const char* how) {
    const auto big = bytes_of(3'000'000, 1), small = bytes_of(10, 2);
    std::printf("%s\n", how);
    // (never destroyed: each has a thread that writes)
    auto& a = *new Computer(dir / "a", place);
    check(a.files.load(key_of("big"), 1).empty() && a.store.counts().missing == 1, "nothing is there at first");
    a.files.save(key_of("big"), 1, big);
    a.files.save(key_of("small"), 1, small);
    a.store.finish();
    check(a.store.counts().given == 2, "what is made is given");
    auto& b = *new Computer(dir / "b", place);
    check(b.files.load(key_of("big"), 1) == big && b.files.load(key_of("small"), 1) == small, "another computer finds it");
    check(b.files.counts().from_others == 2 && b.store.counts().found == 2, "and it is counted");
    check(b.files.load(key_of("big"), 1) == big && b.store.counts().found == 2, "the second time it has its own");
    check(b.files.load(key_of("big"), 2).empty(), "another version is another thing");
    auto& c = *new Computer({}, place, false);
    check(c.files.on() && c.files.load(key_of("big"), 1) == big, "without a folder of its own as well");
    c.files.save(key_of("only mine"), 1, small);
    c.store.finish();
    check(c.store.counts().given == 0 && a.files.load(key_of("only mine"), 1).empty(), "one that only takes gives nothing");
}

}  // namespace

int main(int argc, char** argv) {
    std::printf("sharedstore_check\n");
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "gws_sharedstore_check";
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "shared", ec);
    share(dir, (dir / "shared").generic_string() + "/", "a folder");
    check(count_files(dir / "shared") == 2, "two whole files are in the folder, and no half ones");

    // Damaged on the way: not taken, and nobody's own file is spoilt by it.
    for (const auto& f : fs::directory_iterator(dir / "shared")) {
        std::fstream s(f.path(), std::ios::binary | std::ios::in | std::ios::out);
        s.seekp(60);
        s.put('\x7f');
    }
    auto& d = *new Computer(dir / "d", (dir / "shared").generic_string());
    check(d.files.load(key_of("big"), 1).empty() && d.files.counts().refused == 1 && !fs::exists(dir / "d"), "a damaged one is refused and not kept");

    std::printf("places that are not there\n");
    auto& gone = *new Computer(dir / "e", (dir / "no such folder").generic_string());
    check(gone.files.load(key_of("big"), 1).empty() && !gone.store.on() && !gone.store.trouble().empty(), "a folder that is not there is asked once");
    gone.files.save(key_of("big"), 1, bytes_of(100, 3));
    check(!gone.files.load(key_of("big"), 1).empty(), "and the own folder works on");
    auto& silent = *new Computer(dir / "f", "http://127.0.0.1:1/cache");
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 50; ++i) silent.files.load(key_of(std::to_string(i)), 1);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    check(!silent.store.on() && took < 12.0, "an address without an answer is asked once (" + std::to_string(took) + " s for 50 files)");
    silent.store.use((dir / "shared").generic_string());
    check(silent.store.on() && silent.store.trouble().empty(), "another place is asked again");

    if (argc > 1) share(dir / "web", argv[1], "the web");
    fs::remove_all(dir, ec);
    std::printf("sharedstore_check: %d of %d failed\n", g_failed, g_done);
    return g_failed ? 1 : 0;
}
