#include "vscript/find.h"

#include <cctype>
#include <sstream>

namespace schizo::vs {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct Words {
    std::vector<std::string> all;
    explicit Words(const std::string& text) {
        std::istringstream in(lower(text));
        for (std::string w; in >> w;) all.push_back(w);
    }
    bool in(const std::string& text) const {
        const std::string t = lower(text);
        for (const std::string& w : all) if (t.find(w) == std::string::npos) return false;
        return !all.empty();
    }
};

}  // namespace

std::string node_label(const Registry& reg, const Node& n) {
    const NodeDef* d = reg.find(n.def);
    if (!d) return n.def;
    switch (d->builtin) {
        case Builtin::VarGet:       return "Get " + n.name;
        case Builtin::VarSet:       return "Set " + n.name;
        case Builtin::LocalGet:     return "Get local " + n.name;
        case Builtin::LocalSet:     return "Set local " + n.name;
        case Builtin::FnCall:       return "Call " + n.name;
        case Builtin::MacroUse:     return "Macro " + n.name;
        case Builtin::CallEvent:    return "Call event " + n.name;
        case Builtin::CustomEvent:  return "Event " + n.name;
        case Builtin::DispatchCall: return "Call dispatcher " + n.name;
        default:                    return n.name.empty() ? d->title : d->title + " " + n.name;
    }
}

std::vector<Found> find_in_script(const Registry& reg, const Script& s, const std::string& text) {
    std::vector<Found> out;
    const Words        words(text);
    if (words.all.empty()) return out;

    for (const Variable& v : s.variables)
        if (words.in(v.name + " " + v.tooltip + " " + v.category)) out.push_back({-1, 0, 0, "variable " + v.name + " = " + display_string(v.def)});
    for (const Dispatcher& d : s.dispatchers) if (words.in(d.name)) out.push_back({-1, 0, 0, "dispatcher " + d.name});
    for (const EnumDef& e : s.enums) {
        std::string all = e.name;
        for (const std::string& c : e.entries) all += " " + c;
        if (words.in(all)) out.push_back({-1, 0, 0, "enum " + e.name});
    }
    for (const StructDef& d : s.structs) {
        std::string all = d.name;
        for (const Param& p : d.fields) all += " " + p.name;
        if (words.in(all)) out.push_back({-1, 0, 0, "struct " + d.name});
    }
    for (std::size_t gi = 0; gi < s.graphs.size(); ++gi) {
        const Graph& g = s.graphs[gi];
        if (words.in(g.name)) out.push_back({static_cast<int>(gi), 0, 0, (g.kind == GraphKind::Function ? "function " : g.kind == GraphKind::Macro ? "macro " : "graph ") + g.name});
        for (const CommentBox& b : g.boxes) if (words.in(b.text)) out.push_back({static_cast<int>(gi), 0, b.id, "comment: " + b.text});
        for (const Node& n : g.nodes) {
            const std::string label = node_label(reg, n);
            const NodeDef*    d     = reg.find(n.def);
            std::string       all   = label + " " + (d ? d->title : n.def) + " " + n.comment, shown;
            for (const auto& [pin, value] : n.defaults) {
                const std::string one = pin + " = " + display_string(value);
                all += " " + one;
                if (shown.empty() && words.in(one)) shown = one;
            }
            for (const std::string& c : n.cases) all += " " + c;
            for (const Param& p : n.params) all += " " + p.name;
            for (const Param& p : n.results) all += " " + p.name;
            if (!words.in(all)) continue;
            if (shown.empty() && !n.comment.empty() && words.in(n.comment)) shown = n.comment;
            out.push_back({static_cast<int>(gi), n.id, 0, shown.empty() ? label : label + ": " + shown});
        }
    }
    return out;
}

std::vector<Found> find_uses(const Registry& reg, const Script& s, NameOf what, const std::string& name) {
    std::vector<Found> out;
    for (std::size_t gi = 0; gi < s.graphs.size(); ++gi)
        for (const Node& n : s.graphs[gi].nodes) {
            if (n.name != name) continue;
            const NodeDef* d = reg.find(n.def);
            const Builtin  b = d ? d->builtin : Builtin::None;
            bool           is = false;
            switch (what) {
                case NameOf::Variable:   is = b == Builtin::VarGet || b == Builtin::VarSet; break;
                case NameOf::Function:   is = b == Builtin::FnCall || b == Builtin::RemoteCall; break;
                case NameOf::Macro:      is = b == Builtin::MacroUse; break;
                case NameOf::Event:      is = b == Builtin::CustomEvent || b == Builtin::CallEvent || b == Builtin::SendEvent; break;
                case NameOf::Dispatcher: is = b == Builtin::DispatchCall || b == Builtin::DispatchBind || b == Builtin::DispatchUnbind; break;
            }
            if (is) out.push_back({static_cast<int>(gi), n.id, 0, node_label(reg, n)});
        }
    return out;
}

bool rename_param(const Registry& reg, Script& s, int graph, bool input, const std::string& from, const std::string& to) {
    if (graph < 0 || graph >= static_cast<int>(s.graphs.size()) || to.empty()) return false;
    Graph& f    = s.graphs[static_cast<std::size_t>(graph)];
    const bool macro = f.kind == GraphKind::Macro;
    if (!macro && (to == "In" || to == "Then")) return false;      // a function's flow pins are called that
    auto&  list = input ? f.inputs : f.outputs;
    Param* p    = nullptr;
    for (Param& one : list) {
        if (one.name == to) return false;
        if (one.name == from) p = &one;
    }
    if (!p) return false;
    p->name = to;
    for (Graph& g : s.graphs)
        for (Node& n : g.nodes) {
            const NodeDef* d    = reg.find(n.def);
            const Builtin  b    = d ? d->builtin : Builtin::None;
            const bool     call = b == (macro ? Builtin::MacroUse : Builtin::FnCall) && n.name == f.name;
            const bool     own  = &g == &f && b == (input ? Builtin::FnEntry : Builtin::FnReturn);
            if (!call && !own) continue;
            const bool in_pin = call == input;      // handed in at the call, comes out of the entry
            for (Link& l : g.links) {
                if (in_pin && l.to == n.id && l.to_pin == from) l.to_pin = to;
                if (!in_pin && l.from == n.id && l.from_pin == from) l.from_pin = to;
            }
            if (in_pin) for (auto& one : n.defaults) if (one.first == from) one.first = to;
        }
    return true;
}

}  // namespace schizo::vs
