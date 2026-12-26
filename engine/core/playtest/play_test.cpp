#include "playtest/play_test.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <utility>

namespace schizo::playtest {

namespace {

std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    return b == std::string::npos ? std::string() : s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

bool to_frame(const std::string& s, int& out) {
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (s.empty() || *end != '\0' || v < 1 || v > 10'000'000) return false;
    out = static_cast<int>(v);
    return true;
}

std::string number(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}

// "a door by 200" with " by " -> "a door" and "200". The last one: a name may have it too.
bool split_last(const std::string& s, const std::string& word, std::string& before, std::string& after) {
    const size_t at = s.rfind(word);
    if (at == std::string::npos) return false;
    before = trim(s.substr(0, at));
    after  = trim(s.substr(at + word.size()));
    return true;
}

bool read_condition(const std::string& text, Condition& c, std::string& error) {
    using What = Condition::What;
    using Is   = Condition::Is;
    static const struct { const char* name; What what; } kinds[] = {
        {"flag", What::Flag}, {"event", What::Event}, {"attribute", What::Attribute},
        {"item", What::Item}, {"position", What::Position}, {"active", What::Active}};
    static const struct { const char* sign; Is is; } signs[] = {       // the longer ones first
        {"==", Is::Equal}, {"!=", Is::NotEqual}, {"<=", Is::LessEqual},
        {">=", Is::GreaterEqual}, {"<", Is::Less}, {">", Is::Greater}};

    const size_t space = text.find_first_of(" \t");
    const std::string kind = text.substr(0, space);
    const auto* k = std::find_if(std::begin(kinds), std::end(kinds), [&](const auto& x) { return kind == x.name; });
    if (k == std::end(kinds)) {
        error = "'" + kind + "' is not something to ask for: flag, event, attribute, item, position or active";
        return false;
    }
    c = {};
    c.what = k->what;
    std::string subject = space == std::string::npos ? std::string() : trim(text.substr(space));

    // (a single = is a slip that must not end up in the name)
    size_t at = subject.find_first_of("<>=!");
    if (at != std::string::npos) {
        const std::string rest = subject.substr(at);
        const auto* s = std::find_if(std::begin(signs), std::end(signs), [&](const auto& x) { return rest.rfind(x.sign, 0) == 0; });
        if (s == std::end(signs)) { error = "a comparison is ==, !=, <, <=, > or >="; return false; }
        const std::string value = trim(rest.substr(std::string(s->sign).size()));
        char* end = nullptr;
        c.number = std::strtod(value.c_str(), &end);
        if (value.empty() || *end != '\0' || !std::isfinite(c.number)) { error = "'" + value + "' is not a number"; return false; }
        c.is = s->is;
        subject = trim(subject.substr(0, at));
    } else if (c.what != What::Flag && c.what != What::Event) {
        error = kind + " needs a comparison, such as > 50";
        return false;
    } else if (c.what == What::Event) {
        c.is = Is::GreaterEqual;
        c.number = 1.0;
    }

    if (c.what == What::Flag || c.what == What::Event) {
        c.name = subject;
        if (c.name.empty() || c.name.find_first_of(" \t") != std::string::npos) { error = kind + " needs one name, without spaces"; return false; }
        return true;
    }
    if (c.what == What::Active) {
        c.object = subject;
        if (c.object.empty()) { error = "active needs an object's name"; return false; }
        return true;
    }
    const size_t dot = subject.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == subject.size()) {
        error = kind + " needs an object and what of it, such as " + (c.what == What::Position ? "Door.y" : c.what == What::Item ? "Player.key_red" : "Player.Health");
        return false;
    }
    c.object = trim(subject.substr(0, dot));
    c.name   = trim(subject.substr(dot + 1));
    if (c.what == What::Position && c.name != "x" && c.name != "y" && c.name != "z") { error = "position: .x, .y or .z"; return false; }
    return true;
}

bool read_expectation(const std::string& value, bool never, Expectation& e, std::string& error) {
    e = {};
    e.text = value;
    std::string what = value, by, at, frame;
    const bool has_by = split_last(value, " by ", by, frame), has_at = !has_by && split_last(value, " at ", at, frame);
    int n = 0;
    const bool timed = (has_by || has_at) && to_frame(frame, n);
    if (never) {
        if (timed) { error = "never means the whole run, without a frame"; return false; }
        e.when = Expectation::When::Never;
    } else {
        if (!timed) { error = "say when, in frames: by 200, or at 200"; return false; }
        e.when  = has_by ? Expectation::When::By : Expectation::When::At;
        e.frame = n;
        what    = has_by ? by : at;
    }
    if (!read_condition(what, e.condition, error)) return false;
    // "at" for a bare event would mean "came in exactly this frame" to one and "has come" to another.
    if (e.when == Expectation::When::At && e.condition.what == Condition::What::Event && what.find_first_of("<>=!") == std::string::npos) {
        error = "an event comes by a frame; or say how often it has come: event " + e.condition.name + " == 1 at " + std::to_string(n);
        return false;
    }
    return true;
}

bool read_press(const std::string& value, Press& p, std::string& error) {
    p = {};
    p.text = value;
    const size_t at = value.find('@');
    if (at == std::string::npos) { error = "press: a key or an action, @, and a frame, such as E @ 60 for 5"; return false; }
    std::string when = trim(value.substr(at + 1)), from, frames;
    if (split_last(when, " for ", from, frames)) {
        if (!to_frame(frames, p.frames)) { error = "press: 'for' needs a number of frames, 1 or more"; return false; }
        when = from;
    }
    if (!to_frame(when, p.from)) { error = "press: '" + when + "' is not a frame of Play, 1 or more"; return false; }
    std::stringstream names(value.substr(0, at));
    for (std::string name; std::getline(names, name, '+');) {
        if (trim(name).empty()) { error = "press: a name is missing"; return false; }
        p.names.push_back(trim(name));
    }
    if (p.names.empty()) { error = "press: which key?"; return false; }
    return true;
}

// A report's fields are divided by tabs, its entries by lines.
std::string one_line(std::string s) {
    for (char& c : s) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

std::string said(const Reading& r) { return r.there ? number(r.value) : r.why; }

}  // namespace

bool Condition::holds(double value) const {
    // What the physics makes of a 3 is 2.99998.
    const bool same = std::fabs(value - number) <= 1e-3;
    switch (is) {
        case Is::Less:         return value < number;
        case Is::LessEqual:    return value <= number || same;
        case Is::Equal:        return same;
        case Is::NotEqual:     return !same;
        case Is::GreaterEqual: return value >= number || same;
        case Is::Greater:      return value > number;
    }
    return false;
}

int Plan::last_frame() const {
    int last = 0;
    for (const auto& e : expectations) last = std::max(last, e.frame);
    for (const auto& p : presses)      last = std::max(last, p.from + p.frames - 1);
    return last;
}

bool is_play_key(const std::string& key) { return key == "press" || key == "expect" || key == "never"; }

bool read_line(const std::string& key, const std::string& value, Plan& plan, std::string& error) {
    if (key == "press") {
        Press p;
        if (!read_press(value, p, error)) return false;
        plan.presses.push_back(std::move(p));
        return true;
    }
    Expectation e;
    if (!read_expectation(value, key == "never", e, error)) { error = key + ": " + error; return false; }
    plan.expectations.push_back(std::move(e));
    return true;
}

std::string to_text(const Plan& plan) {
    std::string s = "frames = " + std::to_string(plan.frames) + "\n";
    for (const auto& p : plan.presses) s += "press = " + p.text + "\n";
    for (const auto& e : plan.expectations) s += (e.when == Expectation::When::Never ? "never = " : "expect = ") + e.text + "\n";
    return s;
}

bool from_text(const std::string& text, Plan& plan, std::string& error) {
    plan = {};
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (key == "frames") {
            if (!to_frame(value, plan.frames)) { error = "frames: '" + value + "'"; return false; }
        } else if (!is_play_key(key)) {
            error = "unknown key '" + key + "'";
            return false;
        } else if (!read_line(key, value, plan, error)) {
            return false;
        }
    }
    if (plan.frames < 1) { error = "it does not say how many frames"; return false; }
    return true;
}

bool Report::passed() const {
    return problems.empty() && frames >= wanted_frames &&
           std::all_of(verdicts.begin(), verdicts.end(), [](const Verdict& v) { return v.passed; });
}

std::string to_text(const Report& r) {
    std::string s = "PLAY_TEST 1\nframes\t" + std::to_string(r.frames) + "\t" + std::to_string(r.wanted_frames) + "\n";
    for (const auto& p : r.problems) s += "problem\t" + one_line(p) + "\n";
    for (const auto& v : r.verdicts) s += std::string(v.passed ? "ok" : "FAIL") + "\t" + one_line(v.text) + "\t" + one_line(v.detail) + "\n";
    return s + "end\n";
}

bool from_text(const std::string& text, Report& r) {
    r = {};
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || trim(line) != "PLAY_TEST 1") return false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "end") return true;
        std::vector<std::string> f(1);
        for (char c : line) if (c == '\t') f.emplace_back(); else f.back() += c;
        if (f[0] == "frames" && f.size() == 3) { r.frames = std::atoi(f[1].c_str()); r.wanted_frames = std::atoi(f[2].c_str()); }
        else if (f[0] == "problem" && f.size() == 2) r.problems.push_back(f[1]);
        else if ((f[0] == "ok" || f[0] == "FAIL") && f.size() == 3) r.verdicts.push_back({f[0] == "ok", f[1], f[2]});
        else return false;
    }
    return false;
}

std::vector<std::string> lines_of(const Report& r) {
    std::vector<std::string> out;
    for (const auto& p : r.problems) out.push_back("x " + p);
    if (r.frames < r.wanted_frames)
        out.push_back("x Play ended at frame " + std::to_string(r.frames) + " of " + std::to_string(r.wanted_frames));
    for (const auto& v : r.verdicts) out.push_back((v.passed ? "  passed  " : "x FAILED  ") + v.text + ": " + v.detail);
    return out;
}

Run::Run(Plan plan) : plan_(std::move(plan)), states_(plan_.expectations.size()) {}

void Run::bind(const schizo::input::ActionMap& map) {
    held_.clear();
    for (const auto& p : plan_.presses) {
        Held h;
        h.from  = p.from;
        h.until = p.from + p.frames;
        for (const auto& name : p.names) {
            const bool action = map.has(name);
            const int  code   = action ? map.key(name) : schizo::input::key_code(name);
            if (code != 0) h.codes.push_back(code);
            else problem("press = " + p.text + ": " + (action ? "the action '" + name + "' has no key" : "there is no key and no action called '" + name + "'"));
        }
        held_.push_back(std::move(h));
    }
}

bool Run::holds(int code) const {
    return std::any_of(held_.begin(), held_.end(), [&](const Held& h) {
        return frame_ >= h.from && frame_ < h.until && std::find(h.codes.begin(), h.codes.end(), code) != h.codes.end();
    });
}

Reading Run::read(const Condition& c, const Probe& probe) const {
    if (c.what != Condition::What::Event) return probe(c);
    const auto it = events_.find(c.name);
    return {true, it == events_.end() ? 0.0 : static_cast<double>(it->second), {}};
}

void Run::judge(const Probe& probe) {
    using When = Expectation::When;
    for (size_t i = 0; i < states_.size(); ++i) {
        const Expectation& e = plan_.expectations[i];
        State& s = states_[i];
        s.last = read(e.condition, probe);
        s.ever_read |= s.last.there;
        if (s.decided) continue;
        const bool holds = s.last.there && e.condition.holds(s.last.value);
        const bool now = e.when == When::Never ? holds : e.when == When::By ? holds || frame_ >= e.frame : frame_ >= e.frame;
        if (!now) continue;
        s.decided = true;
        s.passed  = holds && e.when != When::Never;
        s.frame   = frame_;
        s.then    = s.last;
    }
}

void Run::problem(const std::string& what) {
    const std::string said_once = one_line(what);   // (what a script says can be many)
    if (std::find(problems_.begin(), problems_.end(), said_once) == problems_.end()) problems_.push_back(said_once);
}

Report Run::report() const {
    using When = Expectation::When;
    Report r;
    r.frames = frame_;
    r.wanted_frames = plan_.frames;
    r.problems = problems_;
    const std::string end = "at the end (frame " + std::to_string(frame_) + ") ";
    for (size_t i = 0; i < states_.size(); ++i) {
        const Expectation& e = plan_.expectations[i];
        const State& s = states_[i];
        const bool event = e.condition.what == Condition::What::Event;
        const auto value = [&](const Reading& x) { return event && x.there ? "it had come " + number(x.value) + " time(s)" : x.there ? "it was " + said(x) : said(x); };
        Verdict v;
        v.text = e.when == When::Never ? "never " + e.text : e.text;
        const std::string at = "at frame " + std::to_string(s.frame) + " ";
        const std::string later = s.frame == frame_ ? "" : ", " + end + value(s.last);
        if (e.when == When::Never) {
            // What could not be read once was not watched: a wrong name, for one.
            v.passed = !s.decided && s.ever_read;
            v.detail = s.decided ? at + value(s.then) + later
                     : !s.ever_read ? "it could not be read in any frame: " + (s.last.why.empty() ? std::string("there was none") : s.last.why)
                     : "not in " + std::to_string(frame_) + " frames; " + end + value(s.last);
        } else {
            v.passed = s.passed;
            v.detail = !s.decided ? "Play ended before; " + end + value(s.last)
                     : s.passed   ? at + value(s.then)
                                  : at + value(s.then) + later;
        }
        r.verdicts.push_back(std::move(v));
    }
    return r;
}

}  // namespace schizo::playtest
