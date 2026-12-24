#include "object_clipboard.h"

#include "assets/exact_numbers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <utility>

namespace schizo::editor {

namespace {

constexpr std::string_view kHead   = "GameWorldshaper objects ";
constexpr int              kFormat = 1;
constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void append_base64(std::string& out, std::string_view bytes) {
    out.reserve(out.size() + (bytes.size() + 2) / 3 * 4 + 1);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= n ? kDigits[v >> (18 - 6 * k) & 63u] : '=';
    }
}

bool read_base64(std::string_view text, std::string& out) {
    static const std::array<int, 256> value = [] {
        std::array<int, 256> v;
        v.fill(-1);
        for (std::size_t i = 0; i < kDigits.size(); ++i) v[static_cast<unsigned char>(kDigits[i])] = static_cast<int>(i);
        return v;
    }();
    while (!text.empty() && text.back() == '=') text.remove_suffix(1);
    if (text.size() % 4 == 1) return false;
    out.reserve(text.size() / 4 * 3 + 2);
    std::uint32_t v = 0;
    int bits = 0;
    for (const char c : text) {
        const int d = value[static_cast<unsigned char>(c)];
        if (d < 0) return false;
        v = (v << 6 | static_cast<std::uint32_t>(d)) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>(v >> bits & 255u);
        }
    }
    return true;
}

// "Crate" of the line "WHAT=Crate".
bool value_of(std::string_view line, std::string_view key, std::string_view& value) {
    if (line.size() <= key.size() || line.substr(0, key.size()) != key || line[key.size()] != '=') return false;
    value = line.substr(key.size() + 1);
    return true;
}

bool read_place(const std::string& text, CopiedObjects::Place& p) {
    int parent = 0;
    glm::vec3& at = p.position;
    glm::quat& q  = p.rotation;
    glm::vec3& s  = p.scale;
    if (std::sscanf(text.c_str(), "%f %f %f|%f %f %f %f|%f %f %f|%d", &at.x, &at.y, &at.z, &q.w, &q.x, &q.y, &q.z,
                    &s.x, &s.y, &s.z, &parent) != 11) return false;
    p.had_parent = parent != 0;
    const std::array<float, 10> all = {at.x, at.y, at.z, q.w, q.x, q.y, q.z, s.x, s.y, s.z};
    return std::all_of(all.begin(), all.end(), [](float f) { return std::isfinite(f); });
}

}  // namespace

std::string to_clipboard_text(const CopiedObjects& copied, std::size_t most_data) {
    std::ostringstream head;
    gws::assets::exact_numbers(head);
    head << kHead << kFormat << "\nWHAT=" << copied.what << '\n';
    for (const CopiedObjects::Place& p : copied.places)
        head << "PLACE=" << p.position.x << ' ' << p.position.y << ' ' << p.position.z << '|'
             << p.rotation.w << ' ' << p.rotation.x << ' ' << p.rotation.y << ' ' << p.rotation.z << '|'
             << p.scale.x << ' ' << p.scale.y << ' ' << p.scale.z << '|' << (p.had_parent ? 1 : 0) << '\n';
    std::string out = head.str();
    std::size_t bytes = 0;
    for (const auto& [name, data] : copied.text.data) bytes += data.size();
    if (bytes > most_data) out += "TOO_LARGE=1\n";
    else
        for (const auto& [name, data] : copied.text.data) {
            out += "DATA=" + name + '|';
            append_base64(out, data);
            out += '\n';
        }
    return out + "OBJECTS\n" + copied.text.text;
}

bool is_clipboard_text(std::string_view text) { return text.substr(0, kHead.size()) == kHead; }

CopiedObjects from_clipboard_text(std::string_view text, std::string& note) {
    note.clear();
    const auto no = [&note](const char* why) {
        note = why;
        return CopiedObjects{};
    };
    if (!is_clipboard_text(text)) return no("There are no objects on the clipboard");
    if (std::atoi(std::string(text.substr(kHead.size(), 9)).c_str()) > kFormat)
        return no("The objects on the clipboard come from a newer version of the editor. Update this one to paste them");
    constexpr const char* kBroken = "The objects on the clipboard are not complete, so they cannot be pasted";

    CopiedObjects out;
    bool too_large = false;
    for (std::size_t end = text.find('\n'); end != std::string_view::npos;) {
        const std::size_t from = end + 1;
        end = text.find('\n', from);
        std::string_view line = text.substr(from, end == std::string_view::npos ? end : end - from), value;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);    // it went through a message
        if (line == "OBJECTS") {
            if (end != std::string_view::npos) out.text.text = std::string(text.substr(end + 1));
            break;
        }
        if (value_of(line, "WHAT", value)) out.what = std::string(value);
        else if (value_of(line, "TOO_LARGE", value)) too_large = true;
        else if (value_of(line, "PLACE", value)) {
            if (!read_place(std::string(value), out.places.emplace_back())) return no(kBroken);
        } else if (value_of(line, "DATA", value)) {
            const std::size_t bar = value.rfind('|');
            if (bar == std::string_view::npos || !read_base64(value.substr(bar + 1), out.text.data[std::string(value.substr(0, bar))]))
                return no(kBroken);
        }
    }
    if (out.empty() || out.places.empty()) return no(kBroken);
    if (out.what.empty()) out.what = "objects";
    if (too_large) note = "The ground of the terrain is too large for the clipboard, so it is flat here. A prefab has all of it";
    return out;
}

std::string ObjectClipboard::put(CopiedObjects copied) {
    copied_ = std::move(copied);
    note_.clear();
    std::string text = to_clipboard_text(copied_);
    seen_ = std::hash<std::string_view>{}(text);
    return text;
}

const std::string& ObjectClipboard::look(std::string_view text) {
    if (!is_clipboard_text(text)) return note_;
    const std::size_t is = std::hash<std::string_view>{}(text);
    if (is != seen_) copied_ = from_clipboard_text(text, note_);
    seen_ = is;
    return note_;
}

}  // namespace schizo::editor
