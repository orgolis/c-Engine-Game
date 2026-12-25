#include "old_logic_graph.h"

#include "vscript/value.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

using namespace schizo::vs;

// What the old file has a node as. The numbers are in the files.
enum Old : int {
    OnStart = 0, OnEvent = 1, OnKey = 2, OnKeyUp = 3, OnTick = 4, OnFlag = 5,
    EmitEvent = 100, SetFlag = 101, Log = 102, ClearFlag = 103, ToggleFlag = 104, SetVar = 105,
    Branch = 200, DoOnce = 201, Delay = 202,
    LiteralBool = 300, LiteralInt = 301, LiteralFloat = 302, LiteralString = 303, GetVar = 310,
    Add = 320, Sub = 321, Mul = 322, Div = 323, Compare = 330, And = 331, Or = 332, Not = 333,
};
bool is_event(int k) { return k < 100; }
bool is_data(int k) { return k >= 300; }

struct OldNode {
    int         id = 0, kind = 0;
    float       x = 0.0f, y = 0.0f;
    std::string a, b;   // its two text fields
};
struct OldLink { int from = 0, to = 0, from_pin = 0, to_pin = 0; };

struct OldGraph {
    std::vector<OldNode> nodes;
    std::vector<OldLink> links;
    std::vector<std::pair<std::string, Value>> variables;

    const OldNode* find(int id) const {
        for (const OldNode& n : nodes) if (n.id == id) return &n;
        return nullptr;
    }
    /// The data node wired into this input, or null.
    const OldNode* wired(int node, int slot) const {
        for (const OldLink& l : links)
            if (l.to == node && l.to_pin == slot && slot != 0) return find(l.from);
        return nullptr;
    }
};

float to_float(const std::string& s) {
    const float f = static_cast<float>(std::atof(s.c_str()));
    return std::isfinite(f) ? f : 0.0f;
}

OldGraph read(const std::string& text) {
    OldGraph g;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> f;
        for (size_t p = 0; p <= line.size();) {
            const size_t t = std::min(line.find('\t', p), line.size());
            f.push_back(line.substr(p, t - p));
            p = t + 1;
        }
        const auto num = [&](size_t i) { return i < f.size() ? std::atoi(f[i].c_str()) : 0; };
        if (f[0] == "N" && f.size() >= 6) {
            g.nodes.push_back({num(1), num(2), to_float(f[3]), to_float(f[4]), f[5], f.size() > 6 ? f[6] : std::string()});
        } else if (f[0] == "L" && f.size() >= 3) {
            g.links.push_back({num(1), num(2), num(3), num(4)});
        } else if (f[0] == "V" && f.size() >= 6) {
            const int type = num(2);
            g.variables.push_back({f[1], type == 0 ? Value::boolean(num(3) != 0) : type == 1 ? Value::integer(num(3))
                                         : type == 2 ? Value::number(to_float(f[4])) : Value::string(f[5])});
        }
    }
    return g;
}

// The old graph turned every type into every other when a wire asked for it.
Value turned(const Value& v, Type to) {
    if (v.type == to) return v;
    if (v.type == kString) {
        const std::string& s = v.str();
        if (to == kBool) return Value::boolean(!s.empty() && s != "0" && s != "false");
        if (to == kInt) return Value::integer(std::atoi(s.c_str()));
        return Value::number(to_float(s));
    }
    if (to == kBool) return Value::boolean(v.type == kFloat ? v.u.f != 0.0 : v.u.i != 0);
    Value out;
    convert(v, to, out);
    return out;
}

/// "key", ">= 3" -> which compare node, and with what. Nothing is "== 1".
std::pair<std::string, int> condition(const std::string& text) {
    static const std::pair<const char*, const char*> ops[] = {{">=", "math.greater_equal"}, {"<=", "math.less_equal"},
        {"==", "math.equal"}, {"!=", "math.not_equal"}, {">", "math.greater"}, {"<", "math.less"}};
    std::string c = text.substr(std::min(text.find_first_not_of(" \t"), text.size()));
    std::string id = "math.equal";
    for (const auto& [op, node] : ops)
        if (c.rfind(op, 0) == 0) { id = node; c = c.substr(std::string(op).size()); break; }
    return {id, c.empty() ? 1 : std::atoi(c.c_str())};
}

class Converter {
public:
    Converter(OldGraph g, Script& out) : old_(std::move(g)), script_(out), graph_(out.add_graph(GraphKind::Event, "EventGraph")) {}

    void run() {
        make_variables();
        drop_loops();
        for (const OldNode& n : old_.nodes)
            if (!is_event(n.kind) && !is_data(n.kind)) make_step(n);
        for (const OldNode& n : old_.nodes)
            if (!is_event(n.kind) && !is_data(n.kind) && steps_.count(n.id)) lead_on(steps_[n.id].out, steps_[n.id].out_pin, targets(n.id), n);
        make_events();
    }

private:
    struct Step { int in = 0, out = 0; const char* out_pin = "Then"; };
    /// What feeds an input: a fixed value, or a pin.
    struct Source { Type type = kInt; Value fixed = Value::integer(0); int node = 0; const char* pin = "Result"; };

    int add(const char* def, const OldNode& at, float dx = 0.0f, float dy = 0.0f) {
        return graph_.add(def, at.x * 1.4f + dx, at.y * 1.4f + dy).id;
    }

    // ---- variables: one type each now; the widest of all that were written into it.
    static Type wider(Type a, Type b) {
        if (a == kString || b == kString) return kString;
        if (a == kFloat || b == kFloat) return kFloat;
        return a == kInt || b == kInt ? kInt : kBool;
    }
    Type type_of(const OldNode* n, int depth = 0) const {
        if (n == nullptr || depth > 64) return kInt;
        switch (n->kind) {
            case LiteralBool: case Compare: case And: case Or: case Not: return kBool;
            case LiteralFloat: return kFloat;
            case LiteralString: return kString;
            case GetVar: { const auto it = types_.find(n->a); return it != types_.end() ? it->second : kInt; }
            case Add: case Sub: case Mul: case Div:
                return type_of(old_.wired(n->id, 1), depth + 1) == kFloat || type_of(old_.wired(n->id, 2), depth + 1) == kFloat ? kFloat : kInt;
            default: return kInt;
        }
    }
    void make_variables() {
        for (const auto& [name, value] : old_.variables) types_.insert({name, value.type});
        for (bool more = true; more;) {
            more = false;
            for (const OldNode& n : old_.nodes) {
                if ((n.kind != SetVar && n.kind != GetVar) || n.a.empty()) continue;
                const Type now = n.kind == SetVar ? type_of(old_.wired(n.id, 1)) : kInt;
                const auto [it, fresh] = types_.insert({n.a, now});
                if (fresh) more = true;
                else if (n.kind == SetVar && wider(it->second, now) != it->second) { it->second = wider(it->second, now); more = true; }
            }
        }
        for (const auto& [name, value] : old_.variables)
            if (!script_.find_variable(name)) script_.add_variable(name, types_[name], turned(value, types_[name]));
        for (const auto& [name, type] : types_)
            if (!script_.find_variable(name)) script_.add_variable(name, type);
    }

    // ---- values
    Source source(const OldNode* n) {
        if (n == nullptr || !is_data(n->kind)) return {};
        if (const auto it = made_.find(n->id); it != made_.end()) return it->second;   // also what it asks itself for: 0
        made_[n->id] = {};
        Source s;
        const auto node = [&](const char* def, Type type) {
            s.type = type;
            s.node = add(def, *n);
        };
        const auto pair = [&](Type wanted) {
            feed(s.node, "A", old_.wired(n->id, 1), wanted, *n);
            feed(s.node, "B", old_.wired(n->id, 2), wanted, *n);
        };
        switch (n->kind) {
            case LiteralBool:   s.fixed = Value::boolean(std::atoi(n->a.c_str()) != 0 || n->a == "true"); break;
            case LiteralInt:    s.fixed = Value::integer(std::atoi(n->a.c_str())); break;
            case LiteralFloat:  s.fixed = Value::number(to_float(n->a)); break;
            case LiteralString: s.fixed = Value::string(n->a); break;
            case GetVar:
                if (n->a.empty()) break;
                node("var.get", types_[n->a]);
                s.pin = "Value";
                graph_.find(s.node)->name = n->a;
                break;
            case Add: case Sub: case Mul: case Div: {
                node(n->kind == Add ? "math.add" : n->kind == Sub ? "math.sub" : n->kind == Mul ? "math.mul" : "math.div", type_of(n));
                graph_.find(s.node)->targ = s.type;
                pair(s.type);
                break;
            }
            case Compare: {
                const Type both = type_of(old_.wired(n->id, 1)) == kString || type_of(old_.wired(n->id, 2)) == kString ? kString : kFloat;
                std::string def = condition(n->b).first;
                if (both == kString && def != "math.not_equal") def = "math.equal";
                node(def.c_str(), kBool);
                graph_.find(s.node)->targ = both;
                pair(both);
                break;
            }
            case And: node("bool.and", kBool); pair(kBool); break;
            case Or:  node("bool.or", kBool); pair(kBool); break;
            case Not: node("bool.not", kBool); feed(s.node, "A", old_.wired(n->id, 1), kBool, *n); break;
            default: break;
        }
        if (s.node == 0) s.type = s.fixed.type;
        return made_[n->id] = s;
    }
    /// The input `pin` of a new node gets what the old node `from` gives, as `wanted`.
    void feed(int to, const std::string& pin, const OldNode* from, Type wanted, const OldNode& at) {
        const Source s = source(from);
        if (s.node == 0) {
            graph_.find(to)->set_default(pin, turned(s.fixed, wanted));
        } else if (wanted == kBool && s.type != kBool) {
            // A number that is not 0; a text that is not empty, "0" or "false".
            std::vector<int> all;
            for (const char* no : s.type == kString ? std::vector<const char*>{"", "0", "false"} : std::vector<const char*>{"0"}) {
                const int differs = add("math.not_equal", at, -180.0f, 60.0f + 50.0f * float(all.size()));
                graph_.find(differs)->targ = s.type;
                graph_.link(s.node, s.pin, differs, "A");
                graph_.find(differs)->set_default("B", turned(Value::string(no), s.type));
                all.push_back(differs);
            }
            while (all.size() > 1) {
                const int both = add("bool.and", at, -90.0f, 60.0f);
                graph_.link(all[all.size() - 2], "Result", both, "A");
                graph_.link(all.back(), "Result", both, "B");
                all.resize(all.size() - 2);
                all.push_back(both);
            }
            graph_.link(all[0], "Result", to, pin);
        } else if (s.type == kString && wanted != kString) {
            const int number = add(wanted == kInt ? "string.to_int" : "string.to_float", at, -160.0f, 60.0f);
            graph_.link(s.node, s.pin, number, "A");
            graph_.link(number, "Result", to, pin);
        } else {
            graph_.link(s.node, s.pin, to, pin);
        }
    }

    // ---- steps
    void make_step(const OldNode& n) {
        Step s;
        const auto step = [&](const char* def) { s.in = s.out = add(def, n); };
        const auto text = [&](const char* pin, const std::string& typed) {
            if (const OldNode* from = old_.wired(n.id, 1)) feed(s.in, pin, from, kString, n);
            else graph_.find(s.in)->set_default(pin, Value::string(typed));
        };
        switch (n.kind) {
            case EmitEvent: step("world.emit_event"); text("Name", n.a); break;
            case Log:       step("print"); text("Text", n.a); break;
            case SetFlag: case ClearFlag:
                step("world.set_flag");
                graph_.find(s.in)->set_default("Key", Value::string(n.a));
                if (const OldNode* from = n.kind == SetFlag ? old_.wired(n.id, 1) : nullptr) feed(s.in, "Value", from, kInt, n);
                else graph_.find(s.in)->set_default("Value", Value::integer(n.kind == ClearFlag ? 0 : n.b.empty() ? 1 : std::atoi(n.b.c_str())));
                break;
            case ToggleFlag:
                step("world.toggle_flag");
                graph_.find(s.in)->set_default("Key", Value::string(n.a));
                break;
            case SetVar:
                if (n.a.empty()) { step("flow.sequence"); s.out_pin = "Then 0"; break; }   // it did nothing
                step("var.set");
                graph_.find(s.in)->name = n.a;
                if (const OldNode* from = old_.wired(n.id, 1)) feed(s.in, "Value", from, types_[n.a], n);
                else graph_.find(s.in)->set_default("Value", turned(Value::integer(std::atoi(n.b.c_str())), types_[n.a]));
                break;
            case Branch:
                step("flow.branch");
                s.out_pin = "True";
                if (const OldNode* from = old_.wired(n.id, 1)) {
                    feed(s.in, "Condition", from, kBool, n);
                } else {
                    const auto [def, value] = condition(n.b);
                    const int flag = add("world.get_flag", n, -360.0f, 70.0f), test = add(def.c_str(), n, -170.0f, 70.0f);
                    graph_.find(flag)->set_default("Key", Value::string(n.a));
                    graph_.find(test)->targ = kInt;
                    graph_.find(test)->set_default("B", Value::integer(value));
                    graph_.link(flag, "Value", test, "A");
                    graph_.link(test, "Result", s.in, "Condition");
                }
                break;
            case DoOnce: step("flow.do_once"); s.out_pin = "Completed"; break;
            case Delay:
                step("flow.delay");
                s.out_pin = "Completed";
                graph_.find(s.in)->set_default("Duration", Value::number(std::max(0.0f, to_float(n.a))));
                break;
            default: return;   // of a version this one does not know
        }
        steps_[n.id] = s;
    }

    /// What runs after an old node, in its order.
    std::vector<int> targets(int id) const {
        std::vector<int> out;
        for (const OldLink& l : old_.links)
            if (l.from == id && l.from_pin == 0 && l.to_pin == 0 && steps_.count(l.to) && std::find(out.begin(), out.end(), l.to) == out.end())
                out.push_back(l.to);
        return out;
    }
    /// One flow output goes to one node; to several through a Sequence.
    void lead_on(int from, const std::string& pin, const std::vector<int>& to, const OldNode& at) {
        if (to.size() == 1) graph_.link(from, pin, steps_[to[0]].in, "In");
        if (to.size() < 2) return;
        const int all = add("flow.sequence", at, 190.0f, 0.0f);
        graph_.find(all)->extra = static_cast<int>(to.size());
        graph_.link(from, pin, all, "In");
        for (size_t i = 0; i < to.size(); ++i) graph_.link(all, "Then " + std::to_string(i), steps_[to[i]].in, "In");
    }

    /// A wire back to a node that is just running did nothing. Now it would run
    /// for ever. Past a Delay the run is a new one, there a loop may stay.
    void drop_loops() {
        std::set<int> done, open;
        const auto visit = [&](auto&& self, int id) -> void {
            open.insert(id);
            const OldNode* n = old_.find(id);
            if (n != nullptr && n->kind != Delay)
                for (size_t i = 0; i < old_.links.size(); ++i) {
                    const OldLink l = old_.links[i];
                    if (l.from != id || l.from_pin != 0 || l.to_pin != 0) continue;
                    if (open.count(l.to)) old_.links[i].from = -1;
                    else if (!done.count(l.to)) self(self, l.to);
                }
            open.erase(id);
            done.insert(id);
        };
        for (const OldNode& n : old_.nodes) if (!done.count(n.id)) visit(visit, n.id);
    }

    void make_events() {
        // Two nodes for the same event become one that does both, in their order.
        struct Event { const OldNode* at; std::vector<int> to; };
        std::vector<std::pair<std::pair<std::string, std::string>, Event>> events;
        for (const OldNode& n : old_.nodes) {
            if (!is_event(n.kind)) continue;
            std::pair<std::string, std::string> key;
            switch (n.kind) {
                case OnStart: key = {"event.begin_play", ""}; break;
                case OnEvent: key = {"event.gameplay", n.a}; break;
                case OnKey:   key = {"event.key_pressed", key_name(n.a)}; break;
                case OnKeyUp: key = {"event.key_released", key_name(n.a)}; break;
                case OnTick: {
                    char b[32];
                    std::snprintf(b, sizeof b, "%g", static_cast<double>(std::max(0.05f, to_float(n.a))));
                    key = {"event.every", b};
                    break;
                }
                case OnFlag: {
                    const std::string c = n.b.substr(std::min(n.b.find_first_not_of(" \t"), n.b.size()));
                    const bool op = !c.empty() && std::string("=!<>").find(c[0]) != std::string::npos;
                    key = {"event.flag", n.a + (c.empty() ? " == 1" : op ? " " + c : " == " + c)};
                    break;
                }
                default: continue;
            }
            if (n.kind != OnStart && n.a.empty() && n.kind != OnTick) continue;   // it never ran
            auto it = std::find_if(events.begin(), events.end(), [&](const auto& e) { return e.first == key; });
            if (it == events.end()) it = events.insert(events.end(), {key, Event{&n, {}}});
            for (const int t : targets(n.id))
                if (std::find(it->second.to.begin(), it->second.to.end(), t) == it->second.to.end()) it->second.to.push_back(t);
        }
        for (const auto& [key, e] : events) {
            const int id = add(key.first.c_str(), *e.at);
            graph_.find(id)->name = key.second;
            lead_on(id, "Then", e.to, *e.at);
        }
    }
    static std::string key_name(const std::string& code) {
        const int k = std::atoi(code.c_str());
        if (k == 32) return "Space";
        if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9')) return std::string(1, static_cast<char>(k));
        return code;
    }

    OldGraph                    old_;
    Script&                     script_;
    Graph&                      graph_;
    std::map<std::string, Type> types_;
    std::map<int, Source>       made_;
    std::map<int, Step>         steps_;
};

}  // namespace

bool script_from_old_logic(const std::string& text, const std::string& name, Script& out) {
    OldGraph g = read(text);
    if (g.nodes.empty()) return false;
    out = Script{};
    out.name = name;
    Converter(std::move(g), out).run();
    return true;
}

}  // namespace schizo::editor
