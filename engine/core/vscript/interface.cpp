#include "vscript/interface.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>

namespace schizo::vs {

namespace {

bool same_type(const Script& a, Type x, const Script& b, Type y) {
    if (x.kind != y.kind || x.array != y.array || x.form != y.form) return false;
    if (x.kind == Kind::Enum) {
        const EnumDef *e = a.enum_of(x.element()), *f = b.enum_of(y.element());
        return e && f ? e->name == f->name : e == f;
    }
    if (x.kind == Kind::Struct) {
        const StructDef *s = a.struct_of(x.element()), *t = b.struct_of(y.element());
        return s && t ? s->name == t->name : s == t;
    }
    return x.sub == y.sub;
}

std::string shown(const Script& s, Type t) {
    const EnumDef*   e = s.enum_of(t.element());
    const StructDef* d = s.struct_of(t.element());
    return e ? e->name : d ? d->name : type_name(t);
}

bool same_list(const Script& a, const std::vector<Param>& x, const Script& b, const std::vector<Param>& y, const char* what, std::string& why) {
    for (size_t i = 0; i < x.size() || i < y.size(); ++i) {
        if (i >= y.size()) { why = std::string("the interface does not have the ") + what + " '" + x[i].name + "'"; return false; }
        if (i >= x.size()) { why = std::string("the ") + what + " '" + y[i].name + "' is missing"; return false; }
        if (!same_type(a, x[i].type, b, y[i].type)) {
            why = std::string("the ") + what + " '" + x[i].name + "' is " + shown(a, x[i].type) + ", the interface has " + shown(b, y[i].type);
            return false;
        }
    }
    return true;
}

bool same_params(const std::vector<Param>& a, const std::vector<Param>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].name != b[i].name || a[i].type != b[i].type) return false;
    return true;
}

const Node* custom_event(const Script& s, const std::string& name) {
    for (const Graph& g : s.graphs)
        for (const Node& n : g.nodes)
            if (n.def == "event.custom" && n.name == name) return &n;
    return nullptr;
}

/// Gives the pins new names and types. A wire stays when its pin is still there by name, or when
/// only the name of the pin at that place changed.
void new_pins(Graph& g, int node, bool input, std::vector<Param>& has, std::vector<Param> gets) {
    for (size_t i = 0; i < has.size(); ++i) {
        const std::string& was = has[i].name;
        bool still = false;
        for (const Param& p : gets) still = still || p.name == was;
        if (still || i >= gets.size() || gets[i].type != has[i].type) continue;
        for (Link& l : g.links) {
            if (input && l.to == node && l.to_pin == was) l.to_pin = gets[i].name;
            if (!input && l.from == node && l.from_pin == was) l.from_pin = gets[i].name;
        }
        if (Node* n = input ? g.find(node) : nullptr)
            for (auto& d : n->defaults) if (d.first == was) d.first = gets[i].name;
    }
    has = std::move(gets);
}

}  // namespace

std::string interface_name(const std::string& file) {
    const size_t slash = file.find_last_of("/\\");
    std::string  name  = slash == std::string::npos ? file : file.substr(slash + 1);
    if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot > 0) name.resize(dot);
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
}

std::vector<Promise> promises_of(const Script& s) {
    std::vector<Promise> out;
    const std::string    up = parent_name({});
    for (const Graph& g : s.graphs) {
        if (g.kind == GraphKind::Function && g.name.rfind(up, 0) != 0) out.push_back({g.name, false, g.pure, g.inputs, g.outputs});
        if (g.kind != GraphKind::Event) continue;
        for (const Node& n : g.nodes)
            if (n.def == "event.custom" && !n.name.empty() && n.name.rfind(up, 0) != 0) out.push_back({n.name, true, false, n.params, {}});
    }
    return out;
}

void take_types(const Script& from, Script& into, std::vector<Param>& params) {
    std::map<std::pair<Kind, uint16_t>, uint16_t> now;
    // (A struct can have members of types that have to come along, itself among them.)
    const std::function<void(Type&)> take = [&](Type& t) {
        if (t.sub == 0 || (t.kind != Kind::Enum && t.kind != Kind::Struct)) return;
        const auto key = std::pair(t.kind, t.sub);
        if (const auto it = now.find(key); it != now.end()) { t.sub = it->second; return; }
        if (t.kind == Kind::Enum) {
            const EnumDef* e = from.enum_of(t.element());
            if (!e) return;
            size_t at = 0;
            while (at < into.enums.size() && into.enums[at].name != e->name) ++at;
            if (at == into.enums.size()) into.enums.push_back(*e);
            t.sub = now[key] = static_cast<uint16_t>(at + 1);
            return;
        }
        const StructDef* d = from.struct_of(t.element());
        if (!d) return;
        size_t at = 0;
        while (at < into.structs.size() && into.structs[at].name != d->name) ++at;
        t.sub = now[key] = static_cast<uint16_t>(at + 1);
        if (at < into.structs.size()) return;
        into.structs.push_back(StructDef{d->name, {}});
        StructDef copy = *d;
        for (Param& p : copy.fields) retype_param(p, take);
        into.structs[at] = std::move(copy);
    };
    for (Param& p : params) retype_param(p, take);
}

Kept kept(const Script& whole, const Script& interface_script, const Promise& p, std::string& why) {
    why.clear();
    if (p.event) {
        const Node* n = custom_event(whole, p.name);
        if (!n) return Kept::Missing;
        return same_list(whole, n->params, interface_script, p.in, "parameter", why) ? Kept::Yes : Kept::Different;
    }
    const Graph* f = whole.find_function(p.name);
    if (!f) return Kept::Missing;
    return same_list(whole, f->inputs, interface_script, p.in, "input", why) && same_list(whole, f->outputs, interface_script, p.out, "output", why)
               ? Kept::Yes : Kept::Different;
}

int keep(Script& s, const Script& interface_script, const Promise& p) {
    std::vector<Param> in = p.in, out = p.out;
    take_types(interface_script, s, in);
    take_types(interface_script, s, out);
    if (p.event) {
        for (size_t i = 0; i < s.graphs.size(); ++i)
            for (Node& n : s.graphs[i].nodes)
                if (n.def == "event.custom" && n.name == p.name) {
                    new_pins(s.graphs[i], n.id, false, n.params, std::move(in));
                    return static_cast<int>(i);
                }
        size_t at = 0;
        while (at < s.graphs.size() && s.graphs[at].kind != GraphKind::Event) ++at;
        if (at == s.graphs.size()) s.add_graph(GraphKind::Event, "EventGraph");
        Graph& g = s.graphs[at];
        float  y = 60.0f;
        for (const Node& n : g.nodes) y = std::max(y, n.y + 160.0f);
        Node& n  = g.add("event.custom", 60.0f, y);
        n.name   = p.name;
        n.params = std::move(in);
        return static_cast<int>(at);
    }
    for (size_t i = 0; i < s.graphs.size(); ++i) {
        Graph& g = s.graphs[i];
        if (g.kind != GraphKind::Function || g.name != p.name) continue;
        std::vector<Param> was_in = g.inputs, was_out = g.outputs;
        for (const Node& n : g.nodes) {
            auto a = was_in, b = was_out;
            if (n.def == "fn.entry") new_pins(g, n.id, false, a, in);
            if (n.def == "fn.return") new_pins(g, n.id, true, b, out);
        }
        for (Graph& other : s.graphs)
            for (const Node& n : other.nodes) {
                if (n.def != "fn.call" || n.name != p.name) continue;
                auto a = was_in, b = was_out;
                new_pins(other, n.id, true, a, in);
                new_pins(other, n.id, false, b, out);
            }
        g.inputs  = std::move(in);
        g.outputs = std::move(out);
        return static_cast<int>(i);
    }
    Graph& g  = s.add_graph(GraphKind::Function, p.name);
    g.pure    = p.pure;
    g.inputs  = std::move(in);
    g.outputs = std::move(out);
    g.add("fn.entry", 60.0f, 80.0f);
    g.add("fn.return", 420.0f, 80.0f);
    return static_cast<int>(s.graphs.size()) - 1;
}

bool refresh_interface_pins(Script& s, const ScriptLoader& load) {
    std::map<std::string, Script> read;
    bool                          changed = false;
    for (size_t gi = 0; gi < s.graphs.size(); ++gi)
        for (size_t ni = 0; ni < s.graphs[gi].nodes.size(); ++ni) {
            Node& n = s.graphs[gi].nodes[ni];
            if (n.iface.empty()) continue;
            auto it = read.find(n.iface);
            if (it == read.end()) {
                Script i;
                if (!load || !load(n.iface, i)) i = Script{};
                it = read.emplace(n.iface, std::move(i)).first;
            }
            for (const Promise& p : promises_of(it->second)) {
                if (p.name != n.name || p.event != (n.def == "event.send")) continue;
                std::vector<Param> in = p.in, out = p.out;
                take_types(it->second, s, in);
                take_types(it->second, s, out);
                if (!same_params(n.params, in)) new_pins(s.graphs[gi], n.id, true, n.params, std::move(in)), changed = true;
                if (!same_params(n.results, out)) new_pins(s.graphs[gi], n.id, false, n.results, std::move(out)), changed = true;
            }
        }
    return changed;
}

}  // namespace schizo::vs
