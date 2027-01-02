#include "vscript/macro.h"

#include <algorithm>
#include <utility>

namespace schizo::vs {

std::string macro_local(int use, const std::string& name) { return "#" + std::to_string(use) + ":" + name; }

std::string macro_local_of(int use, const std::string& name) {
    const std::string front = macro_local(use, {});
    return use > 0 && name.rfind(front, 0) == 0 ? name.substr(front.size()) : std::string();
}

WrittenOut write_out_macros(const Registry& reg, const Script& script, int graph, std::vector<Where>& uses,
                            const std::function<void(Where, std::string)>& error) {
    WrittenOut out;
    out.graph = script.graphs[static_cast<size_t>(graph)];
    Graph& g  = out.graph;

    const auto uses_macro = [&](const Node& n) {
        const NodeDef* d = reg.find(n.def);
        return d && d->builtin == Builtin::MacroUse;
    };
    std::vector<int> todo;
    for (const Node& n : g.nodes) {
        g.next_id = std::max(g.next_id, n.id + 1);
        if (uses_macro(n)) todo.push_back(n.id);
    }

    const auto where_of = [&](int id) {
        const auto it = out.origin.find(id);
        return it == out.origin.end() ? Where{graph, id, 0} : it->second;
    };
    // A node that only passes on what it is given: an input or output of the macro.
    const auto pass = [&](const Param& p, Type type, const Value* value, Where from) {
        Node& r = g.add("flow.reroute");
        r.targ  = type;
        if (value && !type.is_exec()) r.set_default("In", *value);
        out.origin[r.id]     = from;
        out.stands_for[r.id] = p.name;
        return r.id;
    };

    for (size_t next = 0; next < todo.size(); ++next) {
        const int   id    = todo[next];
        const Node  call  = *g.find(id);
        const Where where = where_of(id);
        int         mi    = -1;
        for (size_t i = 0; i < script.graphs.size(); ++i)
            if (script.graphs[i].kind == GraphKind::Macro && script.graphs[i].name == call.name) { mi = static_cast<int>(i); break; }
        if (mi < 0) continue;                       // the compiler says that there is none
        const Graph& m = script.graphs[static_cast<size_t>(mi)];

        bool inside_itself = false;
        for (Where w = where;; w = uses[static_cast<size_t>(w.use - 1)]) {
            inside_itself = inside_itself || w.graph == mi;
            if (w.use == 0) break;
        }
        if (inside_itself) {
            error(where, "the macro '" + m.name + "' uses itself: it would never end. A function can call itself");
            continue;
        }
        if (g.nodes.size() > 100000) {
            error(where, "the macros make this graph too large");
            return out;
        }
        uses.push_back(where);
        const int use = static_cast<int>(uses.size());

        int first = 0, last = 0;                    // the macro's Inputs and Outputs
        for (const Node& n : m.nodes) {
            const NodeDef* d = reg.find(n.def);
            if (d && d->builtin == Builtin::FnEntry) first = n.id;
            if (d && d->builtin == Builtin::FnReturn) last = n.id;
        }
        const std::vector<Link> around = g.links;
        g.remove(id);

        // What goes in. A flow pin gets two nodes, the one that uses the macro and the macro's
        // Inputs: both are places to stop at.
        std::unordered_map<std::string, int> in, into, back;      // (into: where a wire from outside goes)
        const auto type_of = [&](Type t) { return t.is_any() && !call.targ.is_none() ? filled(t, call.targ) : t.is_any() ? Type() : t; };
        for (const Param& p : m.inputs) {
            const Type type = type_of(p.type);
            if (type.is_exec()) {
                in[p.name]   = pass(p, type, nullptr, Where{mi, first, use});
                into[p.name] = pass(p, type, nullptr, where);
                g.link(into[p.name], "Out", in[p.name], "In");
            } else {
                const Value* lit = call.find_default(p.name);
                in[p.name] = into[p.name] = pass(p, type, lit ? lit : type.is_none() ? nullptr : &p.def, where);
            }
        }
        for (const Param& p : m.outputs) {
            const Type type = type_of(p.type);
            back[p.name]    = pass(p, type, type.is_none() ? nullptr : &p.def, Where{mi, last, use});
        }
        for (const Link& l : around) {
            if (l.to != id && l.from != id) continue;
            Link now = l;
            if (l.to == id) {
                const auto i = into.find(l.to_pin);
                if (i == into.end()) { error(where, "the macro '" + m.name + "' has no input '" + l.to_pin + "' (any more)"); continue; }
                now.to = i->second, now.to_pin = "In";
            }
            if (l.from == id) {
                const auto i = back.find(l.from_pin);
                if (i == back.end()) { error(where, "the macro '" + m.name + "' has no output '" + l.from_pin + "' (any more)"); continue; }
                now.from = i->second, now.from_pin = "Out";
            }
            g.links.push_back(std::move(now));
        }

        // What is in it.
        std::unordered_map<int, int> now;
        for (const Node& n : m.nodes) {
            if (n.id == first || n.id == last) continue;
            const NodeDef* d = reg.find(n.def);
            const Builtin  b = d ? d->builtin : Builtin::None;
            if (b == Builtin::Event || b == Builtin::CustomEvent || b == Builtin::FnEntry || b == Builtin::FnReturn) continue;      // (said about the macro itself)
            Node copy = n;
            copy.id   = g.next_id++;
            if (b == Builtin::LocalGet || b == Builtin::LocalSet) copy.name = macro_local(use, n.name);
            if (b == Builtin::MacroUse) todo.push_back(copy.id);
            now[n.id] = copy.id;
            out.origin[copy.id] = Where{mi, n.id, use};
            g.nodes.push_back(std::move(copy));
        }
        for (Variable v : m.locals) {
            v.name = macro_local(use, v.name);
            g.locals.push_back(std::move(v));
        }
        for (const Link& l : m.links) {
            int         from = 0, to = 0;
            std::string from_pin = l.from_pin, to_pin = l.to_pin;
            if (l.from == first) {
                if (const auto i = in.find(l.from_pin); i != in.end()) from = i->second, from_pin = "Out";
            } else if (const auto n = now.find(l.from); n != now.end()) from = n->second;
            if (l.to == last) {
                if (const auto i = back.find(l.to_pin); i != back.end()) to = i->second, to_pin = "In";
            } else if (const auto n = now.find(l.to); n != now.end()) to = n->second;
            if (from && to) g.links.push_back(Link{from, std::move(from_pin), to, std::move(to_pin)});
        }
    }
    return out;
}

}  // namespace schizo::vs
