#include "ui/ui_source.h"

#include "ui/ui_document.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace schizo::ui {

const char* const kUiAnchors[10] = {"top_left", "top", "top_right", "left", "center", "right", "bottom_left", "bottom", "bottom_right", "fill"};

namespace {

constexpr const char* kElements[] = {"panel", "label", "button", "bar", "slots", "list", "input", "map", "skilltree"};

std::string replaced(std::string s, const std::string& what, const std::string& with) {
    for (std::size_t at = 0; !what.empty() && (at = s.find(what, at)) != std::string::npos; at += with.size()) s.replace(at, what.size(), with);
    return s;
}

}  // namespace

UiSource::UiSource(const std::string& text) {
    if (text.find("\r\n") != std::string::npos) end_ = "\r\n";
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t to = text.find('\n', at);
        std::string       l  = text.substr(at, to == std::string::npos ? to : to - at);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines_.push_back(std::move(l));
        last_ended_ = to != std::string::npos;
        if (!last_ended_) break;
        at = to + 1;
    }
}

std::string UiSource::text() const {
    std::string out;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        out += lines_[i];
        if (i + 1 < lines_.size() || last_ended_) out += end_;
    }
    return out;
}

// The same words as ui_doc_detail::tokens, with where they stand.
std::vector<UiSource::Word> UiSource::words(const std::string& line) {
    std::vector<Word> out;
    bool quoted = false, in = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (!quoted && (c == '#' || std::isspace(static_cast<unsigned char>(c)))) {
            in = false;
            if (c == '#') break;
            continue;
        }
        if (c == '"') quoted = !quoted;
        if (!in) out.push_back({i, i});
        in = true;
        out.back().to = i + 1;
    }
    return out;
}

std::string UiSource::key_of(const std::string& line, const Word& w) {
    const std::string word = line.substr(w.from, w.to - w.from);
    const std::size_t eq   = word.find('=');
    return eq == std::string::npos ? std::string() : word.substr(0, eq);
}

std::string UiSource::kind(int at) const {
    const auto w = words(line(at));
    return w.empty() ? std::string() : line(at).substr(w[0].from, w[0].to - w[0].from);
}

std::vector<std::pair<std::string, std::string>> UiSource::values(int at) const {
    std::vector<std::pair<std::string, std::string>> out;
    const std::string& l = line(at);
    const auto         all = words(l);
    for (std::size_t i = 1; i < all.size(); ++i)
        if (const std::string key = key_of(l, all[i]); !key.empty()) {
            const std::size_t from = all[i].from + key.size() + 1;
            out.emplace_back(key, ui_doc_detail::unquote(l.substr(from, all[i].to - from)));
        }
    return out;
}

std::optional<std::string> UiSource::get(int at, const std::string& key) const {
    std::optional<std::string> found;
    for (auto& [k, v] : values(at)) if (k == key) found = v;      // (the last one is what counts when it is there twice)
    return found;
}

float UiSource::number(int at, const std::string& key, float otherwise) const {
    const auto v = get(at, key);
    return v ? static_cast<float>(std::atof(v->c_str())) : otherwise;
}

std::string UiSource::written(float v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.3f", static_cast<double>(v));
    std::string s = buf;
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

std::string UiSource::quoted(const std::string& value) {
    std::string s = value;
    for (char& c : s) {
        if (c == '"') c = '\'';                                   // (the format has no way to write one)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    const bool plain = !s.empty() && std::none_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c) || c == '#'; });
    return plain ? s : '"' + s + '"';
}

void UiSource::append(int at, const std::string& word) {
    std::string& l   = lines_[static_cast<std::size_t>(at)];
    const auto   all = words(l);
    if (all.empty()) l.insert(0, word);
    else l.insert(all.back().to, " " + word);
}

void UiSource::set(int at, const std::string& key, const std::string& value) {
    std::string& l   = lines_[static_cast<std::size_t>(at)];
    const auto   all = words(l);
    for (std::size_t i = all.size(); i-- > 1;) {
        if (key_of(l, all[i]) != key) continue;
        const std::size_t from = all[i].from + key.size() + 1;
        std::string       now  = quoted(value);
        // Somebody who wrote "Quit" in quotes finds them there again.
        if (now.front() != '"' && from < all[i].to && l[from] == '"') now = '"' + now + '"';
        l.replace(from, all[i].to - from, now);
        return;
    }
    append(at, key + "=" + quoted(value));
}

void UiSource::set(int at, const std::string& key, float value) {
    const auto was = get(at, key);
    if (was && written(static_cast<float>(std::atof(was->c_str()))) == written(value)) return;
    set(at, key, written(value));
}

void UiSource::remove(int at, const std::string& key) {
    std::string& l   = lines_[static_cast<std::size_t>(at)];
    const auto   all = words(l);
    for (std::size_t i = all.size(); i-- > 1;)
        if (key_of(l, all[i]) == key) l.erase(all[i - 1].to, all[i].to - all[i - 1].to);
}

int UiSource::options_line() const {
    for (int i = 0; i < lines(); ++i) if (kind(i) == "ui") return i;
    return -1;
}

bool UiSource::option(const std::string& word) const {
    for (int i = 0; i < lines(); ++i)
        if (kind(i) == "ui")
            for (const Word& w : words(line(i))) if (line(i).compare(w.from, w.to - w.from, word) == 0 && w.from != words(line(i))[0].from) return true;
    return false;
}

void UiSource::set_option(const std::string& word, bool on) {
    if (on == option(word)) return;
    if (on) {
        if (options_line() < 0) {
            int first = 0;
            while (first < lines() && kind(first).empty() && !line(first).empty()) ++first;      // below what the file says of itself
            insert(first, "ui");
        }
        // The words stand before the values: `ui modal pause layer=30`.
        const int    at  = options_line();
        std::string& l   = lines_[static_cast<std::size_t>(at)];
        const auto   all = words(l);
        std::size_t  to  = all[0].to;
        for (std::size_t i = 1; i < all.size() && key_of(l, all[i]).empty(); ++i) to = all[i].to;
        l.insert(to, " " + word);
        return;
    }
    for (int i = 0; i < lines(); ++i) {
        if (kind(i) != "ui") continue;
        std::string& l   = lines_[static_cast<std::size_t>(i)];
        const auto   all = words(l);
        for (std::size_t k = all.size(); k-- > 1;)
            if (l.compare(all[k].from, all[k].to - all[k].from, word) == 0) l.erase(all[k - 1].to, all[k].to - all[k - 1].to);
    }
}

std::string UiSource::option_value(const std::string& key, const std::string& otherwise) const {
    std::string v = otherwise;
    for (int i = 0; i < lines(); ++i) if (kind(i) == "ui") v = get_or(i, key, v);
    return v;
}

void UiSource::set_option_value(const std::string& key, const std::string& value) {
    int at = options_line();
    if (at < 0) {
        int first = 0;
        while (first < lines() && kind(first).empty() && !line(first).empty()) ++first;
        at = insert(first, "ui");
    }
    for (int i = at; i < lines(); ++i) if (kind(i) == "ui" && get(i, key)) at = i;
    set(at, key, value);
}

bool UiSource::is_element(int at) const {
    if (at < 0 || at >= lines()) return false;
    const std::string k = kind(at);
    return std::any_of(std::begin(kElements), std::end(kElements), [&](const char* e) { return k == e; });
}

std::vector<int> UiSource::elements() const {
    std::vector<int> out;
    for (int i = 0; i < lines(); ++i) if (is_element(i)) out.push_back(i);
    return out;
}

int UiSource::insert(int before, const std::string& l) {
    if (before < 0 || before > lines()) before = lines();
    lines_.insert(lines_.begin() + before, l);
    return before;
}

std::vector<int> UiSource::rows_of(int list) const {
    std::vector<int> out;
    const auto       id = kind(list) == "list" ? get(list, "id") : std::nullopt;
    if (!id) return out;
    for (int i = list + 1; i < lines(); ++i) if (kind(i) == "row" && get_or(i, "list", "") == *id) out.push_back(i);
    return out;
}

void UiSource::erase(int at) {
    auto gone = rows_of(at);
    gone.insert(gone.begin(), at);
    for (std::size_t i = gone.size(); i-- > 0;) lines_.erase(lines_.begin() + gone[i]);
}

int UiSource::move(int at, int before) {
    auto own = rows_of(at);
    own.insert(own.begin(), at);
    if (before < 0 || before > lines()) before = lines();
    std::vector<std::string> taken;
    for (const int i : own) taken.push_back(line(i));
    int to = before;
    for (std::size_t i = own.size(); i-- > 0;) {
        lines_.erase(lines_.begin() + own[i]);
        if (own[i] < before) --to;
    }
    lines_.insert(lines_.begin() + to, taken.begin(), taken.end());
    return to;
}

std::vector<std::string> UiSource::rows(int list) const {
    std::vector<std::string> out;
    for (const int i : rows_of(list)) out.push_back(get_or(i, "text", ""));
    return out;
}

void UiSource::set_rows(int list, const std::vector<std::string>& rows) {
    const auto own = rows_of(list);
    for (std::size_t i = 0; i < own.size() && i < rows.size(); ++i)
        if (get_or(own[i], "text", "") != rows[i]) set(own[i], "text", rows[i]);
    for (std::size_t i = own.size(); i-- > rows.size();) lines_.erase(lines_.begin() + own[i]);
    int at = own.empty() ? list + 1 : own[std::min(own.size(), std::max<std::size_t>(rows.size(), 1)) - 1] + 1;
    if (rows.empty()) return;
    for (std::size_t i = own.size(); i < rows.size(); ++i)
        insert(at++, "row list=" + quoted(get_or(list, "id", "")) + " text=\"" + rows[i] + "\"");
}

std::string UiSource::free_id(const std::string& like) const {
    std::string base = like;
    while (base.size() > 1 && std::isdigit(static_cast<unsigned char>(base.back()))) base.pop_back();
    const auto taken = [&](const std::string& id) {
        for (int i = 0; i < lines(); ++i) if (is_element(i) && get_or(i, "id", "") == id) return true;
        return false;
    };
    if (!taken(like)) return like;
    for (int n = 2;; ++n)
        if (const std::string id = base + std::to_string(n); !taken(id)) return id;
}

void UiSource::rename(int at, const std::string& id) {
    const std::string was = get_or(at, "id", "");
    if (was == id) return;
    const auto own = rows_of(at);
    if (id.empty()) remove(at, "id");
    else set(at, "id", id);
    if (was.empty() || id.empty()) return;
    for (const int i : own) set(i, "list", id);
    for (int i = 0; i < lines(); ++i) {
        if (!is_element(i) && kind(i) != "row") continue;
        for (const auto& [key, value] : values(i)) {
            std::string now = replaced(value, "{" + was + ".", "{" + id + ".");
            if ((key == "enabled" || key == "bind") && now.rfind(was + ".", 0) == 0) now = id + now.substr(was.size());
            if ((key == "next_page" || key == "previous_page") && now == was) now = id;
            if (key == "does")
                if (const auto space = now.find(' '); space != std::string::npos && now.substr(space + 1) == was) now = now.substr(0, space + 1) + id;
            if (now != value) set(i, key, now);
        }
    }
}

UiRect UiSource::placed(int at, float w, float h) const {
    const std::string anchor = get_or(at, "anchor", "top_left");
    const float       x = number(at, "x", 0.0f), y = number(at, "y", 0.0f);
    if (anchor == "fill") return {x, y, w - number(at, "w", 0.0f) - x, h - number(at, "h", 0.0f) - y};
    glm::vec2 a(0.0f);
    ui_doc_detail::anchor_point(anchor, a);
    const float ww = number(at, "w", 200.0f), hh = number(at, "h", 40.0f);
    return {a.x * (w - ww) + x, a.y * (h - hh) + y, ww, hh};
}

void UiSource::place(int at, const UiRect& r, float w, float h) {
    const UiRect was = placed(at, w, h);
    const auto   put = [&](const char* key, float value, float otherwise, bool changed) {
        // Thousandths of a pixel are what rounding leaves, not what somebody wants.
        if (changed && (get(at, key) || std::fabs(value - otherwise) > 0.0005f)) set(at, key, std::round(value * 100.0f) / 100.0f);
    };
    const auto      differ = [](float a, float b) { return std::fabs(a - b) > 0.005f; };
    const bool      dx = differ(r.x, was.x), dy = differ(r.y, was.y), dw = differ(r.w, was.w), dh = differ(r.h, was.h);
    const std::string anchor = get_or(at, "anchor", "top_left");
    if (anchor == "fill") {
        put("x", r.x, 0.0f, dx);
        put("y", r.y, 0.0f, dy);
        put("w", w - r.x - r.w, 0.0f, dx || dw);
        put("h", h - r.y - r.h, 0.0f, dy || dh);
        return;
    }
    glm::vec2 a(0.0f);
    ui_doc_detail::anchor_point(anchor, a);
    put("x", r.x - a.x * (w - r.w), 0.0f, dx || dw);
    put("y", r.y - a.y * (h - r.h), 0.0f, dy || dh);
    put("w", r.w, 200.0f, dw);
    put("h", r.h, 40.0f, dh);
}

void UiSource::set_anchor(int at, const std::string& anchor, float w, float h) {
    const UiRect r = placed(at, w, h);
    if (get_or(at, "anchor", "top_left") == anchor) return;
    set(at, "anchor", anchor);
    // Its four numbers mean something else now: all of them are written again.
    for (const char* key : {"x", "y", "w", "h"}) if (!get(at, key)) set(at, key, "0");
    set(at, "w", 0.0f), set(at, "h", 0.0f);
    place(at, r, w, h);
}

}  // namespace schizo::ui
