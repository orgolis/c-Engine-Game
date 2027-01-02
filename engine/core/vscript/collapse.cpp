#include "vscript/collapse.h"

#include "vscript/find.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <utility>

namespace schizo::vs {

namespace {

using PinOf = std::pair<int, std::string>;   // a node and the name of its pin

/// How a way through the nodes ends: it goes on outside, it ends here, or it comes back to
/// where it has been (then the other ways decide).
enum class End { Leaves, Stops, Back, Mixed };

End either(End a, End b) { return a == End::Back ? b : b == End::Back || a == b ? a : End::Mixed; }

struct Work {
    const Registry& reg;
    const Script&   whole;
    const Graph&    g;
    std::set<int>   in;
    std::map<int, Shape> shapes;
    std::map<int, End>   known;

    bool inside(int node) const { return in.count(node) != 0; }
    const Pin* pin(int node, const std::string& name, bool input) const {
        const auto s = shapes.find(node);
        const int  i = s == shapes.end() ? -1 : s->second.find(name, input);
        return i < 0 ? nullptr : &s->second.pins[static_cast<std::size_t>(i)];
    }
    bool flow(const Link& l) const {
        const Pin* p = pin(l.from, l.from_pin, false);
        return p && p->type.is_exec();
    }

    End of_output(int node, const std::string& name) {
        for (const Link& l : g.links)
            if (l.from == node && l.from_pin == name) return inside(l.to) ? of_node(l.to, l.to_pin) : End::Leaves;
        return End::Stops;
    }
    End of_node(int node, const std::string& by) {
        const Shape&             s = shapes.at(node);
        std::vector<std::string> outs;
        for (const Pin& p : s.pins) if (!p.input && p.type.is_exec()) outs.push_back(p.name);
        // Reset, Open and the like do not go on.
        const Builtin b = s.def->builtin;
        if ((b == Builtin::DoOnce || b == Builtin::DoN || b == Builtin::MultiGate) && by == "Reset") return End::Stops;
        if (b == Builtin::Gate && by != "Enter") return End::Stops;
        if (by == "Break") return End::Back;
        if (const auto k = known.find(node); k != known.end()) return k->second;
        known[node] = End::Back;      // while it is looked at
        End all = End::Back;
        const bool in_turn = b == Builtin::Sequence || b == Builtin::ForLoop || b == Builtin::ForLoopBreak || b == Builtin::ForEach ||
                             b == Builtin::ForEachBreak || b == Builtin::While;
        if (in_turn) {
            // One after the other: only the last may go on outside.
            for (std::size_t i = 0; i + 1 < outs.size(); ++i) {
                const End e = of_output(node, outs[i]);
                if (e == End::Leaves || e == End::Mixed) all = End::Mixed;
            }
            if (all != End::Mixed && !outs.empty()) all = of_output(node, outs.back());
        } else {
            for (const std::string& o : outs) all = either(all, of_output(node, o));
            if (outs.empty()) all = End::Stops;
            // These may also let nothing through.
            if (b == Builtin::DoOnce || b == Builtin::DoN || b == Builtin::Gate || b == Builtin::MultiGate) all = either(all, End::Stops);
        }
        return known[node] = all;
    }

    /// Whether a value worked out without flow reads one of `names`.
    bool reads(int node, const std::set<std::string>& names) const {
        const auto s = shapes.find(node);
        if (s == shapes.end() || !s->second.pure) return false;
        const Node* n = g.find(node);
        if (s->second.def->builtin == Builtin::VarGet && n && names.count(n->name)) return true;
        for (const Link& l : g.links) if (l.to == node && reads(l.from, names)) return true;
        return false;
    }
};

}  // namespace

Collapsed collapse_to_function(const Registry& reg, const Script& whole, Script& script, int graph, const std::vector<int>& nodes,
                               const std::string& wanted) {
    Collapsed out;
    const auto no = [&](std::string why) { out.why = std::move(why); return out; };
    if (graph < 0 || graph >= static_cast<int>(script.graphs.size())) return no("there is no such graph");
    const Graph was = script.graphs[static_cast<std::size_t>(graph)];
    Work        w{reg, whole, was, {}, {}, {}};
    for (const int id : nodes) if (was.find(id)) w.in.insert(id);
    if (w.in.empty()) return no("select the nodes first");

    for (const Node& n : was.nodes) {
        Shape       s;
        std::string why;
        const bool  ok = shape_of(reg, whole, was, n, s, &why);
        if (!ok && w.inside(n.id)) return no(node_label(reg, n) + ": " + why);
        if (ok) w.shapes.emplace(n.id, std::move(s));
    }
    bool                  has_flow = false;
    std::set<std::string> written;
    for (const int id : w.in) {
        const Node&  n = *was.find(id);
        const Shape& s = w.shapes.at(id);
        const auto   b = s.def->builtin;
        bool in_flow = false, out_flow = false;
        for (const Pin& p : s.pins) if (p.type.is_exec()) (p.input ? in_flow : out_flow) = true;
        if (b == Builtin::FnEntry || b == Builtin::FnReturn) return no("the function's own entry and return stay where they are");
        if (out_flow && !in_flow) return no("\"" + node_label(reg, n) + "\" starts a flow: an event cannot be in a function. Leave it out of the selection");
        if (s.def->latent) return no("\"" + s.def->title + "\" waits, and a function cannot wait. Leave it out of the selection");
        if (b == Builtin::LocalGet || b == Builtin::LocalSet) return no("\"" + n.name + "\" belongs to this function alone: another one cannot use it");
        if (b == Builtin::VarSet) written.insert(n.name);
        has_flow = has_flow || in_flow;
    }

    // ---- where the flow comes in and goes out
    std::set<PinOf>    enters, leaves;
    std::vector<Link>  from_outside, to_outside;
    for (const Link& l : was.links) {
        const bool a = w.inside(l.from), b = w.inside(l.to);
        if (a == b) continue;
        (a ? to_outside : from_outside).push_back(l);
        if (!w.flow(l)) continue;
        if (b) enters.insert({l.to, l.to_pin});
        else leaves.insert({l.to, l.to_pin});
    }
    if (enters.size() > 1) return no("the flow comes in at more than one place. A function has one beginning");
    if (leaves.size() > 1) return no("the flow goes on at different places. A function has one way out: take the nodes up to where the ways meet, or only one of the ways");
    PinOf begin{0, {}};
    if (!enters.empty()) begin = *enters.begin();
    else if (has_flow) {
        for (const int id : w.in) {
            bool reached = false;
            for (const Link& l : was.links) reached = reached || (l.to == id && w.flow(l));
            if (reached) continue;
            for (const Pin& p : w.shapes.at(id).pins)
                if (p.input && p.type.is_exec()) {
                    if (begin.first) return no("two of the nodes could be the beginning. A function has one");
                    begin = {id, p.name};
                    break;
                }
        }
        if (!begin.first) return no("none of the nodes is the beginning");
    }
    if (!leaves.empty() && w.of_node(begin.first, begin.second) != End::Leaves)
        return no("one of the ways through these nodes ends here while another goes on. After a function the flow always goes on: take the node it goes on to as well, or leave the other way out");

    // ---- what it is handed, what it gives back
    Graph f;
    f.kind    = GraphKind::Function;
    f.pure    = !has_flow;
    f.next_id = was.next_id;
    for (int i = 1;; ++i) {
        f.name = i == 1 ? wanted : wanted + std::to_string(i);
        if (!f.name.empty() && !whole.find_graph(f.name) && !script.find_graph(f.name)) break;
    }
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const Node& n : was.nodes)
        if (w.inside(n.id)) {
            f.nodes.push_back(n);
            x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x), y1 = std::max(y1, n.y);
        }
    for (const Link& l : was.links) if (w.inside(l.from) && w.inside(l.to)) f.links.push_back(l);
    const int entry = f.add("fn.entry", x0 - 260.0f, y0).id;
    const int back  = f.add("fn.return", x1 + 320.0f, y0).id;

    std::set<std::string> names_in{"In", "Then"}, names_out{"In", "Then"};
    const auto            own_name = [](std::set<std::string>& taken, const std::string& like) {
        std::string name = like.empty() ? "Value" : like;
        for (int i = 2; !taken.insert(name).second; ++i) name = (like.empty() ? "Value" : like) + " " + std::to_string(i);
        return name;
    };
    const auto called = [&](int node, const std::string& pin) {      // a variable's value is called like the variable
        const Node*  n = was.find(node);
        const auto   b = w.shapes.at(node).def->builtin;
        return n && (b == Builtin::VarGet || b == Builtin::VarSet) ? n->name : pin;
    };

    std::map<PinOf, std::string> handed, given;
    std::map<int, int>           taken_along;      // values that have to be worked out inside: the node there
    // A value read from a variable these nodes change has to be read again each time: what
    // works it out is copied into the function instead of handing it over once.
    const auto take_along = [&](const auto& self, int node) -> int {
        if (const auto t = taken_along.find(node); t != taken_along.end()) return t->second;
        Node copy = *was.find(node);
        copy.id   = f.next_id++;
        const int id = copy.id;
        taken_along[node] = id;
        f.nodes.push_back(std::move(copy));
        for (const Link& l : was.links) {
            if (l.to != node) continue;
            if (w.inside(l.from)) f.link(l.from, l.from_pin, id, l.to_pin);
            else if (w.shapes.count(l.from) && w.shapes.at(l.from).pure) f.link(self(self, l.from), l.from_pin, id, l.to_pin);
            else {
                auto& name = handed[{l.from, l.from_pin}];
                if (name.empty()) {
                    name = own_name(names_in, called(l.from, l.from_pin));
                    const Pin* p = w.pin(l.from, l.from_pin, false);
                    f.inputs.push_back({name, p ? p->type : kFloat, Value::default_of(p ? p->type : kFloat)});
                }
                f.link(entry, name, id, l.to_pin);
            }
        }
        return id;
    };
    for (const Link& l : from_outside) {
        if (w.flow(l)) continue;
        const Pin* p = w.pin(l.from, l.from_pin, false);
        if (!p) continue;                          // a wire from a node that is broken anyway
        if (w.reads(l.from, written)) {
            f.link(take_along(take_along, l.from), l.from_pin, l.to, l.to_pin);
            continue;
        }
        Type type = p->type;
        if (const Pin* q = type.is_any() ? w.pin(l.to, l.to_pin, true) : nullptr) type = q->type;
        if (type.is_any()) return no("the type of \"" + l.from_pin + "\" is not known yet. Wire it up first");
        auto& name = handed[{l.from, l.from_pin}];
        if (name.empty()) {
            const std::string like = called(l.from, l.from_pin);
            name = own_name(names_in, like == "Result" || like == "Value" || like == "Out" ? l.to_pin : like);
            f.inputs.push_back({name, type, Value::default_of(type)});
        }
        f.link(entry, name, l.to, l.to_pin);
    }
    for (const Link& l : to_outside) {
        if (w.flow(l)) continue;
        const Pin* p = w.pin(l.from, l.from_pin, false);
        if (!p) continue;
        Type type = p->type;
        if (const Pin* q = type.is_any() ? w.pin(l.to, l.to_pin, true) : nullptr) type = q->type;
        if (type.is_any()) return no("the type of \"" + l.from_pin + "\" is not known yet. Wire it up first");
        if (has_flow && leaves.empty()) return no("something outside uses a value from these nodes, but the flow does not go on there. Take that in as well");
        auto& name = given[{l.from, l.from_pin}];
        if (!name.empty()) continue;
        name = own_name(names_out, called(l.from, l.from_pin));
        f.outputs.push_back({name, type, Value::default_of(type)});
        f.link(l.from, l.from_pin, back, name);
    }
    if (!has_flow && f.outputs.empty()) return no("nothing uses what these nodes work out");
    if (has_flow) f.link(entry, "Then", begin.first, begin.second);
    for (const Link& l : to_outside) if (w.flow(l)) f.link(l.from, l.from_pin, back, "In");

    // ---- the call in their place
    Graph  g = was;
    Node&  c = g.add("fn.call", (x0 + x1) * 0.5f, (y0 + y1) * 0.5f);
    c.name   = f.name;
    const int call = c.id;
    for (const int id : w.in) g.remove(id);
    for (const Link& l : from_outside) {
        if (w.flow(l)) g.link(l.from, l.from_pin, call, "In");
        else if (const auto h = handed.find({l.from, l.from_pin}); h != handed.end()) g.link(l.from, l.from_pin, call, h->second);
    }
    for (const auto& [from, name] : handed) g.link(from.first, from.second, call, name);      // (also what only the copies use)
    for (const Link& l : to_outside) {
        if (w.flow(l)) g.link(call, "Then", l.to, l.to_pin);
        else if (const auto h = given.find({l.from, l.from_pin}); h != given.end()) g.link(call, h->second, l.to, l.to_pin);
    }
    // What was only there for these nodes and is worked out inside now.
    for (bool again = true; again;) {
        again = false;
        for (const auto& [node, copy] : taken_along) {
            (void)copy;
            if (g.find(node) && std::none_of(g.links.begin(), g.links.end(), [&, id = node](const Link& l) { return l.from == id; })) {
                g.remove(node);
                again = true;
            }
        }
    }
    script.graphs[static_cast<std::size_t>(graph)] = std::move(g);
    script.graphs.push_back(std::move(f));
    out.function = static_cast<int>(script.graphs.size()) - 1;
    out.call     = call;
    return out;
}

Collapsed collapse_to_macro(const Registry& reg, const Script& whole, Script& script, int graph, const std::vector<int>& nodes,
                            const std::string& wanted) {
    Collapsed out;
    const auto no = [&](std::string why) { out.why = std::move(why); return out; };
    if (graph < 0 || graph >= static_cast<int>(script.graphs.size())) return no("there is no such graph");
    const Graph was = script.graphs[static_cast<std::size_t>(graph)];
    Work        w{reg, whole, was, {}, {}, {}};
    for (const int id : nodes) if (was.find(id)) w.in.insert(id);
    if (w.in.empty()) return no("select the nodes first");
    for (const Node& n : was.nodes) {
        Shape       s;
        std::string why;
        const bool  ok = shape_of(reg, whole, was, n, s, &why);
        if (!ok && w.inside(n.id)) return no(node_label(reg, n) + ": " + why);
        if (ok) w.shapes.emplace(n.id, std::move(s));
    }
    Graph m;
    m.kind    = GraphKind::Macro;
    m.next_id = was.next_id;
    for (int i = 1;; ++i) {
        m.name = i == 1 ? wanted : wanted + std::to_string(i);
        if (!m.name.empty() && !whole.find_graph(m.name) && !script.find_graph(m.name)) break;
    }
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const Node& n : was.nodes) {
        if (!w.inside(n.id)) continue;
        const Builtin b = w.shapes.at(n.id).def->builtin;
        if (b == Builtin::FnEntry || b == Builtin::FnReturn) return no("the graph's own beginning and end stay where they are");
        if (b == Builtin::Event || b == Builtin::CustomEvent) return no("\"" + node_label(reg, n) + "\" is an event: it cannot be in a macro. Leave it out of the selection");
        if (b == Builtin::LocalGet || b == Builtin::LocalSet) return no("\"" + n.name + "\" belongs to this graph alone: a macro cannot use it");
        m.nodes.push_back(n);
        x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x), y1 = std::max(y1, n.y);
    }
    for (const Link& l : was.links) if (w.inside(l.from) && w.inside(l.to)) m.links.push_back(l);
    const int first = m.add("fn.entry", x0 - 260.0f, y0).id;
    const int last  = m.add("fn.return", x1 + 320.0f, y0).id;

    // One pin for every place the flow comes in at, every value from outside, and the same outwards.
    std::set<std::string> names_in, names_out;
    const auto            own_name = [](std::set<std::string>& taken, const std::string& like) {
        std::string name = like;
        for (int i = 2; !taken.insert(name).second; ++i) name = like + " " + std::to_string(i);
        return name;
    };
    const auto called = [&](int node, const std::string& pin) {
        const Node*  n = was.find(node);
        const auto   b = w.shapes.at(node).def->builtin;
        return n && (b == Builtin::VarGet || b == Builtin::VarSet) && pin == "Value" ? n->name : pin;
    };
    std::map<PinOf, std::string> in, back;      // by the pin inside (flow in), by the pin outside (values in), by the pin inside (out)
    std::vector<Link>            around;        // the wires of the node that uses it
    for (const Link& l : was.links) {
        const bool a = w.inside(l.from), b = w.inside(l.to);
        if (a == b) continue;
        const Pin* p = w.pin(l.from, l.from_pin, false);
        const Pin* q = w.pin(l.to, l.to_pin, true);
        if (!p || !q) continue;
        const Type type = p->type.is_any() ? q->type : p->type;
        if (type.is_any()) return no("the type of \"" + l.from_pin + "\" is not known yet. Wire it up first");
        if (b) {
            auto& name = in[type.is_exec() ? PinOf{l.to, l.to_pin} : PinOf{l.from, l.from_pin}];
            if (name.empty()) {
                const std::string like = type.is_exec() ? l.to_pin : called(l.from, l.from_pin);
                name = own_name(names_in, like == "Result" || like == "Value" || like == "Out" ? l.to_pin : like);
                m.inputs.push_back({name, type, Value::default_of(type)});
            }
            m.link(first, name, l.to, l.to_pin);
            around.push_back({l.from, l.from_pin, 0, name});
        } else {
            auto& name = back[{l.from, l.from_pin}];
            if (name.empty()) {
                name = own_name(names_out, called(l.from, l.from_pin));
                m.outputs.push_back({name, type, Value::default_of(type)});
                m.link(l.from, l.from_pin, last, name);
            }
            around.push_back({0, name, l.to, l.to_pin});
        }
    }
    Graph g = was;
    Node& c = g.add("macro.use", (x0 + x1) * 0.5f, (y0 + y1) * 0.5f);
    c.name  = m.name;
    const int use = c.id;
    for (const int id : w.in) g.remove(id);
    for (const Link& l : around) g.link(l.from ? l.from : use, l.from_pin, l.to ? l.to : use, l.to_pin);
    script.graphs[static_cast<std::size_t>(graph)] = std::move(g);
    script.graphs.push_back(std::move(m));
    out.function = static_cast<int>(script.graphs.size()) - 1;
    out.call     = use;
    return out;
}

}  // namespace schizo::vs
