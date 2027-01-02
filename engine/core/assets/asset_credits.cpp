// See asset_credits.h.
#include "asset_credits.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <tuple>
#include <utility>

namespace gws::assets {

namespace fs = std::filesystem;

namespace {

constexpr const char* kHead =
    "# Where the models, pictures and sounds of this project come from: one line for a file, or for\n"
    "# a folder (with / at its end) and all in it.\n"
    "# file or folder | licence | who made it, and where it was found\n";

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// What is written must come back as it was: no end of line and no '|' inside.
std::string one_field(const std::string& s) {
    std::string out = trim(s);
    for (char& c : out) if (c == '\n' || c == '\r' || c == '\t') c = ' '; else if (c == '|') c = '/';
    return out;
}

bool starts_with(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }

std::string utf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

std::string read_all(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream all;
    if (in) all << in.rdbuf();
    return all.str();
}

std::string files_word(size_t n) { return std::to_string(n) + (n == 1 ? " file" : " files"); }

// "a.glb, b.png and 3 more"
std::string some_of(const std::vector<std::string>& files) {
    std::string out;
    const size_t shown = std::min<size_t>(files.size(), 3);
    for (size_t i = 0; i < shown; ++i) out += (i ? ", " : "") + files[i];
    if (files.size() > shown) out += " and " + std::to_string(files.size() - shown) + " more";
    return out;
}

}  // namespace

const std::vector<Licence>& known_licences() {
    static const std::vector<Licence> all = {
        {kOwnWork, "", false, false},
        {"CC0 1.0", "https://creativecommons.org/publicdomain/zero/1.0/", false, false},
        {"CC BY 4.0", "https://creativecommons.org/licenses/by/4.0/", true, false},
        {"CC BY-SA 4.0", "https://creativecommons.org/licenses/by-sa/4.0/", true, false},
        {"CC BY 3.0", "https://creativecommons.org/licenses/by/3.0/", true, false},
        {"CC BY-NC 4.0", "https://creativecommons.org/licenses/by-nc/4.0/", true, true},
        {"CC BY-NC-SA 4.0", "https://creativecommons.org/licenses/by-nc-sa/4.0/", true, true},
        {"SIL Open Font License 1.1", "https://openfontlicense.org/open-font-license-official-text/", true, false},
        {"MIT", "https://opensource.org/license/mit", true, false},
        {"Bought", "", false, false},
    };
    return all;
}

const Licence* known_licence(const std::string& name) {
    const std::string want = lower(trim(name));
    for (const Licence& l : known_licences()) if (lower(l.name) == want) return &l;
    return nullptr;
}

Credits Credits::from_text(const std::string& text) {
    Credits c;
    std::istringstream in(text);
    std::string line;
    const std::string head = kHead;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || head.find(line + "\n") != std::string::npos) continue;
        const size_t one = line.find('|');
        if (line[0] == '#' || one == std::string::npos || one == 0) { c.other_.push_back(line); continue; }
        const size_t two = line.find('|', one + 1);
        Credit k{trim(line.substr(0, one)), trim(line.substr(one + 1, two == std::string::npos ? two : two - one - 1)),
                 two == std::string::npos ? std::string() : trim(line.substr(two + 1))};
        std::replace(k.path.begin(), k.path.end(), '\\', '/');
        c.set(std::move(k));
    }
    return c;
}

std::string Credits::to_text() const {
    std::string out = kHead;
    for (const auto& o : other_) out += o + "\n";
    for (const Credit& c : lines_) out += c.path + " | " + c.licence + " |" + (c.from.empty() ? "" : " " + c.from) + "\n";
    return out;
}

Credits Credits::read(const fs::path& project) { return from_text(read_all(project / kCreditsFile)); }

bool Credits::write(const fs::path& project) const {
    const fs::path file = project / kCreditsFile;
    std::error_code ec;
    const std::string text = to_text();
    std::string was = read_all(file);
    was.erase(std::remove(was.begin(), was.end(), '\r'), was.end());
    if (was == text || (was.empty() && lines_.empty() && other_.empty())) return true;
    fs::create_directories(file.parent_path(), ec);
    // Beside it first: a full disk must not cost what was written before.
    const fs::path next = fs::path(file) += ".new";
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) { out.close(); fs::remove(next, ec); return false; }
    }
    ec.clear();
    fs::rename(next, file, ec);
    if (ec) { std::error_code rm; fs::remove(next, rm); return false; }
    return true;
}

const Credit* Credits::of(const std::string& file) const {
    const std::string want = lower(file);
    const Credit* best = nullptr;
    for (const Credit& c : lines_) {
        const std::string p = lower(c.path);
        if (p == want) return &c;
        if (!p.empty() && p.back() == '/' && starts_with(want, p) && (!best || c.path.size() > best->path.size())) best = &c;
    }
    return best;
}

void Credits::set(Credit c) {
    c.path = one_field(c.path);
    c.licence = one_field(c.licence);
    c.from = one_field(c.from);
    if (c.path.empty()) return;
    const std::string key = lower(c.path);
    const auto at = std::lower_bound(lines_.begin(), lines_.end(), key, [](const Credit& a, const std::string& k) { return lower(a.path) < k; });
    const bool there = at != lines_.end() && lower(at->path) == key;
    if (c.licence.empty() && c.from.empty()) { if (there) lines_.erase(at); }
    else if (there) *at = std::move(c);
    else lines_.insert(at, std::move(c));
}

bool Credits::follow(const std::string& from, const std::string& to, bool folder, bool keep) {
    if (from.empty() || to.empty() || from == to) return false;
    const std::string was = folder ? from + "/" : from, is = folder ? to + "/" : to;
    const Credit* said = of(was);
    const Credit  before = said ? *said : Credit{};
    std::vector<Credit> with;
    for (const Credit& c : lines_)
        if (folder ? starts_with(lower(c.path), lower(was)) : lower(c.path) == lower(was)) with.push_back(c);
    if (!keep) for (const Credit& c : with) set({c.path, "", ""});
    for (const Credit& c : with) set({is + c.path.substr(was.size()), c.licence, c.from});
    // It had its line from a folder above, and another is above it now.
    if (said) {
        const Credit* now = of(is);
        if (!now || std::tie(now->licence, now->from) != std::tie(before.licence, before.from)) set({is, before.licence, before.from});
    }
    return !with.empty() || said;
}

bool Credits::moved(const std::string& from, const std::string& to, bool folder) { return follow(from, to, folder, false); }
bool Credits::copied(const std::string& from, const std::string& to, bool folder) { return follow(from, to, folder, true); }

bool has_a_maker(const std::string& file) {
    static constexpr std::array kinds = {".glb", ".gltf", ".fbx", ".obj", ".usd", ".usda", ".usdc", ".usdz", ".png", ".jpg", ".jpeg", ".tga", ".bmp",
                                         ".hdr", ".exr", ".dds", ".ktx", ".ktx2", ".wav", ".ogg", ".mp3", ".flac", ".ttf", ".otf"};
    const size_t dot = file.find_last_of("./");
    if (dot == std::string::npos || file[dot] != '.') return false;
    const std::string ending = lower(file.substr(dot));
    return std::any_of(kinds.begin(), kinds.end(), [&](const char* k) { return ending == k; });
}

CreditReport credit_report(const Credits& c, const std::vector<std::string>& files) {
    CreditReport r;
    std::map<const Credit*, int> count;
    for (const std::string& f : files) {
        if (!has_a_maker(f)) continue;
        const Credit* k = c.of(f);
        if (!k || k->licence.empty()) { r.nothing_said.push_back(f); if (!k) continue; }
        const Licence* l = known_licence(k->licence);
        if (l && l->name_the_maker && k->from.empty()) r.no_maker.push_back(f);
        if (l && l->not_for_sale) r.not_for_sale.push_back(f);
        if (!l || std::string(l->name) != kOwnWork) ++count[k];
    }
    for (const Credit& k : c.all()) if (const auto at = count.find(&k); at != count.end()) r.used.push_back({k, at->second});
    return r;
}

std::string credits_text(const std::string& title, const CreditReport& r) {
    if (r.used.empty()) return {};
    // One maker, one entry: "who" with every licence and what is theirs under it.
    std::map<std::string, std::vector<const CreditReport::Used*>> by;
    for (const auto& u : r.used) by[u.credit.from].push_back(&u);
    std::string out = title + " uses the work of others. Thank you.\n";
    for (const auto& [from, list] : by) {
        out += "\n" + (from.empty() ? std::string("(maker not named)") : from) + "\n";
        std::map<std::string, std::vector<const CreditReport::Used*>> licences;
        for (const auto* u : list) licences[u->credit.licence].push_back(u);
        for (const auto& [name, under] : licences) {
            const Licence* l = known_licence(name);
            out += "  " + (name.empty() ? std::string("(licence not named)") : name) + (l && *l->url ? ", " + std::string(l->url) : "") + "\n";
            for (const auto* u : under)
                out += "    " + u->credit.path + (u->credit.path.back() == '/' ? " (" + files_word(static_cast<size_t>(u->files)) + ")" : "") + "\n";
        }
    }
    return out;
}

std::vector<std::string> credit_warnings(const CreditReport& r) {
    std::vector<std::string> out;
    const auto say = [&](const std::vector<std::string>& files, const std::string& one, const std::string& many) {
        if (!files.empty()) out.push_back(files_word(files.size()) + " " + (files.size() == 1 ? one : many) + ": " + some_of(files) + ".");
    };
    say(r.nothing_said, "has no note of who made it and under which licence", "have no note of who made them and under which licence");
    say(r.no_maker, "is under a licence that asks for the maker's name, and there is none", "are under a licence that asks for the maker's name, and there is none");
    say(r.not_for_sale, "may not be in a game that is sold or earns money", "may not be in a game that is sold or earns money");
    return out;
}

void credits_follow(const fs::path& project, const fs::path& from, const fs::path& to, bool copy) {
    std::error_code ec;
    const auto rel = [&](const fs::path& p) {
        const fs::path r = p.lexically_normal().lexically_relative(project.lexically_normal());
        const std::string s = utf8(r);
        return s.empty() || s == "." || starts_with(s, "..") ? std::string() : s;
    };
    const std::string a = rel(from), b = rel(to);
    if (a.empty() || b.empty()) return;
    Credits c = Credits::read(project);
    const bool folder = fs::is_directory(to, ec);
    if (copy ? c.copied(a, b, folder) : c.moved(a, b, folder)) c.write(project);
}

}  // namespace gws::assets
