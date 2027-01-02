#pragma once

// What is said in a sound, line by line: a `.srt` file, which every program for subtitles writes.
// `voice/hello.wav` has its lines in `voice/hello.srt`, and in German in `voice/hello.de.srt`.
//
//     1
//     00:00:00,500 --> 00:00:02,800
//     Who goes there?

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ui {

struct SubtitleLine { float from = 0.0f, to = 0.0f; std::string text; };      // seconds from the start of the sound

namespace subtitle_detail {
/// "00:01:02,500", "01:02.500" or "62.5"; below 0: none of them.
inline float seconds(std::string_view s) {
    const std::size_t a = s.find_first_not_of(" \t"), b = s.find_first_of(" \t", a);
    if (a == std::string_view::npos) return -1.0f;
    std::string t(s.substr(a, b == std::string_view::npos ? b : b - a));
    std::replace(t.begin(), t.end(), ',', '.');
    double all = 0.0;
    for (const char* p = t.c_str();;) {
        char* end = nullptr;
        const double v = std::strtod(p, &end);
        if (end == p || v < 0.0) return -1.0f;
        all = all * 60.0 + v;
        if (*end == '\0') return static_cast<float>(all);
        if (*end != ':') return -1.0f;
        p = end + 1;
    }
}
/// Without the marks of other programs for slanted and coloured letters; <b> stays, the game knows it.
inline std::string plain(std::string_view s) {
    std::string out;
    while (!s.empty()) {
        const std::size_t open = s.find('<'), close = open == std::string_view::npos ? open : s.find('>', open);
        if (close == std::string_view::npos) { out += s; break; }
        const std::string_view tag = s.substr(open + 1, close - open - 1);
        out += s.substr(0, open);
        if (tag != "i" && tag != "/i" && tag != "u" && tag != "/u" && tag != "/font" && !tag.starts_with("font ")) out += s.substr(open, close - open + 1);
        s.remove_prefix(close + 1);
    }
    return out;
}
}  // namespace subtitle_detail

/// The lines of a `.srt` (or `.vtt`) file, by time. What cannot be read is named in `errors` and left out.
inline std::vector<SubtitleLine> parse_subtitles(std::string_view file, std::vector<std::string>* errors = nullptr) {
    std::vector<SubtitleLine> out;
    if (file.starts_with("\xEF\xBB\xBF")) file.remove_prefix(3);
    bool in_text = false;
    for (int number = 1; !file.empty(); ++number) {
        const std::size_t end = std::min(file.find('\n'), file.size());
        std::string_view line = file.substr(0, end);
        file.remove_prefix(std::min(end + 1, file.size()));
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        if (const std::size_t arrow = line.find("-->"); arrow != std::string_view::npos) {
            SubtitleLine l{subtitle_detail::seconds(line.substr(0, arrow)), subtitle_detail::seconds(line.substr(arrow + 3)), {}};
            in_text = l.from >= 0.0f && l.to > l.from;
            if (in_text) out.push_back(std::move(l));
            else if (errors) errors->push_back("line " + std::to_string(number) + ": not `00:00:01,000 --> 00:00:02,500`");
        } else if (line.empty()) in_text = false;                 // (a number before the next times is passed over)
        else if (in_text) out.back().text += (out.back().text.empty() ? "" : "\n") + subtitle_detail::plain(line);
    }
    std::erase_if(out, [](const SubtitleLine& l) { return l.text.empty(); });
    std::stable_sort(out.begin(), out.end(), [](const SubtitleLine& a, const SubtitleLine& b) { return a.from < b.from; });
    return out;
}

/// What is said at `time`: more than one line where two speak at once. "" in between.
inline std::string subtitle_at(const std::vector<SubtitleLine>& lines, float time) {
    std::string out;
    for (const auto& l : lines) {
        if (l.from > time) break;
        if (time < l.to) out += (out.empty() ? "" : "\n") + l.text;
    }
    return out;
}

}  // namespace schizo::ui
