// Where a project's files come from (engine/core/assets/asset_credits.h): the file, whom a line
// counts for, files that move, and what the export makes of it.
//
//   credits_check [<project's folder>]    with one: also prints its credits and what is missing

#include "asset_credits.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

using namespace gws::assets;
namespace fs = std::filesystem;

namespace {

int g_failed = 0, g_done = 0;
void check(const std::string& what, bool ok) {
    ++g_done;
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++g_failed;
}

std::string licence_of(const Credits& c, const std::string& f) { const Credit* k = c.of(f); return k ? k->licence : "-"; }
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

int main(int argc, char** argv) {
    std::printf("credits_check\n");
    Credits c = Credits::from_text("# a note of mine\n"
                                   "assets/models/trees/ | CC0 1.0 | Kenney, https://kenney.nl\n"
                                   "assets/models/trees/oak.glb | CC BY 4.0 | Jane Roe\n"
                                   "assets\\sky\\noon.hdr|CC BY-NC 4.0|\n"
                                   "\n"
                                   "assets/models/hero.glb | Own work |\n");
    check("a file's own line", licence_of(c, "assets/models/hero.glb") == "Own work");
    check("a folder's line counts for what is in it", licence_of(c, "assets/models/trees/pine/a.glb") == "CC0 1.0");
    check("the file's own line comes first", licence_of(c, "assets/models/trees/oak.glb") == "CC BY 4.0");
    check("capitals do not matter", licence_of(c, "Assets/Models/Hero.glb") == "Own work");
    check("a name that begins the same is another", licence_of(c, "assets/models/trees2/a.glb") == "-");
    check("backslashes are read", licence_of(c, "assets/sky/noon.hdr") == "CC BY-NC 4.0");
    const std::string text = c.to_text();
    check("a note stays", has(text, "# a note of mine\n"));
    check("read and written again is the same", Credits::from_text(text).to_text() == text);

    c.set({"assets/a|b.png", "My\nown | licence", " Somebody "});
    check("nothing breaks the line", Credits::from_text(c.to_text()).to_text() == c.to_text() && licence_of(c, "assets/a/b.png") == "My own / licence");
    c.set({"assets/a/b.png", "", ""});
    check("nothing said takes the line away", c.of("assets/a/b.png") == nullptr && c.to_text() == text);

    {   // what moves
        Credits m = c;
        check("a file moves", m.moved("assets/models/hero.glb", "assets/people/hero.glb", false) && licence_of(m, "assets/people/hero.glb") == "Own work" &&
                                  m.of("assets/models/hero.glb") == nullptr);
        m = c;
        check("a folder moves, and its files' own lines", m.moved("assets/models/trees", "assets/plants/trees", true) && licence_of(m, "assets/plants/trees/x.glb") == "CC0 1.0" &&
                                                              licence_of(m, "assets/plants/trees/oak.glb") == "CC BY 4.0" && m.of("assets/models/trees/x.glb") == nullptr);
        m = c;
        check("out of a folder it takes the folder's line along", m.moved("assets/models/trees/pine.glb", "assets/pine.glb", false) &&
                                                                      licence_of(m, "assets/pine.glb") == "CC0 1.0" && licence_of(m, "assets/models/trees/x.glb") == "CC0 1.0");
        m = c;
        m.moved("assets/models/trees/pine.glb", "assets/models/trees/fir.glb", false);
        check("inside the folder no line is added", m.to_text() == text);
        m = c;
        check("a copy has the same, and the first keeps it", m.copied("assets/models/hero.glb", "assets/hero2.glb", false) &&
                                                                 licence_of(m, "assets/hero2.glb") == "Own work" && licence_of(m, "assets/models/hero.glb") == "Own work");
        m = c;
        check("of a file nothing was said about, nothing is", !m.moved("assets/x.png", "assets/y.png", false) && m.to_text() == text);
    }
    {   // what a game gets
        const CreditReport r = credit_report(c, {"assets/models/hero.glb", "assets/models/trees/a.glb", "assets/models/trees/b.glb", "assets/models/trees/oak.glb",
                                                 "assets/sky/noon.hdr", "assets/new.wav", "scenes/a.scene", "assets/scripts/a.py"});
        check("a file nothing is said about is found", r.nothing_said == std::vector<std::string>{"assets/new.wav"});
        check("a licence that asks for a name, without one", r.no_maker == std::vector<std::string>{"assets/sky/noon.hdr"});
        check("a licence that is not for sale", r.not_for_sale == std::vector<std::string>{"assets/sky/noon.hdr"});
        check("own work is not named", r.used.size() == 3);
        const std::string t = credits_text("The Game", r);
        check("the credits name maker, licence and files", has(t, "\nKenney, https://kenney.nl\n  CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/\n    assets/models/trees/ (2 files)\n") &&
                                                               has(t, "\nJane Roe\n  CC BY 4.0, ") && !has(t, "hero"));
        check("three warnings", credit_warnings(r).size() == 3 && has(credit_warnings(r)[0], "1 file has no note") && has(credit_warnings(r)[0], "assets/new.wav"));
        check("nothing of others, no credits", credits_text("G", credit_report(c, {"assets/models/hero.glb"})).empty());
    }
    {   // on the disk
        const fs::path dir = "credits_check_tmp";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir / "assets/new", ec);
        check("a project without one", Credits::read(dir).all().empty() && Credits{}.write(dir) && !fs::exists(dir / kCreditsFile));
        check("it is written", c.write(dir) && Credits::read(dir).to_text() == text);
        const auto before = fs::last_write_time(dir / kCreditsFile, ec);
        check("written again it is left alone", c.write(dir) && fs::last_write_time(dir / kCreditsFile, ec) == before);
        std::ofstream(dir / "assets/new/hero.glb") << "x";
        credits_follow(dir, dir / "assets/models/hero.glb", dir / "assets/new/hero.glb", false);
        check("it follows a file that was moved", licence_of(Credits::read(dir), "assets/new/hero.glb") == "Own work");
        fs::remove_all(dir, ec);
    }
    if (argc > 1) {
        const fs::path dir = argv[1];
        std::vector<std::string> files;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir / "assets", ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) files.push_back(fs::relative(it->path(), dir, ec).generic_string());
        const CreditReport r = credit_report(Credits::read(dir), files);
        std::printf("\n%s\n", credits_text(dir.filename().string(), r).c_str());
        for (const auto& w : credit_warnings(r)) std::printf("warning: %s\n", w.c_str());
    }
    std::printf("credits_check: %d of %d failed\n", g_failed, g_done);
    return g_failed ? 1 : 0;
}
