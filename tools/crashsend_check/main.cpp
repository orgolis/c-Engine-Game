// crashsend_check: a player's crash report names nobody, is asked about once, and goes out as the address wants it.
#include "crash_send.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace cs = schizo::editor::crash_send;

namespace {
int failures = 0, passed = 0;
void check(const char* what, bool ok) {
    std::printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    ++(ok ? passed : failures);
}
void put(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "gws_crashsend_check", state = dir / "state" / "reports.txt";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string ours = "C:/Games/Five Crystals/project/project.schizo";

    std::printf("which report\n");
    check("none there", cs::waiting(dir, ours, state).empty());
    put(dir / "crash_report_20270101_100000_1.txt", "=== editor crash report ===\r\nproject: " + ours + "\r\n");
    put(dir / "crash_report_20270101_110000_1.txt", "=== editor crash report ===\nproject: " + ours + "\n");
    put(dir / "crash_report_20270101_120000_1.txt", "=== editor crash report ===\nproject: C:/Games/Another/project/project.schizo\n");
    put(dir / "hang_report_20270101_130000_1.txt", "project: " + ours + "\n");
    const fs::path newest = cs::waiting(dir, ours, state);
    check("the newest of this game", newest.filename() == "crash_report_20270101_110000_1.txt");
    cs::asked(state, newest, false);
    check("asked once, not again, and not about older ones", cs::waiting(dir, ours, state).empty());
    put(dir / "crash_report_20270102_090000_1.txt", "project: " + ours + "\n");
    check("a new one is asked about", cs::waiting(dir, ours, state).filename() == "crash_report_20270102_090000_1.txt");
    cs::asked(state, dir / "crash_report_20270102_090000_1.txt", true);
    put(dir / "crash_report_20270103_090000_1.txt", "project: " + ours + "\n");
    check("never again means never", cs::waiting(dir, ours, state).empty());

    std::printf("what is in it\n");
    const cs::Owner owner{"C:\\Users\\Mia Muster", "mia", "MIA-PC"};
    const std::string raw = "project: C:\\Users\\Mia Muster\\Games\\x\nlog: c:/users/mia muster/Games/y.png\nuser Mia on mia-pc\nThe miami level, 3 enemies\n";
    const std::string text = cs::text_to_send(raw, "Five Crystals", "1.1", "I opened\nthe door", owner);
    std::printf("%s", text.c_str());
    check("the game and the player's words", has(text, "game:    Five Crystals 1.1\n") && has(text, "player:  I opened the door\n"));
    check("no home folder, no user, no computer", !has(text, "Muster") && !has(text, "muster") && !has(text, "Mia ") && !has(text, "mia-pc"));
    check("what only looks like the name stays", has(text, "The miami level, 3 enemies"));
    check("the rest is as it was", has(text, "<home>\\Games\\x") && has(text, "<home>/Games/y.png"));

    std::printf("where to\n");
    check("https, and the own network", cs::usable_address("https://example.org/reports") && cs::usable_address("http://192.168.1.20:7780/") &&
                                            cs::usable_address("http://localhost:7780") && cs::usable_address("http://172.20.0.1/"));
    check("not without encryption over the internet, not anything else", !cs::usable_address("http://example.org/reports") && !cs::usable_address("file:///c:/x") &&
                                                                             !cs::usable_address("http://172.99.0.1/") && !cs::usable_address("https://a b.org/") && !cs::usable_address(""));
    const std::string plain = cs::request("https://example.org/reports", "C:/t/crash_report.txt", "Five \"C\"", "1.1");
    check("a plain address gets the text as it is", has(plain, "data-binary = \"@C:/t/crash_report.txt\"") && has(plain, "text/plain") && !has(plain, "form"));
    const std::string discord = cs::request("https://discord.com/api/webhooks/1/abc", "C:/t/crash_report.txt", "Five \"C\"", "1.1");
    check("a Discord webhook gets a file and a line", has(discord, "file=@C:/t/crash_report.txt") && has(discord, "content=Crash report: Five \\\"C\\\" 1.1") && !has(discord, "data-binary"));

    fs::remove_all(dir);
    std::printf("%d passed, %d failed\n", passed, failures);
    return failures ? 1 : 0;
}
