#include "playtest/play_tape.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <istream>
#include <ostream>
#include <sstream>
#include <type_traits>

namespace schizo::playtest {
namespace {

constexpr const char* kFirstLine = "GAMEWORLDSHAPER_TAPE 1";

// What a frame says: these parts follow, the others are as in the frame before.
enum Part : std::uint16_t { Keys = 1, Look = 2, ScriptLook = 4, Wheel = 8, Flags = 16, Pad = 32, View = 64, Pointer = 128,
                            UiKeys = 256, Typed = 512, MenuWheel = 1024, Summed = 2048, SameTime = 4096 };
constexpr std::uint32_t kMost = 1u << 20;        // more of something in one frame is a broken file

template <class T> void put(std::string& to, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    to.append(reinterpret_cast<const char*>(&v), sizeof v);
}
template <class T> void put_all(std::string& to, const std::vector<T>& v) {
    put(to, static_cast<std::uint32_t>(v.size()));
    for (const T& x : v) put(to, x);
}
template <class T> bool get(std::istream& in, T& v) { return static_cast<bool>(in.read(reinterpret_cast<char*>(&v), sizeof v)); }
template <class T> bool get_all(std::istream& in, std::vector<T>& v) {
    std::uint32_t n = 0;
    if (!get(in, n) || n > kMost) return false;
    v.assign(n, T{});
    for (T& x : v) if (!get(in, x)) return false;
    return true;
}

std::string one_line(std::string s) {
    for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
    return s;
}

bool same(const float (&a)[2], const float (&b)[2]) { return std::memcmp(a, b, sizeof a) == 0; }
bool none(const float (&a)[2]) { return a[0] == 0.0f && a[1] == 0.0f; }

}  // namespace

void Sum::add(const void* data, std::size_t bytes) {
    const auto* at = static_cast<const unsigned char*>(data);
    for (; bytes >= 8; at += 8, bytes -= 8) {
        std::uint64_t v;
        std::memcpy(&v, at, 8);
        add(v);
    }
    if (bytes == 0) return;
    std::uint64_t v = static_cast<std::uint64_t>(bytes) << 56;
    std::memcpy(&v, at, bytes);
    add(v);
}

void TapeWriter::head(const TapeHead& h) {
    out_ << kFirstLine << "\nengine " << one_line(h.engine) << "\nscene " << one_line(h.scene) << "\nseed " << h.seed << '\n';
    for (const auto& [name, value] : h.settings) out_ << "set " << one_line(name) << '\t' << one_line(value) << '\n';
    for (const auto& [name, sum] : h.files) out_ << "file " << sum << ' ' << one_line(name) << '\n';
    for (const auto& [name, text] : h.texts) out_ << "text " << text.size() << ' ' << one_line(name) << '\n' << text << '\n';
    out_ << "frames\n";
}

void TapeWriter::frame(const TapeFrame& f) {
    std::uint16_t parts = 0;
    const auto part = [&](Part p, bool is) { if (is) parts = static_cast<std::uint16_t>(parts | p); };
    part(SameTime, std::memcmp(&f.dt, &last_.dt, sizeof f.dt) == 0);
    part(Keys, f.down != last_.down);
    part(Look, !none(f.look));
    part(ScriptLook, !none(f.script_look));
    part(Wheel, f.wheel != 0.0f);
    part(Flags, f.is != last_.is);
    part(Pad, !(f.pad == last_.pad));
    part(View, !same(f.view, last_.view));
    part(Pointer, !same(f.pointer, last_.pointer));
    part(UiKeys, f.keys != 0);
    part(MenuWheel, f.menu_wheel != 0.0f);
    part(Typed, !f.typed.empty());
    part(Summed, f.summed);
    bytes_.clear();
    put(bytes_, parts);
    if (!(parts & SameTime)) put(bytes_, f.dt);
    if (parts & Keys) put_all(bytes_, f.down);
    if (parts & Look) put(bytes_, f.look);
    if (parts & ScriptLook) put(bytes_, f.script_look);
    if (parts & Wheel) put(bytes_, f.wheel);
    if (parts & Flags) put(bytes_, f.is);
    if (parts & Pad) { put(bytes_, f.pad.buttons); put(bytes_, f.pad.axes); }
    if (parts & View) put(bytes_, f.view);
    if (parts & Pointer) put(bytes_, f.pointer);
    if (parts & UiKeys) put(bytes_, f.keys);
    if (parts & MenuWheel) put(bytes_, f.menu_wheel);
    if (parts & Typed) put_all(bytes_, f.typed);
    if (parts & Summed) { put(bytes_, f.sum.places); put(bytes_, f.sum.rules); put(bytes_, f.sum.chance); }
    out_.write(bytes_.data(), static_cast<std::streamsize>(bytes_.size()));
    last_ = f;
}

bool TapeWriter::good() const { return out_.good(); }

bool TapeReader::head(TapeHead& h, std::string& error) {
    h = {};
    std::string line;
    if (!std::getline(in_, line) || line.rfind("GAMEWORLDSHAPER_TAPE", 0) != 0) { error = "this is not a recording of a game"; return false; }
    if (line != kFirstLine) { error = "another version of the engine made this recording"; return false; }
    while (std::getline(in_, line)) {
        if (line == "frames") return true;
        const std::size_t gap = line.find(' ');
        const std::string word = line.substr(0, gap), rest = gap == std::string::npos ? std::string() : line.substr(gap + 1);
        if (word == "engine") h.engine = rest;
        else if (word == "scene") h.scene = rest;
        else if (word == "seed") h.seed = std::strtoull(rest.c_str(), nullptr, 10);
        else if (word == "set") {
            const std::size_t tab = rest.find('\t');
            if (tab != std::string::npos) h.settings[rest.substr(0, tab)] = rest.substr(tab + 1);
        } else if (word == "file") {
            const std::size_t at = rest.find(' ');
            if (at != std::string::npos) h.files[rest.substr(at + 1)] = std::strtoull(rest.c_str(), nullptr, 10);
        } else if (word == "text") {
            const std::size_t at = rest.find(' ');
            const std::size_t bytes = std::strtoull(rest.c_str(), nullptr, 10);
            if (at == std::string::npos || bytes > (std::size_t(1) << 30)) break;
            std::string& text = h.texts[rest.substr(at + 1)];
            text.resize(bytes);
            if (!in_.read(text.data(), static_cast<std::streamsize>(bytes)) || in_.get() != '\n') break;
        }   // a word that is not known here says something that this version can do without
    }
    error = "the recording is broken off before its first frame";
    return false;
}

bool TapeReader::frame(TapeFrame& f) {
    std::uint16_t parts = 0;
    if (!get(in_, parts)) return false;
    f = last_;
    f.look[0] = f.look[1] = f.script_look[0] = f.script_look[1] = f.wheel = f.menu_wheel = 0.0f;
    f.keys = 0;
    f.typed.clear();
    f.summed = (parts & Summed) != 0;
    f.sum = {};
    bool ok = true;
    const auto take = [&](Part p, auto&& read) { if (ok && (parts & p)) ok = read(); };
    if (!(parts & SameTime)) ok = get(in_, f.dt);
    take(Keys, [&] { return get_all(in_, f.down); });
    take(Look, [&] { return get(in_, f.look); });
    take(ScriptLook, [&] { return get(in_, f.script_look); });
    take(Wheel, [&] { return get(in_, f.wheel); });
    take(Flags, [&] { return get(in_, f.is); });
    take(Pad, [&] { return get(in_, f.pad.buttons) && get(in_, f.pad.axes); });
    take(View, [&] { return get(in_, f.view); });
    take(Pointer, [&] { return get(in_, f.pointer); });
    take(UiKeys, [&] { return get(in_, f.keys); });
    take(MenuWheel, [&] { return get(in_, f.menu_wheel); });
    take(Typed, [&] { return get_all(in_, f.typed); });
    take(Summed, [&] { return get(in_, f.sum.places) && get(in_, f.sum.rules) && get(in_, f.sum.chance); });
    if (ok) last_ = f;
    return ok;
}

}  // namespace schizo::playtest
