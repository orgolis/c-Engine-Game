#include "vscript/watch.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace schizo::vs {

namespace {

bool is_number(const Value& v) { return !v.type.array && (v.type.kind == Kind::Int || v.type.kind == Kind::Float || v.type.kind == Kind::Bool); }
double number_of(const Value& v) { return v.type.kind == Kind::Float ? v.as_float() : static_cast<double>(v.as_int()); }
int parts_of(Kind k) { return k == Kind::Vec2 ? 2 : k == Kind::Vec3 ? 3 : k == Kind::Vec4 || k == Kind::Quat || k == Kind::Color ? 4 : 0; }

struct Reader {
    const Program&     program;
    const WatchNames&  names;
    const std::string& s;
    std::string        why;
    std::size_t        at = 0;
    int                deep = 0;

    void space() { while (at < s.size() && std::isspace(static_cast<unsigned char>(s[at]))) ++at; }
    static bool part_of_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
    bool take(const char* sign) {
        space();
        const std::size_t n = std::char_traits<char>::length(sign);
        if (s.compare(at, n, sign) != 0) return false;
        if (part_of_word(sign[0]) && at + n < s.size() && part_of_word(s[at + n])) return false;      // "or" is not in "order"
        at += n;
        return true;
    }
    bool no(std::string text) {
        if (why.empty()) why = std::move(text);
        return false;
    }

    bool any(Value& v) {
        Value b;
        if (!all(v)) return false;
        while (take("or") || take("||")) {
            if (!all(b)) return false;
            v = Value::boolean(truth(v) || truth(b));
        }
        return true;
    }
    bool all(Value& v) {
        Value b;
        if (!compared(v)) return false;
        while (take("and") || take("&&")) {
            if (!compared(b)) return false;
            v = Value::boolean(truth(v) && truth(b));
        }
        return true;
    }
    static bool truth(const Value& v) {
        if (v.type.array) return !v.items().empty();
        if (v.type.kind == Kind::String || v.type.kind == Kind::Asset) return !v.str().empty();
        if (v.type.kind == Kind::Entity) return v.as_entity() != 0;
        return is_number(v) ? number_of(v) != 0.0 : true;
    }
    bool compared(Value& v) {
        if (take("not")) {
            if (!compared(v)) return false;
            v = Value::boolean(!truth(v));
            return true;
        }
        if (!sum(v)) return false;
        for (const char* op : {"==", "!=", "<=", ">=", "<", ">", "="}) {
            if (!take(op)) continue;
            Value b;
            if (!sum(b)) return false;
            const std::string o = op;
            if (o == "==" || o == "=" || o == "!=") {
                // A choice is compared by its name as well.
                bool same = equals(v, b);
                if (v.type.kind == Kind::Enum && b.type == kString) same = shown_value(program, v) == b.str();
                v = Value::boolean(same == (o != "!="));
                return true;
            }
            if (v.type == kString && b.type == kString) v = Value::boolean(o[0] == '<' ? (v.str() < b.str() || (o == "<=" && v.str() == b.str())) : (b.str() < v.str() || (o == ">=" && v.str() == b.str())));
            else if (is_number(v) && is_number(b)) {
                const double x = number_of(v), y = number_of(b);
                v = Value::boolean(o == "<" ? x < y : o == ">" ? x > y : o == "<=" ? x <= y : x >= y);
            } else return no("only numbers and words have an order");
            return true;
        }
        return true;
    }
    bool sum(Value& v) {
        if (!product(v)) return false;
        for (;;) {
            space();
            const char op = at < s.size() ? s[at] : 0;
            if (op != '+' && op != '-') return true;
            ++at;
            Value b;
            if (!product(b) || !with(v, b, op)) return false;
        }
    }
    bool product(Value& v) {
        if (!sign(v)) return false;
        for (;;) {
            space();
            const char op = at < s.size() ? s[at] : 0;
            if (op != '*' && op != '/' && op != '%') return true;
            ++at;
            Value b;
            if (!sign(b) || !with(v, b, op)) return false;
        }
    }
    bool with(Value& a, const Value& b, char op) {
        const auto of = [&](double x, double y) { return op == '+' ? x + y : op == '-' ? x - y : op == '*' ? x * y : op == '/' ? x / y : std::fmod(x, y); };
        if (op == '+' && (a.type == kString || b.type == kString)) {
            a = Value::string(shown_value(program, a) + shown_value(program, b));
            return true;
        }
        const int pa = a.type.array ? 0 : parts_of(a.type.kind), pb = b.type.array ? 0 : parts_of(b.type.kind);
        if (is_number(a) && is_number(b)) {
            if ((op == '/' || op == '%') && number_of(b) == 0.0) return no("divided by 0");
            const bool whole = a.type.kind != Kind::Float && b.type.kind != Kind::Float;
            if (whole && op != '/') {
                const std::int64_t x = a.as_int(), y = b.as_int();
                a = Value::integer(op == '%' ? (y == -1 ? 0 : x % y) : static_cast<std::int64_t>(of(static_cast<double>(x), static_cast<double>(y))));
            } else a = Value::number(of(number_of(a), number_of(b)));
            return true;
        }
        if ((pa || is_number(a)) && (pb || is_number(b)) && (!pa || !pb || pa == pb) && (pa || pb)) {
            Value out = pa ? a : b;
            for (int i = 0; i < std::max(pa, pb); ++i)
                out.u.v[i] = static_cast<float>(of(pa ? static_cast<double>(a.u.v[i]) : number_of(a), pb ? static_cast<double>(b.u.v[i]) : number_of(b)));
            a = out;
            return true;
        }
        return no("these two do not go together");
    }
    bool sign(Value& v) {
        if (take("!")) {
            if (!sign(v)) return false;
            v = Value::boolean(!truth(v));
            return true;
        }
        if (take("-")) {
            Value zero = Value::integer(0);
            if (!sign(v)) return false;
            if (!with(zero, v, '-')) return false;
            v = zero;
            return true;
        }
        return ends(v);
    }
    /// What comes behind it: [2], .x, .count
    bool ends(Value& v) {
        if (!one(v)) return false;
        for (;;) {
            if (take("[")) {
                Value i;
                if (!any(i)) return false;
                if (!take("]")) return no("a ] is missing");
                if (!v.type.array) return no("only a list has a [number]");
                if (v.type.is_map()) {
                    const int found = i.type == v.type.key() ? v.find(i) : -1;
                    if (found < 0) return no("the map has nothing under " + shown_value(program, i));
                    const Value under = v.items()[static_cast<std::size_t>(found)];
                    v = under;
                    continue;
                }
                if (!is_number(i)) return no("the place in a list is a number");
                const double n = number_of(i);
                if (n < 0.0 || n >= static_cast<double>(v.items().size())) return no("the list has " + std::to_string(v.items().size()) + " entries");
                const Value item = v.items()[static_cast<std::size_t>(n)];
                v = item;
                continue;
            }
            space();
            if (at >= s.size() || s[at] != '.') return true;
            ++at;
            const std::string part = member(v);
            if (part.empty()) return no("what comes after the point is missing");
            if (!of_member(v, part)) return false;
        }
    }
    /// A member may have spaces in its name too.
    std::string member(const Value& v) {
        std::string best;
        if (v.type.kind == Kind::Struct && v.type.sub >= 1 && v.type.sub <= program.structs.size())
            for (const auto& f : program.structs[v.type.sub - 1u])
                if (s.compare(at, f.name.size(), f.name) == 0 && f.name.size() > best.size() &&
                    (at + f.name.size() >= s.size() || !part_of_word(s[at + f.name.size()]))) best = f.name;
        if (best.empty()) {
            std::size_t to = at;
            while (to < s.size() && part_of_word(s[to])) ++to;
            best = s.substr(at, to - at);
        }
        at += best.size();
        return best;
    }
    bool of_member(Value& v, const std::string& part) {
        if (v.type.array) {
            if (part == "count" || part == "length") { v = Value::integer(static_cast<std::int64_t>(v.items().size())); return true; }
            return no("a list has a count and [numbers]");
        }
        if (v.type.kind == Kind::Struct && v.type.sub >= 1 && v.type.sub <= program.structs.size()) {
            const auto& fields = program.structs[v.type.sub - 1u];
            for (std::size_t i = 0; i < fields.size(); ++i)
                if (fields[i].name == part) {
                    const Value f = i < v.fields().size() ? v.fields()[i] : Value::default_of(fields[i].type);
                    v = f;
                    return true;
                }
            return no("it has no member " + part);
        }
        if (v.type.kind == Kind::Transform) {
            const TransformData t = v.as_transform();
            if (part == "position") v = Value::vec3(t.position);
            else if (part == "rotation") v = Value::quat(t.rotation);
            else if (part == "scale") v = Value::vec3(t.scale);
            else return no("a transform has position, rotation and scale");
            return true;
        }
        if (part.size() == 1) {
            const std::string axes = v.type.kind == Kind::Color ? "rgba" : "xyzw";
            const auto        i    = axes.find(part[0]);
            if (i != std::string::npos && static_cast<int>(i) < parts_of(v.type.kind)) {
                v = Value::number(static_cast<double>(v.u.v[i]));
                return true;
            }
        }
        return no("it has no " + part);
    }
    bool one(Value& v) {
        if (++deep > 100) return no("too many brackets");
        struct Up { int& d; ~Up() { --d; } } up{deep};
        space();
        if (at >= s.size()) return no("something is missing at the end");
        if (take("(")) {
            if (!any(v)) return false;
            return take(")") || no("a ) is missing");
        }
        const char c = s[at];
        if (c == '"' || c == '\'') {
            const std::size_t to = s.find(c, at + 1);
            if (to == std::string::npos) return no("the closing " + std::string(1, c) + " is missing");
            v  = Value::string(s.substr(at + 1, to - at - 1));
            at = to + 1;
            return true;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && at + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[at + 1])))) {
            std::size_t to = at;
            bool        point = false;
            while (to < s.size() && (std::isdigit(static_cast<unsigned char>(s[to])) || (s[to] == '.' && !point))) point = point || s[to] == '.', ++to;
            const std::string n = s.substr(at, to - at);
            v  = point ? Value::number(std::atof(n.c_str())) : Value::integer(std::atoll(n.c_str()));
            at = to;
            return true;
        }
        // The longest name that stands here: "max health" before "max".
        const std::string* best = nullptr;
        for (const std::string& n : names.names)
            if (!n.empty() && s.compare(at, n.size(), n) == 0 && (at + n.size() >= s.size() || !part_of_word(s[at + n.size()])) && (!best || n.size() > best->size())) best = &n;
        // max(a, b) is the function even when a variable is called max.
        const auto opens = [&](std::size_t i) {
            while (i < s.size() && s[i] == ' ') ++i;
            return i < s.size() && s[i] == '(';
        };
        if (best && !opens(at + best->size())) {
            const Value* found = names.value(*best);
            if (!found) return no(*best + " has no value right now");
            at += best->size();
            v = *found;
            return true;
        }
        if (take("true")) { v = Value::boolean(true); return true; }
        if (take("false")) { v = Value::boolean(false); return true; }
        std::size_t to = at;
        while (to < s.size() && part_of_word(s[to])) ++to;
        const std::string word = s.substr(at, to - at);
        if (word.empty()) return no("\"" + s.substr(at, 1) + "\" cannot stand here");
        at = to;
        if (take("(")) return call(word, v);
        return no("there is no " + word + " here");
    }
    bool call(const std::string& word, Value& v) {
        std::vector<Value> a;
        if (!take(")")) {
            do {
                a.emplace_back();
                if (!any(a.back())) return false;
            } while (take(","));
            if (!take(")")) return no("a ) is missing");
        }
        const auto size = [](const Value& x) {
            double sum = 0.0;
            for (int i = 0; i < parts_of(x.type.kind); ++i) sum += static_cast<double>(x.u.v[i]) * static_cast<double>(x.u.v[i]);
            return std::sqrt(sum);
        };
        const auto numbers = [&](std::size_t n) { return a.size() == n && std::all_of(a.begin(), a.end(), is_number); };
        if (word == "count" && a.size() == 1 && a[0].type.array) v = Value::integer(static_cast<std::int64_t>(a[0].items().size()));
        else if (word == "length" && a.size() == 1 && parts_of(a[0].type.kind)) v = Value::number(size(a[0]));
        else if (word == "length" && a.size() == 1 && a[0].type == kString) v = Value::integer(static_cast<std::int64_t>(a[0].str().size()));
        else if (word == "distance" && a.size() == 2 && parts_of(a[0].type.kind) && a[0].type == a[1].type && with(a[0], a[1], '-')) v = Value::number(size(a[0]));
        else if (word == "abs" && numbers(1)) v = a[0].type.kind == Kind::Float ? Value::number(std::fabs(a[0].as_float())) : Value::integer(std::llabs(a[0].as_int()));
        else if (word == "min" && numbers(2)) v = number_of(a[1]) < number_of(a[0]) ? a[1] : a[0];
        else if (word == "max" && numbers(2)) v = number_of(a[1]) > number_of(a[0]) ? a[1] : a[0];
        else if (word == "round" && numbers(1)) v = Value::integer(std::llround(number_of(a[0])));
        else return no(word + "(...): there are count, length, distance, abs, min, max and round");
        return true;
    }
};

}  // namespace

bool work_out(const Program& program, const std::string& text, const WatchNames& names, Value& out, std::string& why) {
    Reader r{program, names, text, {}};
    if (!r.any(out)) { why = r.why; return false; }
    r.space();
    if (r.at < text.size()) { why = "\"" + text.substr(r.at) + "\" is too much"; return false; }
    return true;
}

std::string shown_value(const Program& p, const Value& v) {
    if (v.type.array) {
        std::string s = v.type.is_list() ? "[" : "{";
        for (std::size_t i = 0; i < v.items().size(); ++i) {
            if (i == 50) { s += ", ... " + std::to_string(v.items().size()) + " in all"; break; }
            s += (i ? ", " : "") + (v.type.is_map() ? shown_value(p, v.keys()[i]) + ": " : std::string()) + shown_value(p, v.items()[i]);
        }
        return s + (v.type.is_list() ? "]" : "}");
    }
    if (v.type.kind == Kind::Enum && v.type.sub >= 1 && v.type.sub <= p.enums.size()) {
        const auto& e = p.enums[v.type.sub - 1u];
        if (v.as_int() >= 0 && v.as_int() < static_cast<std::int64_t>(e.size())) return e[static_cast<std::size_t>(v.as_int())];
    }
    if (v.type.kind == Kind::Struct && v.type.sub >= 1 && v.type.sub <= p.structs.size()) {
        const auto& fields = p.structs[v.type.sub - 1u];
        std::string s      = "{";
        for (std::size_t i = 0; i < fields.size(); ++i)
            s += (i ? ", " : "") + fields[i].name + ": " + shown_value(p, i < v.fields().size() ? v.fields()[i] : Value::default_of(fields[i].type));
        return s + "}";
    }
    return display_string(v);
}

}  // namespace schizo::vs
