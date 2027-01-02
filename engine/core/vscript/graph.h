#pragma once

// ============================================================================
// vscript/graph.h -- what an author builds: a script of graphs of nodes.
// ============================================================================
//
// A Script is the asset. It owns variables and graphs:
//   - event graphs: nodes wired from event nodes (Begin Play, Tick, custom
//     events). All event graphs of a script compile into one unit that shares
//     one persistent set of registers per instance, so a Delay can resume later
//     with every pin value intact.
//   - functions: a signature, local variables, one entry and any number of
//     return nodes. They get a fresh frame per call and may recurse.
//   - macros: nodes that are put in the place of every node that uses them
//     (macro.h). Several flow pins can go in and out, and what is inside may
//     wait.
//
// A Node names its definition by a stable string id ("flow.branch",
// "math.add", "var.get"). Links name pins by NAME, not index, so a definition
// can gain or reorder pins without breaking saved graphs.
//
// This header has no behaviour beyond editing the data. What pins a node has
// is answered by shape_of() in registry.h, and what it does by the compiler.

#include "vscript/value.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace schizo::vs {

struct Param {
    std::string name;
    Type        type;
    Value       def;
};

/// A type the script defines: a list of named choices. A value of it is the
/// index of one. Type::sub of the type is its position in Script::enums + 1.
struct EnumDef {
    std::string              name;
    std::vector<std::string> entries;
};

/// A type the script defines: named fields kept together. Type::sub is its
/// position in Script::structs + 1.
struct StructDef {
    std::string        name;
    std::vector<Param> fields;
};

/// An event a script announces to whoever bound to it: "the door opened".
/// Other scripts bind one of their custom events to it; Call runs them all.
struct Dispatcher {
    std::string        name;
    std::vector<Param> params;   // what a Call hands to every listener
};

struct Variable {
    std::string name;
    Type        type;
    Value       def;
    bool        exposed = false;   // editable per instance in the inspector
    std::string category;
    std::string tooltip;
};

struct Node {
    int         id = 0;
    std::string def;          // registry id
    std::string name;         // the variable / function / event this node refers to
    float       x = 0.0f, y = 0.0f;
    Type        targ;         // the type a wildcard node was resolved to (None = not yet)
    int         extra = 0;    // number of variadic pins: Sequence outputs, Make Array inputs
    std::vector<std::string> cases;                        // Switch: one label per case output
    std::vector<Param>       params;                       // Custom Event: its parameters
    std::vector<Param>       results;                      // Call Function of Entity: what it gives back
    std::vector<std::pair<std::string, Value>> defaults;   // literals on unlinked input pins
    std::string comment;
    std::string iface;        // Call Function of Entity, Send Event: the interface its pins are taken from (interface.h)

    const Value* find_default(const std::string& pin) const {
        for (const auto& d : defaults)
            if (d.first == pin) return &d.second;
        return nullptr;
    }
    void set_default(const std::string& pin, Value v) {
        for (auto& d : defaults)
            if (d.first == pin) {
                d.second = std::move(v);
                return;
            }
        defaults.emplace_back(pin, std::move(v));
    }
};

/// A titled rectangle behind a group of nodes. Says what the group is for;
/// the compiler never sees it.
struct CommentBox {
    int         id = 0;       // shares the graph's id counter with nodes
    float       x = 0.0f, y = 0.0f, w = 320.0f, h = 180.0f;
    std::string text;
    float       color[3] = {0.30f, 0.50f, 0.80f};
};

struct Link {
    int         from = 0;
    std::string from_pin;
    int         to = 0;
    std::string to_pin;
};

enum class GraphKind : uint8_t { Event = 0, Function = 1, Macro = 2 };

struct Graph {
    std::string       name;
    GraphKind         kind = GraphKind::Event;
    std::vector<Node> nodes;
    std::vector<Link> links;
    std::vector<CommentBox> boxes;
    int               next_id = 1;

    // Functions and macros. A macro's inputs and outputs can be flow pins (kExec) as well.
    std::vector<Param>    inputs;
    std::vector<Param>    outputs;
    std::vector<Variable> locals;
    bool                  pure = false;   // no exec pins; callable from a data wire
    std::string           category;
    std::string           tooltip;

    Node& add(std::string def, float x = 0.0f, float y = 0.0f) {
        Node n;
        n.id = next_id++;
        n.def = std::move(def);
        n.x = x;
        n.y = y;
        nodes.push_back(std::move(n));
        return nodes.back();
    }
    Node* find(int id) {
        for (auto& n : nodes)
            if (n.id == id) return &n;
        return nullptr;
    }
    const Node* find(int id) const {
        for (const auto& n : nodes)
            if (n.id == id) return &n;
        return nullptr;
    }
    void remove(int id) {
        nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; }), nodes.end());
        links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.from == id || l.to == id; }),
                    links.end());
    }
    /// Adds a wire. Does not enforce pin rules (one wire into a data input, one
    /// out of an exec output): the editor does that with the node shapes, and
    /// the compiler reports a graph that breaks them.
    void link(int from, std::string from_pin, int to, std::string to_pin) {
        for (const auto& l : links)
            if (l.from == from && l.to == to && l.from_pin == from_pin && l.to_pin == to_pin) return;
        links.push_back(Link{from, std::move(from_pin), to, std::move(to_pin)});
    }
    void unlink_input(int to, const std::string& to_pin) {
        links.erase(std::remove_if(links.begin(), links.end(),
                                   [&](const Link& l) { return l.to == to && l.to_pin == to_pin; }),
                    links.end());
    }
    CommentBox* find_box(int id) {
        for (auto& b : boxes)
            if (b.id == id) return &b;
        return nullptr;
    }
    Variable* find_local(const std::string& n) {
        for (auto& v : locals)
            if (v.name == n) return &v;
        return nullptr;
    }
    const Variable* find_local(const std::string& n) const {
        for (const auto& v : locals)
            if (v.name == n) return &v;
        return nullptr;
    }
};

struct Script {
    std::string           name;
    std::string           parent;      // the script file this one extends (link.h); empty: none
    std::vector<std::string> imports;  // library script files whose functions this one may call
    std::vector<std::string> interfaces;    // scripts whose functions and events this one promises to have (interface.h)
    bool                  is_interface = false;   // made for others to promise: its functions are offered in every script
    std::vector<EnumDef>  enums;
    std::vector<StructDef> structs;
    std::vector<Variable> variables;
    std::vector<Dispatcher> dispatchers;
    std::vector<Graph>    graphs;

    const EnumDef* enum_of(Type t) const {
        return t.kind == Kind::Enum && t.sub >= 1 && t.sub <= enums.size() ? &enums[t.sub - 1u] : nullptr;
    }
    const StructDef* struct_of(Type t) const {
        return t.kind == Kind::Struct && t.sub >= 1 && t.sub <= structs.size() ? &structs[t.sub - 1u] : nullptr;
    }

    Dispatcher* find_dispatcher(const std::string& n) {
        for (auto& d : dispatchers)
            if (d.name == n) return &d;
        return nullptr;
    }
    const Dispatcher* find_dispatcher(const std::string& n) const {
        for (const auto& d : dispatchers)
            if (d.name == n) return &d;
        return nullptr;
    }
    Graph& add_graph(GraphKind kind, std::string graph_name) {
        Graph g;
        g.kind = kind;
        g.name = std::move(graph_name);
        graphs.push_back(std::move(g));
        return graphs.back();
    }
    Graph* find_graph(const std::string& n) {
        for (auto& g : graphs)
            if (g.name == n) return &g;
        return nullptr;
    }
    const Graph* find_graph(const std::string& n) const {
        for (const auto& g : graphs)
            if (g.name == n) return &g;
        return nullptr;
    }
    const Graph* find_of(GraphKind kind, const std::string& n) const {
        for (const auto& g : graphs)
            if (g.kind == kind && g.name == n) return &g;
        return nullptr;
    }
    const Graph* find_function(const std::string& n) const { return find_of(GraphKind::Function, n); }
    const Graph* find_macro(const std::string& n) const { return find_of(GraphKind::Macro, n); }
    Variable* find_variable(const std::string& n) {
        for (auto& v : variables)
            if (v.name == n) return &v;
        return nullptr;
    }
    const Variable* find_variable(const std::string& n) const {
        for (const auto& v : variables)
            if (v.name == n) return &v;
        return nullptr;
    }
    Variable& add_variable(std::string var_name, Type type, Value def = Value()) {
        Variable v;
        v.name = std::move(var_name);
        v.type = type;
        v.def = def.type == type ? std::move(def) : Value::default_of(type);
        variables.push_back(std::move(v));
        return variables.back();
    }
};

}  // namespace schizo::vs
