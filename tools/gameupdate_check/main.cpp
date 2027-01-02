// gameupdate_check: an update holds what changed, and makes exactly the new game out of the old one.
#include "game_update.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
namespace gu = schizo::editor::gupdate;

namespace {
int failures = 0, passed = 0;
void check(const char* what, bool ok) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    ++(ok ? passed : failures);
}
std::string noise(size_t n, uint32_t seed) {
    std::mt19937_64 r(seed);
    std::string s(n, '\0');
    for (size_t i = 0; i < n; i += 8) { const uint64_t v = r(); for (size_t k = 0; k < 8 && i + k < n; ++k) s[i + k] = static_cast<char>(v >> (k * 8)); }
    return s;
}
void put(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
std::string get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream o;
    o << in.rdbuf();
    return o.str();
}
std::map<std::string, std::string> tree(const fs::path& dir) {
    std::map<std::string, std::string> t;
    for (const auto& e : fs::recursive_directory_iterator(dir)) if (e.is_regular_file()) t[e.path().lexically_relative(dir).generic_string()] = get(e.path());
    return t;
}
void duplicate(const fs::path& a, const fs::path& b) { fs::remove_all(b); fs::copy(a, b, fs::copy_options::recursive); }
}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "gws_gameupdate_check";
    fs::remove_all(root);
    const fs::path v1 = root / "v1", v2 = root / "v2", v3 = root / "v3", mine = root / "mine";

    const std::string big = noise(6'000'000, 1), texture = noise(1'000'000, 2), model = noise(900'000, 3);
    put(v1 / "Game One.exe", big);
    put(v1 / "game.ini", "version = 1.0\n");
    put(v1 / "project/assets/rock.png", texture);
    put(v1 / "project/assets/rock.glb", model);
    put(v1 / "project/assets/gone.txt", "not needed any more");
    put(v1 / "project/empty", "");
    duplicate(v1, v2);
    put(v2 / "Game One.exe", big.substr(0, 2'000'000) + "version 1.1 is a little longer" + big.substr(2'000'000));
    put(v2 / "game.ini", "version = 1.1\n");
    put(v2 / "project/assets/rock.png", noise(1'000'000, 4));               // the changed texture
    fs::create_directories(v2 / "project/assets/m");
    fs::rename(v2 / "project/assets/rock.glb", v2 / "project/assets/m/rock.glb");
    fs::remove(v2 / "project/assets/gone.txt");
    put(v2 / "project/new \xC3\xBC.txt", "new, with a name that is not plain English");
    duplicate(v2, v3);
    put(v3 / "game.ini", "version = 1.2\n");

    std::printf("the list of a version\n");
    std::string error;
    gu::Contents c1, c2, c3, back;
    check("the files are read", gu::read_contents(v1, "Game One", "1.0", c1, error) && gu::read_contents(v2, "Game One", "1.1", c2, error) &&
                                    gu::read_contents(v3, "Game One", "1.2", c3, error));
    check("all of them, in order", c1.files.size() == 6 && c1.files.front().path == "Game One.exe");
    const std::string text = gu::contents_to_text(c1);
    check("written and read, it is the same", gu::contents_from_text(text, back) && gu::contents_to_text(back) == text && back.version == "1.0");
    check("a list that was cut off is not one", !gu::contents_from_text(text.substr(0, text.size() / 2), back));
    put(root / "out/Game One-1.0.files", text);
    put(root / "out/Game One-1.1.files", gu::contents_to_text(c2));
    put(root / "out/Other-9.files", text);
    fs::last_write_time(root / "out/Game One-1.0.files", fs::last_write_time(root / "out/Game One-1.1.files") - std::chrono::hours(1));
    check("the version before this one is found", gu::list_before(root / "out", "Game One", "1.1").filename() == "Game One-1.0.files" &&
                                                      gu::list_before(root / "out", "Game One", "1.2").filename() == "Game One-1.1.files");

    std::printf("the update\n");
    gu::Made m12, m23;
    const fs::path u12 = root / "a.update", u23 = root / "b.update";
    check("it is made", gu::make(c1, c2, v2, u12, m12, error) && gu::make(c2, c3, v3, u23, m23, error));
    std::printf("    %d changed, %d new, %d gone, %llu bytes\n", m12.changed, m12.added, m12.removed, static_cast<unsigned long long>(m12.bytes));
    check("it says what is different", m12.changed == 3 && m12.added == 2 && m12.removed == 2);
    check("about as large as the changed texture", m12.bytes > 1'000'000 && m12.bytes < 1'000'000 + 300'000);
    check("one changed line makes a few hundred bytes", m23.bytes < 1000);
    gu::About about;
    check("it says who it is for", gu::read_about(u12, about) && about.title == "Game One" && about.from == "1.0" && about.to == "1.1");

    std::printf("putting it in\n");
    duplicate(v1, mine);
    gu::Applied a = gu::apply_waiting(mine, "Game One", "1.0");
    check("without one, nothing happens", a.count == 0 && a.problem.empty() && tree(mine) == tree(v1));
    fs::copy_file(u23, mine / "b.update");
    fs::copy_file(u12, mine / "a.update");
    a = gu::apply_waiting(mine, "Game One", "1.0");
    check("two at once, one after the other", a.count == 2 && a.version == "1.2" && a.problem.empty());
    check("it is the new game, byte for byte, and nothing else", tree(mine) == tree(v3));

    std::printf("what does not fit changes nothing\n");
    duplicate(v1, mine);
    fs::copy_file(u23, mine / "b.update");
    a = gu::apply_waiting(mine, "Game One", "1.0");
    check("one for another version is said", a.count == 0 && a.problem.find("1.1") != std::string::npos);
    check("... and only once", gu::apply_waiting(mine, "Game One", "1.0").problem.empty());
    duplicate(v1, mine);
    put(mine / "Game One.exe", noise(6'000'000, 9));
    auto was = tree(mine);
    fs::copy_file(u12, mine / "a.update");
    a = gu::apply_waiting(mine, "Game One", "1.0");
    fs::remove(mine / "a.update");
    check("a copy somebody has changed", a.count == 0 && !a.problem.empty() && tree(mine) == was);
    duplicate(v1, mine);
    std::string hurt = get(u12);
    hurt[hurt.size() - 1000] ^= 1;
    put(mine / "a.update", hurt);
    a = gu::apply_waiting(mine, "Game One", "1.0");
    fs::remove(mine / "a.update");
    check("a damaged update", a.count == 0 && a.problem.find("damaged") != std::string::npos && tree(mine) == tree(v1));
    duplicate(v2, mine);
    fs::copy_file(u12, mine / "a.update");
    a = gu::apply_waiting(mine, "Game One", "1.1");
    check("one that is in already goes away quietly", a.count == 0 && a.problem.empty() && tree(mine) == tree(v2));

    std::printf("interrupted\n");
    duplicate(v1, mine);
    put(mine / ".update/new/0", get(v2 / "game.ini"));
    put(mine / ".update/new/1", "second");
    fs::remove(mine / "project/assets/rock.png");                          // moved aside, and then the power went
    put(mine / ".update/ready", "put 0 game.ini\nput 1 project/assets/rock.png\nremove project/assets/gone.txt\nend\n");
    a = gu::apply_waiting(mine, "Game One", "1.0");
    check("the next start finishes it", a.count == 1 && a.problem.empty() && get(mine / "game.ini") == "version = 1.1\n" &&
                                            get(mine / "project/assets/rock.png") == "second" && !fs::exists(mine / "project/assets/gone.txt"));
    a = gu::apply_waiting(mine, "Game One", "1.1");
    check("and the one after that tidies up", a.count == 0 && !fs::exists(mine / ".update"));

    fs::remove_all(root);
    std::printf("%d passed, %d failed\n", passed, failures);
    return failures ? 1 : 0;
}
