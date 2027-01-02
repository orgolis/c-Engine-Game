// Updates of an exported game: the list of its pieces, the difference, and putting it in. See game_update.h.
#include "game_update.h"

#include "compression/compression.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace schizo::editor::gupdate {
namespace fs = std::filesystem;
namespace {

constexpr uint32_t kSmallest = 16 * 1024, kLargest = 256 * 1024;
constexpr uint64_t kCut      = 0xffffull << 20;     // the bits that are all zero where a piece ends: one in 64 K
constexpr size_t   kBlock    = 4 * 1024 * 1024;             // new bytes packed together, and old ones checked together
constexpr const char* kListMagic   = "GWS game files 1";
constexpr const char* kUpdateMagic = "GWS game update 1";

std::string said(const std::string& en, const std::string& de) { return in_german() ? de : en; }

uint64_t rotated(uint64_t x, int by) { return (x << by) | (x >> (64 - by)); }
uint64_t mixed(uint64_t k) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ull;
    return k ^ (k >> 33);
}

/// A number for each byte value, the same on every computer.
const std::array<uint64_t, 256>& gear() {
    static const std::array<uint64_t, 256> t = [] {
        std::array<uint64_t, 256> g{};
        uint64_t x = 0x9e3779b97f4a7c15ull;
        for (auto& v : g) { x += 0x9e3779b97f4a7c15ull; v = mixed(x); }
        return g;
    }();
    return t;
}
/// How long the piece is that begins at `p`.
uint32_t piece_length(const uint8_t* p, size_t left) {
    if (left <= kSmallest) return static_cast<uint32_t>(left);
    const size_t end = std::min<size_t>(left, kLargest);
    const auto&  g   = gear();
    uint64_t     h   = 0;
    for (size_t i = kSmallest - 64; i < end; ++i) {
        h = (h << 1) + g[p[i]];
        if (i >= kSmallest && (h & kCut) == 0) return static_cast<uint32_t>(i + 1);
    }
    return static_cast<uint32_t>(end);
}

std::string hex(const Hash& h) {
    char t[40];
    std::snprintf(t, sizeof t, "%016llx%016llx", static_cast<unsigned long long>(h.a), static_cast<unsigned long long>(h.b));
    return t;
}
template <class T> bool number(std::string_view s, T& out, int base = 10) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return !s.empty() && r.ec == std::errc{} && r.ptr == s.data() + s.size();
}
bool from_hex(std::string_view s, Hash& h) { return s.size() == 32 && number(s.substr(0, 16), h.a, 16) && number(s.substr(16), h.b, 16); }
/// The next word of a line; the last one asked for takes the rest (a path has spaces).
std::string_view word(std::string_view& line) {
    const size_t at = line.find(' ');
    const std::string_view w = line.substr(0, at);
    line = at == std::string_view::npos ? std::string_view{} : line.substr(at + 1);
    return w;
}
bool next_line(std::string_view& text, std::string_view& line) {
    if (text.empty()) return false;
    const size_t at = text.find('\n');
    line = text.substr(0, at);
    text = at == std::string_view::npos ? std::string_view{} : text.substr(at + 1);
    return true;
}
std::string one_line(std::string s) {
    for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
    return s;
}

fs::path    path_of(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string text_of(const fs::path& p) { const std::u8string s = p.generic_u8string(); return {s.begin(), s.end()}; }
/// A path from an .update must stay inside the game's folder.
bool stays_inside(const std::string& rel) {
    const fs::path p = path_of(rel);
    if (rel.empty() || rel.find(':') != std::string::npos || p.is_absolute() || p.has_root_path()) return false;
    for (const fs::path& part : p) if (part == "..") return false;
    return true;
}

/// Reads a file piece by piece: each(bytes, size) false ends it.
template <class F> bool each_piece(const fs::path& file, F&& each) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> room(kBlock + kLargest);
    size_t have = 0;
    for (bool more = true;;) {
        while (more && have < room.size()) {
            in.read(reinterpret_cast<char*>(room.data() + have), static_cast<std::streamsize>(room.size() - have));
            have += static_cast<size_t>(in.gcount());
            if (in.bad()) return false;
            if (in.eof() || in.gcount() == 0) more = false;
        }
        size_t at = 0;
        while (at < have && (!more || have - at >= kLargest)) {
            const uint32_t n = piece_length(room.data() + at, have - at);
            if (!each(room.data() + at, n)) return false;
            at += n;
        }
        std::memmove(room.data(), room.data() + at, have - at);
        have -= at;
        if (!more) return true;
    }
}

struct HashOf { size_t operator()(const Hash& h) const { return static_cast<size_t>(h.a); } };

/// Where part of a new file comes from.
struct Part {
    bool     old = false;
    uint32_t source = 0;       // old: which of the sources
    uint64_t offset = 0;       // old: where in it
    uint64_t size = 0;
    uint64_t stored = 0;       // new: its bytes in the .update (as `size`: not packed)
    Hash     hash;
};
struct Built {
    std::string       path;
    uint64_t          size = 0;
    std::vector<Part> parts;
};
struct Recipe {
    About                    about;
    std::vector<std::string> sources, removed;
    std::vector<Built>       files;
    uint64_t                 data_at = 0;      // where the new bytes begin
};

std::string recipe_text(const Recipe& r) {
    std::ostringstream o;
    o << "title " << one_line(r.about.title) << "\nfrom " << one_line(r.about.from) << "\nto " << one_line(r.about.to) << "\n";
    for (const auto& s : r.sources) o << "source " << s << "\n";
    for (const auto& p : r.removed) o << "remove " << p << "\n";
    for (const Built& f : r.files) {
        o << "file " << f.size << " " << f.path << "\n";
        for (const Part& p : f.parts) {
            if (p.old) o << "o " << p.source << " " << p.offset << " " << p.size << " " << hex(p.hash) << "\n";
            else       o << "n " << p.size << " " << p.stored << " " << hex(p.hash) << "\n";
        }
    }
    return o.str();
}
bool recipe_from(std::string_view text, Recipe& r) {
    std::string_view line;
    while (next_line(text, line)) {
        const std::string_view what = word(line);
        if (what == "title") r.about.title = line;
        else if (what == "from") r.about.from = line;
        else if (what == "to") r.about.to = line;
        else if (what == "source") r.sources.emplace_back(line);
        else if (what == "remove") r.removed.emplace_back(line);
        else if (what == "file") {
            Built f;
            if (!number(word(line), f.size)) return false;
            f.path = line;
            r.files.push_back(std::move(f));
        } else if ((what == "o" || what == "n") && !r.files.empty()) {
            Part p;
            p.old = what == "o";
            const bool ok = p.old ? number(word(line), p.source) && number(word(line), p.offset) && number(word(line), p.size) && p.source < r.sources.size()
                                  : number(word(line), p.size) && number(word(line), p.stored);
            if (!ok || p.size > kBlock || p.stored > kBlock || !from_hex(line, p.hash)) return false;
            r.files.back().parts.push_back(p);
        } else return false;
    }
    for (const auto& s : r.sources) if (!stays_inside(s)) return false;
    for (const auto& s : r.removed) if (!stays_inside(s)) return false;
    for (const auto& f : r.files) {
        uint64_t sum = 0;
        for (const Part& p : f.parts) sum += p.size;
        if (sum != f.size || !stays_inside(f.path)) return false;
    }
    return !r.about.from.empty() && !r.about.to.empty();
}
/// The head of an .update: the magic line, the sizes of the recipe (packed, unpacked), the recipe.
bool read_recipe(std::ifstream& in, Recipe& r) {
    std::string magic, sizes;
    if (!std::getline(in, magic) || magic != kUpdateMagic || !std::getline(in, sizes)) return false;
    std::string_view line = sizes;
    uint64_t packed = 0, size = 0;
    if (!number(word(line), packed) || !number(line, size) || packed > (1u << 30) || size > (1u << 30)) return false;
    std::vector<uint8_t> bytes(packed), text(size);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(packed))) return false;
    if (!gws::compress::decompress(gws::compress::Codec::Zstd, bytes.data(), bytes.size(), text.data(), text.size())) return false;
    if (!recipe_from({reinterpret_cast<const char*>(text.data()), text.size()}, r)) return false;
    r.data_at = magic.size() + 1 + sizes.size() + 1 + packed;
    return true;
}

bool write_file(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    return static_cast<bool>(out);
}
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream o;
    o << in.rdbuf();
    return o.str();
}

/// Exchanges the files as `<stage>/ready` says. A file of a running program cannot be written
/// over, but moved aside. Each step is done or not done, so it can go on after an interruption.
bool exchange(const fs::path& game, std::string& error) {
    // Linux starts only what may be started: those of the file it replaces, and a new program gets them.
    const auto rights_of = [](const fs::path& old, const fs::path& fresh) {
        std::error_code none;
        if (fs::exists(old, none)) return fs::status(old, none).permissions();
        char begin[4] = {};
        std::ifstream(fresh, std::ios::binary).read(begin, 4);
        const auto own = fs::status(fresh, none).permissions();
        return std::string_view(begin, 4) == "\x7f" "ELF" ? own | fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec : own;
    };
    const fs::path stage = game / kStageFolder;
    const std::string ready = read_file(stage / "ready");
    std::error_code ec;
    fs::create_directories(stage / "old", ec);
    std::string_view text = ready, line;
    bool whole = false;
    std::string used;
    for (int n = 0; next_line(text, line); ++n) {
        const std::string_view what = word(line);
        if (what == "end") { whole = true; break; }
        if (what == "used") { used = line; continue; }
        const bool put = what == "put";
        const std::string index(put ? word(line) : std::string_view{});
        const std::string rel(line);
        const fs::path to = game / path_of(rel), aside = stage / "old" / std::to_string(n), from = stage / "new" / index;
        if (put && !fs::exists(from, ec)) continue;                          // done before
        if (put) fs::permissions(from, rights_of(to, from), ec);
        if (fs::exists(to, ec)) {
            fs::remove(aside, ec);
            fs::rename(to, aside, ec);
            if (ec) { error = rel + ": " + ec.message(); return false; }
        }
        if (!put) continue;
        fs::create_directories(to.parent_path(), ec);
        fs::rename(from, to, ec);
        if (ec) { error = rel + ": " + ec.message(); return false; }
    }
    if (!whole) { error = "the list of the update is not complete"; return false; }
    if (!used.empty()) fs::remove(game / path_of(used), ec);
    fs::remove(stage / "ready", ec);
    return true;
}

/// Builds the new files in `<stage>/new`, each checked.
bool build(const fs::path& game, const fs::path& update, const Recipe& r, std::ifstream& in, std::string& error, const Progress& progress) {
    const fs::path stage = game / kStageFolder;
    std::error_code ec;
    fs::remove_all(stage, ec);
    fs::create_directories(stage / "new", ec);
    if (!write_file(stage / "here", "An update is being put in.\n")) {
        error = said("The update cannot be written into " + text_of(game) + ". Start the game once as administrator, or move its folder to a place of your own.",
                     "Das Update kann nicht nach " + text_of(game) + " geschrieben werden. Starte das Spiel einmal als Administrator, oder verschiebe seinen Ordner.");
        return false;
    }
    uint64_t all = 0, done = 0;
    for (const Built& f : r.files) all += f.size;
    if (const auto room = fs::space(game, ec); !ec && room.available < all + (64u << 20)) {
        const std::string mb = std::to_string((all >> 20) + 64) + " MB";
        error = said("There is not enough room on the disk for the update: it needs " + mb + ".", "Auf der Festplatte ist nicht genug Platz für das Update: Es braucht " + mb + ".");
        return false;
    }
    const std::string not_ours = said("This copy of the game is not as it was delivered, so the update does not fit. Get the complete game instead.",
                                      "Diese Kopie des Spiels wurde verändert, deshalb passt das Update nicht. Lade stattdessen das ganze Spiel.");
    in.seekg(static_cast<std::streamoff>(r.data_at));
    std::map<uint32_t, std::ifstream> open;
    std::vector<uint8_t> packed, bytes;
    for (size_t i = 0; i < r.files.size(); ++i) {
        const Built& f = r.files[i];
        std::ofstream out(stage / "new" / std::to_string(i), std::ios::binary | std::ios::trunc);
        for (const Part& p : f.parts) {
            bytes.resize(static_cast<size_t>(p.size));
            if (p.old) {
                auto at = open.find(p.source);
                if (at == open.end()) {
                    if (open.size() > 60) open.clear();
                    at = open.emplace(p.source, std::ifstream(game / path_of(r.sources[p.source]), std::ios::binary)).first;
                }
                at->second.clear();
                at->second.seekg(static_cast<std::streamoff>(p.offset));
                if (!at->second.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
                    hash_of(bytes.data(), bytes.size()) != p.hash) { error = not_ours; return false; }
            } else {
                packed.resize(static_cast<size_t>(p.stored));
                bool ok = static_cast<bool>(in.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(packed.size())));
                if (ok && p.stored == p.size) bytes = packed;
                else ok = ok && gws::compress::decompress(gws::compress::Codec::Zstd, packed.data(), packed.size(), bytes.data(), bytes.size());
                if (!ok || hash_of(bytes.data(), bytes.size()) != p.hash) {
                    error = said("The update " + text_of(update.filename()) + " is damaged. Download it again.",
                                 "Das Update " + text_of(update.filename()) + " ist beschädigt. Lade es noch einmal herunter.");
                    return false;
                }
            }
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            done += p.size;
            if (progress) progress(static_cast<float>(done) / static_cast<float>(std::max<uint64_t>(1, all)), said("Updating to " + r.about.to, "Update auf " + r.about.to));
        }
        out.close();
        if (!out) { error = "The update cannot be written into " + text_of(stage) + "."; return false; }
    }
    return true;
}

}  // namespace

// MurmurHash3's 128-bit form for 64-bit machines (Austin Appleby, public domain): fast, and enough
// to tell pieces apart. It is no protection against somebody who makes a false update on purpose.
Hash hash_of(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    constexpr uint64_t c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
    uint64_t a = 0, b = 0;
    auto take = [&](uint64_t k1, uint64_t k2) {
        a ^= rotated(k1 * c1, 31) * c2;
        a = (rotated(a, 27) + b) * 5 + 0x52dce729;
        b ^= rotated(k2 * c2, 33) * c1;
        b = (rotated(b, 31) + a) * 5 + 0x38495ab5;
    };
    size_t at = 0;
    for (; at + 16 <= size; at += 16) {
        uint64_t k[2];
        std::memcpy(k, p + at, 16);
        take(k[0], k[1]);
    }
    if (at < size) {
        uint64_t k[2] = {0, 0};
        std::memcpy(k, p + at, size - at);
        a ^= rotated(k[0] * c1, 31) * c2;
        b ^= rotated(k[1] * c2, 33) * c1;
    }
    a ^= size; b ^= size;
    a += b; b += a;
    a = mixed(a); b = mixed(b);
    a += b; b += a;
    return {a, b};
}

bool read_contents(const fs::path& game_dir, const std::string& title, const std::string& version, Contents& out, std::string& error,
                   const Progress& progress) {
    out = {};
    out.title = one_line(title);
    out.version = one_line(version);
    std::error_code ec;
    uint64_t all = 0;
    for (fs::recursive_directory_iterator it(game_dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() == kStageFolder) { it.disable_recursion_pending(); continue; }
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        File f;
        f.path = text_of(it->path().lexically_relative(game_dir));
        f.size = it->file_size(fec);
        all += f.size;
        out.files.push_back(std::move(f));
    }
    if (ec) { error = text_of(game_dir) + ": " + ec.message(); return false; }
    std::sort(out.files.begin(), out.files.end(), [](const File& a, const File& b) { return a.path < b.path; });

    std::atomic<size_t>   next{0};
    std::atomic<uint64_t> done{0};
    std::atomic<int>      bad{-1};
    auto work = [&](bool tells) {
        for (size_t i; (i = next.fetch_add(1)) < out.files.size() && bad < 0;) {
            File& f = out.files[i];
            f.size = 0;
            if (!each_piece(game_dir / path_of(f.path), [&](const uint8_t* p, uint32_t n) {
                    f.pieces.push_back({hash_of(p, n), n});
                    f.size += n;
                    done += n;
                    if (tells && progress) progress(static_cast<float>(done) / static_cast<float>(std::max<uint64_t>(1, all)), "Listing the files");
                    return true;
                })) bad = static_cast<int>(i);
        }
    };
    std::vector<std::thread> others;
    for (unsigned n = std::min(4u, std::max(1u, std::thread::hardware_concurrency())); n > 1; --n) others.emplace_back(work, false);
    work(true);
    for (auto& t : others) t.join();
    if (bad >= 0) { error = "Cannot read " + out.files[static_cast<size_t>(bad.load())].path; return false; }
    return true;
}

std::string contents_to_text(const Contents& c) {
    std::string o = std::string(kListMagic) + "\ntitle " + c.title + "\nversion " + c.version + "\n";
    for (const File& f : c.files) {
        o += "file " + std::to_string(f.size) + " " + f.path + "\n";
        for (const Piece& p : f.pieces) o += "p " + std::to_string(p.size) + " " + hex(p.hash) + "\n";
    }
    return o + "end\n";
}
bool contents_from_text(const std::string& text, Contents& out) {
    out = {};
    std::string_view rest = text, line;
    if (!next_line(rest, line) || line != kListMagic) return false;
    while (next_line(rest, line)) {
        const std::string_view what = word(line);
        if (what == "end") return !out.version.empty();
        if (what == "title") out.title = line;
        else if (what == "version") out.version = line;
        else if (what == "file") {
            File f;
            if (!number(word(line), f.size)) return false;
            f.path = line;
            out.files.push_back(std::move(f));
        } else if (what == "p" && !out.files.empty()) {
            Piece p;
            if (!number(word(line), p.size) || !from_hex(line, p.hash)) return false;
            out.files.back().pieces.push_back(p);
        } else return false;
    }
    return false;       // no end: it was cut off
}

fs::path list_before(const fs::path& dir, const std::string& game_name, const std::string& version) {
    fs::path best;
    fs::file_time_type best_time{};
    std::error_code ec;
    const std::string begin = game_name + "-", own = begin + version + kListEnding;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = text_of(it->path().filename());
        if (it->path().extension() != kListEnding || name.rfind(begin, 0) != 0 || name == own) continue;
        std::error_code tec;
        const auto time = it->last_write_time(tec);
        if (!tec && (best.empty() || time > best_time)) { best = it->path(); best_time = time; }
    }
    return best;
}

bool make(const Contents& before, const Contents& now, const fs::path& game_dir, const fs::path& out, Made& made, std::string& error,
          const Progress& progress) {
    made = {};
    Recipe r;
    r.about = {before.title, before.version, now.version};      // (the title the player's copy has)
    std::unordered_map<std::string, const File*> was;
    struct Place { uint32_t file; uint64_t offset; };
    std::unordered_map<Hash, Place, HashOf> places;
    for (uint32_t i = 0; i < before.files.size(); ++i) {
        was[before.files[i].path] = &before.files[i];
        uint64_t at = 0;
        for (const Piece& p : before.files[i].pieces) { places.try_emplace(p.hash, Place{i, at}); at += p.size; }
    }
    auto same = [](const File& a, const File& b) {
        return a.size == b.size && std::equal(a.pieces.begin(), a.pieces.end(), b.pieces.begin(), b.pieces.end(),
                                              [](const Piece& x, const Piece& y) { return x.size == y.size && x.hash == y.hash; });
    };
    std::vector<const File*> changed;
    uint64_t all = 0, done = 0;
    for (const File& f : now.files) {
        const auto old = was.find(f.path);
        if (old != was.end() && same(*old->second, f)) { was.erase(old); continue; }
        ++(old == was.end() ? made.added : made.changed);
        if (old != was.end()) was.erase(old);
        changed.push_back(&f);
        all += f.size;
    }
    for (const auto& [path, f] : was) r.removed.push_back(path);
    std::sort(r.removed.begin(), r.removed.end());
    made.removed = static_cast<int>(r.removed.size());

    // The new bytes go into a file of their own first: the recipe, which comes before them, says how long they are.
    fs::path data_path = out;
    data_path += ".new";
    std::ofstream data(data_path, std::ios::binary | std::ios::trunc);
    std::unordered_map<uint32_t, uint32_t> source_of;
    std::vector<uint8_t> waiting;
    Part run;                                     // old bytes that follow each other
    std::vector<uint8_t> run_bytes;
    for (const File* f : changed) {
        Built b;
        b.path = f->path;
        b.size = f->size;
        auto flush_new = [&] {
            if (waiting.empty()) return;
            Part p;
            p.size = waiting.size();
            p.hash = hash_of(waiting.data(), waiting.size());
            std::vector<uint8_t> packed = gws::compress::compress(gws::compress::Codec::Zstd, waiting.data(), waiting.size(), 9);
            const std::vector<uint8_t>& kept = !packed.empty() && packed.size() < waiting.size() ? packed : waiting;
            p.stored = kept.size();
            data.write(reinterpret_cast<const char*>(kept.data()), static_cast<std::streamsize>(kept.size()));
            b.parts.push_back(p);
            waiting.clear();
        };
        auto flush_old = [&] {
            if (run_bytes.empty()) return;
            run.size = run_bytes.size();
            run.hash = hash_of(run_bytes.data(), run_bytes.size());
            b.parts.push_back(run);
            run_bytes.clear();
        };
        size_t n = 0;
        const bool read = each_piece(game_dir / path_of(f->path), [&](const uint8_t* p, uint32_t size) {
            if (n >= f->pieces.size() || f->pieces[n].size != size) return false;       // changed since it was listed
            const auto place = places.find(f->pieces[n++].hash);
            if (place == places.end()) {
                flush_old();
                if (waiting.size() + size > kBlock) flush_new();
                waiting.insert(waiting.end(), p, p + size);
            } else {
                flush_new();
                const auto [at, first] = source_of.try_emplace(place->second.file, static_cast<uint32_t>(r.sources.size()));
                if (first) r.sources.push_back(before.files[place->second.file].path);
                const bool goes_on = !run_bytes.empty() && run.source == at->second && run.offset + run_bytes.size() == place->second.offset &&
                                     run_bytes.size() + size <= kBlock;
                if (!goes_on) {
                    flush_old();
                    run = {};
                    run.old = true;
                    run.source = at->second;
                    run.offset = place->second.offset;
                }
                run_bytes.insert(run_bytes.end(), p, p + size);
            }
            done += size;
            if (progress) progress(static_cast<float>(done) / static_cast<float>(std::max<uint64_t>(1, all)), "Making the update from " + before.version);
            return true;
        });
        flush_new();
        flush_old();
        if (!read || n != f->pieces.size()) { error = "Cannot read " + f->path; break; }
        r.files.push_back(std::move(b));
    }
    data.close();
    std::error_code ec;
    if (error.empty() && !data) error = "Cannot write " + text_of(data_path);
    if (error.empty()) {
        const std::string text = recipe_text(r);
        const std::vector<uint8_t> packed = gws::compress::compress(gws::compress::Codec::Zstd, text.data(), text.size(), 9);
        std::ofstream o(out, std::ios::binary | std::ios::trunc);
        o << kUpdateMagic << "\n" << packed.size() << " " << text.size() << "\n";
        o.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
        if (fs::file_size(data_path, ec) > 0) { std::ifstream in(data_path, std::ios::binary); o << in.rdbuf(); }
        o.close();
        if (!o) error = "Cannot write " + text_of(out);
    }
    fs::remove(data_path, ec);
    if (!error.empty()) { fs::remove(out, ec); return false; }
    made.bytes = fs::file_size(out, ec);
    return true;
}

bool read_about(const fs::path& update, About& out) {
    std::ifstream in(update, std::ios::binary);
    Recipe r;
    if (!in || !read_recipe(in, r)) return false;
    out = r.about;
    return true;
}

Applied apply_waiting(const fs::path& game, const std::string& title, const std::string& version, const Progress& progress) {
    Applied a;
    a.version = version;
    const fs::path stage = game / kStageFolder;
    std::error_code ec;
    if (fs::exists(stage / "ready", ec)) {
        std::string error;
        if (!exchange(game, error)) { a.problem = said("The update could not be finished (" + error + "). Is the game still running?",
                                                                  "Das Update konnte nicht abgeschlossen werden (" + error + "). Läuft das Spiel noch?"); return a; }
        ++a.count;
        return a;                                                // started again, it knows its version
    }
    if (fs::exists(stage, ec)) fs::remove_all(stage, ec);        // what was moved aside by the last one

    for (;;) {
        std::vector<fs::path> waiting;
        for (fs::directory_iterator it(game, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (it->path().extension() == kUpdateEnding && it->path().filename() != kStageFolder && it->is_regular_file(fec)) waiting.push_back(it->path());
        }
        std::sort(waiting.begin(), waiting.end());
        bool put_in = false;
        for (const fs::path& file : waiting) {
            std::ifstream in(file, std::ios::binary);
            Recipe r;
            const bool good = in && read_recipe(in, r);
            if (!good || r.about.from != a.version || r.about.title != one_line(title)) continue;
            std::string error;
            if (!build(game, file, r, in, error, progress)) {
                fs::remove_all(stage, ec);
                a.problem = error;
                return a;
            }
            in.close();
            std::string ready;
            for (size_t i = 0; i < r.files.size(); ++i) ready += "put " + std::to_string(i) + " " + r.files[i].path + "\n";
            for (const auto& p : r.removed) ready += "remove " + p + "\n";
            ready += "used " + text_of(file.filename()) + "\nend\n";
            if (!write_file(stage / "ready.part", ready)) { a.problem = "The update cannot be written."; return a; }
            fs::rename(stage / "ready.part", stage / "ready", ec);
            if (ec || !exchange(game, error)) {
                const std::string why = ec ? ec.message() : error;
                a.problem = said("The update could not be finished (" + why + "). Close the game everywhere and start it again.",
                                 "Das Update konnte nicht abgeschlossen werden (" + why + "). Schließe das Spiel überall und starte es neu.");
                return a;
            }
            ++a.count;
            a.version = r.about.to;
            put_in = true;
            break;
        }
        if (put_in) {
            // Files of the running program stay until the next start.
            fs::remove_all(stage, ec);
            continue;
        }
        if (a.count > 0) return a;       // started again, it looks at what is left
        // Nothing fits any more. Say so once, unless the game is that new already.
        for (const fs::path& file : waiting) {
            About about;
            const bool good = read_about(file, about);
            if (good && about.to == a.version && about.title == one_line(title)) { fs::remove(file, ec); continue; }
            fs::path aside = file;
            aside += ".not-used";
            fs::rename(file, aside, ec);
            if (!a.problem.empty()) continue;
            const std::string name = text_of(file.filename());
            if (!good)
                a.problem = said("The file " + name + " is not an update, or it is damaged. Download it again.",
                                 "Die Datei " + name + " ist kein Update, oder sie ist beschädigt. Lade sie noch einmal herunter.");
            else if (about.title != one_line(title))
                a.problem = said(name + " is an update for another game, " + about.title + ".", name + " ist ein Update für ein anderes Spiel, " + about.title + ".");
            else
                a.problem = said("The update " + name + " is for version " + about.from + ". You have " + a.version + ".",
                                 "Das Update " + name + " ist für Version " + about.from + ". Du hast " + a.version + ".");
        }
        return a;
    }
}

}  // namespace schizo::editor::gupdate
