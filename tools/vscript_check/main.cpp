// ====================
// vscript_check -- headless verification of the visual scripting core.
//
// Builds graphs in memory, compiles them and runs them on the VM. What is
// asserted is what an author relies on without seeing it: which wire runs
// first, when a pure node is evaluated again, what a Delay remembers, that an
// array read from a variable is the variable's array, and that a broken graph
// is reported at the node that is wrong instead of crashing at run time.
//
// Pure CPU, no device. Prints "vscript_check: ALL OK (N checks)" and exits 0.
// ====================

#include "vscript/collapse.h"
#include "vscript/find.h"
#include "vscript/watch.h"
#include "vscript/io.h"
#include "vscript/interface.h"
#include "vscript/link.h"
#include "vscript/program.h"
#include "vscript/vm.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace schizo::vs;

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what.c_str());
    if (ok) ++g_pass; else ++g_fail;
}

struct TestHost : Host {
    std::vector<std::string> out, errors;
    void print(const Instance&, std::string_view t) override { out.emplace_back(t); }
    void script_error(const Instance&, int, int node, std::string_view t) override {
        errors.push_back("#" + std::to_string(node) + " " + std::string(t));
    }
    std::string joined() const {
        std::string s;
        for (const auto& o : out) { if (!s.empty()) s += ","; s += o; }
        return s;
    }
};

struct Rig {
    Registry reg;
    Script   script;
    Program  prog;
    TestHost host;
    VM       vm{&host};
    std::vector<CompileMessage> msgs;
    std::unique_ptr<Instance>   inst;

    Rig() { register_standard_library(reg); script.name = "test"; }
    Graph& events() {
        if (Graph* g = script.find_graph("EventGraph")) return *g;
        return script.add_graph(GraphKind::Event, "EventGraph");
    }
    bool build() {
        msgs.clear();
        const bool ok = compile(reg, script, prog, msgs);
        if (ok) inst = vm.instantiate(prog, 7);
        return ok;
    }
    bool has_error(const std::string& part) const {
        for (const auto& m : msgs) if (m.error && m.text.find(part) != std::string::npos) return true;
        return false;
    }
    std::string first_error() const {
        for (const auto& m : msgs) if (m.error) return m.text;
        return "";
    }
    std::string run(const char* event = "event.begin_play") {
        host.out.clear();
        vm.fire(*inst, event);
        return host.joined();
    }
};

/// Fires Begin Play three times, in order. (a() + a() + a() does not promise an order.)
std::string run3(Rig& r) {
    std::string s = r.run();
    s += r.run();
    s += r.run();
    return s;
}

// Small helpers so a test graph reads like its picture.
int node(Graph& g, const char* def, const char* name = "") {
    Node& n = g.add(def);
    n.name = name;
    return n.id;
}
void lit(Graph& g, int id, const char* pin, Value v) { g.find(id)->set_default(pin, std::move(v)); }
int print_node(Graph& g, const char* text = nullptr) {
    const int p = node(g, "print");
    if (text) lit(g, p, "Text", Value::string(text));
    return p;
}
// begin -> print(text)... chained by exec in order
void chain(Graph& g, std::initializer_list<int> ids, const char* out = "Then", const char* in = "In") {
    int prev = 0;
    for (int id : ids) {
        if (prev) g.link(prev, out, id, in);
        prev = id;
    }
}

void test_values() {
    std::printf("-- values\n");
    check(sizeof(Value) == 32, "a Value is 32 bytes");
    Value v;
    check(parse_literal(kVec3, "1,2.5,-3", v) && v.as_vec3() == glm::vec3(1, 2.5f, -3), "a vec3 literal parses");
    check(literal_text(Value::number(0.1)) == "0.1" && literal_text(Value::number(2.0)) == "2.0",
          "numbers print shortest and never look like integers");
    const Value arr = Value::array(kString, {Value::string("a|b"), Value::string(""), Value::string("c\\")});
    Value back;
    check(parse_literal(Type(Kind::String, true), literal_text(arr), back) && equals(arr, back),
          "a string array survives the text form, separators and empty items included");
    Value conv;
    check(convert(Value::integer(3), kFloat, conv) && conv.as_float() == 3.0, "Int converts to Float");
    check(!can_convert(kString, kInt), "String does not silently become Int");
    Value a = Value::array(kInt, {Value::integer(1)});
    Value b = a;
    b.items().push_back(Value::integer(2));
    check(a.items().size() == 2, "copying an array value shares it");
    Value c = clone(a);
    c.items().clear();
    check(a.items().size() == 2, "clone() does not");
    Type t;
    check(parse_type("vec3[]", t) && t == Type(Kind::Vec3, true) && type_name(t) == "vec3[]", "type names round-trip");
}

void test_flow() {
    std::printf("-- flow\n");
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), br = node(g, "flow.branch");
        const int t = print_node(g, "yes"), f = print_node(g, "no");
        const int lt = node(g, "math.less");
        lit(g, lt, "A", Value::integer(2)); lit(g, lt, "B", Value::number(2.5));
        g.find(lt)->targ = kFloat;
        g.link(ev, "Then", br, "In"); g.link(lt, "Result", br, "Condition");
        g.link(br, "True", t, "In"); g.link(br, "False", f, "In");
        check(r.build() && r.run() == "yes", "Branch takes True, and an Int literal on a Float pin is converted");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), sq = node(g, "flow.sequence");
        g.find(sq)->extra = 3;
        const int a = print_node(g, "a"), a2 = print_node(g, "a2"), b = print_node(g, "b"), c = print_node(g, "c");
        g.link(ev, "Then", sq, "In");
        g.link(sq, "Then 0", a, "In"); g.link(a, "Then", a2, "In");
        g.link(sq, "Then 2", c, "In"); g.link(sq, "Then 1", b, "In");
        check(r.build() && r.run() == "a,a2,b,c", "Sequence finishes each chain before starting the next");
    }
    {
        // for i in 2..5: print(i * 10)   then "done"
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), fl = node(g, "flow.for");
        lit(g, fl, "First Index", Value::integer(2)); lit(g, fl, "Last Index", Value::integer(5));
        const int mul = node(g, "math.mul"); lit(g, mul, "B", Value::integer(10));
        const int p = print_node(g), d = print_node(g, "done");
        g.link(ev, "Then", fl, "In"); g.link(fl, "Index", mul, "A"); g.link(mul, "Result", p, "Text");
        g.link(fl, "Loop Body", p, "In"); g.link(fl, "Completed", d, "In");
        check(r.build() && r.run() == "20,30,40,50,done",
              "For Loop runs inclusive bounds; the wildcard * takes Int from its wire; Int prints as text");
    }
    {
        Rig r; Graph& g = r.events();
        r.script.add_variable("n", kInt, Value::integer(0));
        const int ev = node(g, "event.begin_play"), wh = node(g, "flow.while");
        const int get = node(g, "var.get", "n"), lt = node(g, "math.less"); lit(g, lt, "B", Value::integer(3));
        const int add = node(g, "math.add"); lit(g, add, "B", Value::integer(1));
        const int set = node(g, "var.set", "n"), p = print_node(g);
        g.link(ev, "Then", wh, "In"); g.link(get, "Value", lt, "A"); g.link(lt, "Result", wh, "Condition");
        g.link(wh, "Loop Body", set, "In"); g.link(get, "Value", add, "A"); g.link(add, "Result", set, "Value");
        g.link(set, "Then", p, "In"); g.link(set, "Value", p, "Text");
        check(r.build() && r.run() == "1,2,3", "While re-evaluates its pure condition every pass");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), mk = node(g, "array.make"), fe = node(g, "flow.for_each");
        g.find(mk)->extra = 3;
        lit(g, mk, "0", Value::string("x")); lit(g, mk, "1", Value::string("y")); lit(g, mk, "2", Value::string("z"));
        g.find(mk)->targ = kString;
        const int p = print_node(g);
        g.link(ev, "Then", fe, "In"); g.link(mk, "Array", fe, "Array");
        g.link(fe, "Loop Body", p, "In"); g.link(fe, "Element", p, "Text");
        check(r.build() && r.run() == "x,y,z", "For Each takes its element type from the array wired in");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), fl = node(g, "flow.for_break");
        lit(g, fl, "Last Index", Value::integer(9));
        const int p = print_node(g), br = node(g, "flow.branch"), eq = node(g, "math.equal");
        lit(g, eq, "B", Value::integer(2));
        g.link(ev, "Then", fl, "In"); g.link(fl, "Loop Body", p, "In"); g.link(fl, "Index", p, "Text");
        g.link(p, "Then", br, "In"); g.link(fl, "Index", eq, "A"); g.link(eq, "Result", br, "Condition");
        g.link(br, "True", fl, "Break");
        check(r.build() && r.run() == "0,1,2", "Break stops the loop after the current pass");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), sw = node(g, "flow.switch_string");
        g.find(sw)->cases = {"red", "green"};
        lit(g, sw, "Selection", Value::string("green"));
        const int a = print_node(g, "R"), b = print_node(g, "G"), d = print_node(g, "?");
        g.link(ev, "Then", sw, "In"); g.link(sw, "red", a, "In"); g.link(sw, "green", b, "In"); g.link(sw, "Default", d, "In");
        check(r.build() && r.run() == "G", "Switch on String picks the matching case");
        lit(g, sw, "Selection", Value::string("blue"));
        check(r.build() && r.run() == "?", "and Default when none matches");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), sel = node(g, "flow.select");
        g.find(sel)->extra = 3; g.find(sel)->targ = kString;
        lit(g, sel, "Option 0", Value::string("zero")); lit(g, sel, "Option 2", Value::string("two"));
        lit(g, sel, "Index", Value::integer(7));
        const int p = print_node(g);
        g.link(ev, "Then", p, "In"); g.link(sel, "Result", p, "Text");
        check(r.build() && r.run() == "two", "Select clamps an index past the end to the last option");
    }
}

void test_state_nodes() {
    std::printf("-- nodes that remember\n");
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), once = node(g, "flow.do_once"), p = print_node(g, "once");
        const int rs = node(g, "event.custom", "reset");
        g.link(ev, "Then", once, "In"); g.link(once, "Completed", p, "In"); g.link(rs, "Then", once, "Reset");
        check(r.build(), "Do Once compiles");
        std::string s = r.run(); s += "|" + r.run();
        r.vm.fire(*r.inst, "reset");
        s += "|" + r.run();
        check(s == "once||once", "Do Once passes once, blocks, and passes again after Reset");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), ff = node(g, "flow.flip_flop");
        const int a = print_node(g, "A"), b = print_node(g, "B");
        g.link(ev, "Then", ff, "In"); g.link(ff, "A", a, "In"); g.link(ff, "B", b, "In");
        check(r.build() && run3(r) == "ABA", "Flip Flop alternates, starting with A");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), gate = node(g, "flow.gate"), p = print_node(g, "through");
        lit(g, gate, "Start Closed", Value::boolean(true));
        const int op = node(g, "event.custom", "open");
        g.link(ev, "Then", gate, "Enter"); g.link(gate, "Exit", p, "In"); g.link(op, "Then", gate, "Open");
        check(r.build(), "Gate compiles");
        std::string s = r.run();
        r.vm.fire(*r.inst, "open");
        s += "|" + r.run();
        check(s == "|through", "a Gate that starts closed passes only after Open");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), dn = node(g, "flow.do_n"), p = print_node(g);
        lit(g, dn, "N", Value::integer(2));
        g.link(ev, "Then", dn, "In"); g.link(dn, "Exit", p, "In"); g.link(dn, "Counter", p, "Text");
        check(r.build() && run3(r) == "12", "Do N passes N times and reports the count");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), mg = node(g, "flow.multi_gate");
        g.find(mg)->extra = 2; lit(g, mg, "Loop", Value::boolean(true));
        const int a = print_node(g, "0"), b = print_node(g, "1");
        g.link(ev, "Then", mg, "In"); g.link(mg, "Out 0", a, "In"); g.link(mg, "Out 1", b, "In");
        check(r.build() && run3(r) == "010", "Multi Gate steps through its outputs and loops");
    }
    {
        // Two instances of one program do not share node state or variables.
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), ff = node(g, "flow.flip_flop");
        const int a = print_node(g, "A"), b = print_node(g, "B");
        g.link(ev, "Then", ff, "In"); g.link(ff, "A", a, "In"); g.link(ff, "B", b, "In");
        r.build();
        auto other = r.vm.instantiate(r.prog, 8);
        r.run();
        r.host.out.clear();
        r.vm.fire(*other, "event.begin_play");
        check(r.host.joined() == "A", "each instance has its own node state");
    }
}

void test_pure_and_variables() {
    std::printf("-- data\n");
    {
        // A pure node feeding two consumers is evaluated for each of them.
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), rnd = node(g, "float.random");
        const int p1 = print_node(g), p2 = print_node(g);
        g.link(ev, "Then", p1, "In"); g.link(p1, "Then", p2, "In");
        g.link(rnd, "Result", p1, "Text"); g.link(rnd, "Result", p2, "Text");
        r.build(); r.run();
        check(r.host.out.size() == 2 && r.host.out[0] != r.host.out[1],
              "a pure node is evaluated again for each consumer");
    }
    {
        // ... but once per consumer, even if that consumer uses it twice.
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), rnd = node(g, "float.random"), eq = node(g, "math.equal");
        const int p = print_node(g);
        g.link(rnd, "Result", eq, "A"); g.link(rnd, "Result", eq, "B");
        g.link(ev, "Then", p, "In"); g.link(eq, "Result", p, "Text");
        check(r.build() && r.run() == "true", "and once per consumer, however many of its pins it feeds");
    }
    {
        Rig r; Graph& g = r.events();
        r.script.add_variable("list", Type(Kind::Int, true));
        r.script.add_variable("copy", Type(Kind::Int, true));
        const int ev = node(g, "event.begin_play"), get = node(g, "var.get", "list"), add = node(g, "array.add");
        lit(g, add, "Item", Value::integer(5));
        const int set = node(g, "var.set", "copy"), add2 = node(g, "array.add"); lit(g, add2, "Item", Value::integer(6));
        const int len = node(g, "array.length"), getc = node(g, "var.get", "copy"), lenc = node(g, "array.length");
        const int p = print_node(g), pc = print_node(g);
        chain(g, {ev, add, set, add2, p, pc});
        g.link(get, "Value", add, "Array"); g.link(get, "Value", set, "Value"); g.link(get, "Value", add2, "Array");
        g.link(get, "Value", len, "Array"); g.link(len, "Length", p, "Text");
        g.link(getc, "Value", lenc, "Array"); g.link(lenc, "Length", pc, "Text");
        check(r.build() && r.run() == "2,1",
              "Add on a variable's array changes the variable; Set copies, so the copy stays as it was");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), get = node(g, "array.get"), mk = node(g, "array.make");
        lit(g, mk, "0", Value::integer(4)); g.find(mk)->targ = kInt;
        lit(g, get, "Index", Value::integer(3));
        const int p = print_node(g);
        g.link(ev, "Then", p, "In"); g.link(mk, "Array", get, "Array"); g.link(get, "Element", p, "Text");
        check(r.build() && r.run() == "0" && r.host.errors.size() == 1 && r.host.errors[0].find("outside") != std::string::npos,
              "reading past the end of an array gives the default and reports the node");
    }
}

void test_functions_and_events() {
    std::printf("-- functions and events\n");
    {
        // factorial(n) = n <= 1 ? 1 : n * factorial(n - 1), as an impure function
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "factorial");
        f.inputs.push_back(Param{"n", kInt, Value::integer(0)});
        f.outputs.push_back(Param{"result", kInt, Value::integer(0)});
        const int en = node(f, "fn.entry"), br = node(f, "flow.branch"), le = node(f, "math.less_equal");
        lit(f, le, "B", Value::integer(1));
        const int r1 = node(f, "fn.return"); lit(f, r1, "result", Value::integer(1));
        const int sub = node(f, "math.sub"); lit(f, sub, "B", Value::integer(1));
        const int call = node(f, "fn.call", "factorial"), mul = node(f, "math.mul"), r2 = node(f, "fn.return");
        f.link(en, "Then", br, "In"); f.link(en, "n", le, "A"); f.link(le, "Result", br, "Condition");
        f.link(br, "True", r1, "In"); f.link(br, "False", call, "In");
        f.link(en, "n", sub, "A"); f.link(sub, "Result", call, "n");
        f.link(en, "n", mul, "A"); f.link(call, "result", mul, "B");
        f.link(call, "Then", r2, "In"); f.link(mul, "Result", r2, "result");
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), c = node(g, "fn.call", "factorial"), p = print_node(g);
        lit(g, c, "n", Value::integer(10));
        chain(g, {ev, c, p}); g.link(c, "result", p, "Text");
        check(r.build() && r.run() == "3628800", "a function calls itself with a fresh frame each time");
        std::vector<Value> out;
        const Value arg = Value::integer(5);
        check(r.vm.call(*r.inst, "factorial", &arg, 1, &out) && out.size() == 1 && out[0].as_int() == 120,
              "the host can call a script function and read its result");
    }
    {
        // pure function with a local: hyp(a, b) = sqrt(a*a + b*b)
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "hyp");
        f.pure = true;
        f.inputs = {Param{"a", kFloat, Value::number(0)}, Param{"b", kFloat, Value::number(0)}};
        f.outputs = {Param{"h", kFloat, Value::number(0)}};
        const int en = node(f, "fn.entry"), aa = node(f, "math.mul"), bb = node(f, "math.mul"), add = node(f, "math.add");
        const int sq = node(f, "float.sqrt"), ret = node(f, "fn.return");
        f.link(en, "a", aa, "A"); f.link(en, "a", aa, "B"); f.link(en, "b", bb, "A"); f.link(en, "b", bb, "B");
        f.link(aa, "Result", add, "A"); f.link(bb, "Result", add, "B"); f.link(add, "Result", sq, "A");
        f.link(sq, "Result", ret, "h");
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), c = node(g, "fn.call", "hyp"), p = print_node(g);
        lit(g, c, "a", Value::number(3)); lit(g, c, "b", Value::number(4));
        g.link(ev, "Then", p, "In"); g.link(c, "h", p, "Text");
        check(r.build() && r.run() == "5.0", "a pure function is used from a data wire, with no flow pins");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), ce = node(g, "event.custom", "hit");
        g.find(ce)->params = {Param{"damage", kFloat, Value::number(0)}, Param{"who", kString, Value()}};
        const int call = node(g, "event.call", "hit"), after = print_node(g, "after");
        lit(g, call, "damage", Value::number(12.5)); lit(g, call, "who", Value::string("orc"));
        const int p1 = print_node(g), p2 = print_node(g);
        chain(g, {ev, call, after}); chain(g, {ce, p1, p2});
        g.link(ce, "who", p1, "Text"); g.link(ce, "damage", p2, "Text");
        check(r.build() && r.run() == "orc,12.5,after", "a custom event receives its arguments and returns to the caller");
        const Value args[2] = {Value::number(1.0), Value::string("host")};
        r.host.out.clear();
        check(r.vm.fire(*r.inst, "hit", args, 2) && r.host.joined() == "host,1.0", "the host can fire a custom event");
        check(!r.vm.fire(*r.inst, "nothing"), "firing an event the script does not have reports false");
    }
    {
        Rig r; Graph& g = r.events();
        const int tick = node(g, "event.tick"), p = print_node(g);
        g.link(tick, "Then", p, "In"); g.link(tick, "Delta Seconds", p, "Text");
        r.build();
        const Value dt = Value::number(0.25);
        r.vm.fire(*r.inst, "event.tick", &dt, 1);
        check(r.host.joined() == "0.25", "a host event passes its parameters to the event node's pins");
    }
}

/// Several scripts on one VM, each on its own entity (1, 2, ...), the way a
/// scene has them.
struct World : TestHost {
    struct Unit {
        Script                    script;
        Program                   prog;
        std::unique_ptr<Instance> inst;
    };
    Registry reg;
    VM       vm{this};
    std::vector<std::unique_ptr<Unit>> units;
    std::vector<CompileMessage>        msgs;

    World() { register_standard_library(reg); }
    Graph& add() {
        units.push_back(std::make_unique<Unit>());
        units.back()->script.name = "script" + std::to_string(units.size());
        return units.back()->script.add_graph(GraphKind::Event, "EventGraph");
    }
    Script& script(int entity) { return units[static_cast<size_t>(entity - 1)]->script; }
    Instance& inst(int entity) { return *units[static_cast<size_t>(entity - 1)]->inst; }
    bool build() {
        msgs.clear();
        bool ok = true;
        for (size_t i = 0; i < units.size(); ++i) {
            if (!compile(reg, units[i]->script, units[i]->prog, msgs)) { ok = false; continue; }
            units[i]->inst = vm.instantiate(units[i]->prog, static_cast<uint32_t>(i + 1));
        }
        return ok;
    }
    Instance* find_instance(uint32_t e) override {
        return e >= 1 && e <= units.size() ? units[e - 1]->inst.get() : nullptr;
    }
    void all_instances(std::vector<Instance*>& all) override { for (const auto& u : units) if (u->inst) all.push_back(u->inst.get()); }
    std::string fire(int entity, const char* event, const Value* args = nullptr, int nargs = 0) {
        out.clear();
        vm.fire(inst(entity), event, args, nargs);
        return joined();
    }
    bool has_error(const std::string& part) const {
        for (const auto& m : msgs) if (m.error && m.text.find(part) != std::string::npos) return true;
        return false;
    }
};

void test_between_scripts() {
    std::printf("-- scripts talking to each other\n");
    {
        // Entity 1 sends "hit" to entity 2, which prints what it was given.
        World w;
        Graph& a = w.add();
        const int go = node(a, "event.custom", "go"), send = node(a, "event.send", "hit"), sent = print_node(a, "sent");
        a.find(send)->params = {Param{"amount", kInt, Value::integer(0)}, Param{"who", kString, Value()}};
        lit(a, send, "Target", Value::entity(2));
        lit(a, send, "amount", Value::integer(5)); lit(a, send, "who", Value::string("orc"));
        chain(a, {go, send, sent});
        const int miss = node(a, "event.custom", "miss"), send2 = node(a, "event.send", "hit"), sent2 = print_node(a, "nobody");
        lit(a, send2, "Target", Value::entity(9));
        chain(a, {miss, send2, sent2});
        const int other = node(a, "event.custom", "other"), send3 = node(a, "event.send", "no such event"), sent3 = print_node(a, "ignored");
        lit(a, send3, "Target", Value::entity(2));
        chain(a, {other, send3, sent3});

        Graph& b = w.add();
        const int hit = node(b, "event.custom", "hit"), p1 = print_node(b), p2 = print_node(b);
        b.find(hit)->params = {Param{"amount", kFloat, Value::number(0)}, Param{"who", kString, Value()}};
        chain(b, {hit, p1, p2});
        b.link(hit, "who", p1, "Text"); b.link(hit, "amount", p2, "Text");

        check(w.build() && w.fire(1, "go") == "orc,5.0,sent",
              "Send Event runs the other entity's event at once, then the sender continues; an Int arrives as the receiver's Float");
        check(w.fire(1, "miss") == "nobody" && w.errors.empty(), "sending to an entity with no script does nothing, without an error");
        check(w.fire(1, "other") == "ignored" && w.errors.empty(), "sending an event the receiver does not have does nothing");
        const Value wrong[2] = {Value::string("x"), Value::string("elf")};
        check(w.fire(2, "hit", wrong, 2) == "elf,0.0", "an argument of the wrong type leaves the parameter at its default");
        w.fire(2, "hit");
        check(w.out.size() == 2 && w.out[0].empty() && w.out[1] == "0.0",
              "arguments that were not given are defaults, not what the last call left behind");

        // The node and its parameter list survive the file.
        Script again;
        check(from_text(to_text(w.script(1)), again) && to_text(again) == to_text(w.script(1)), "a Send Event node round-trips through the file");
    }
    {
        // Reading and writing another script's variable.
        World w;
        Graph& a = w.add();
        const int poke = node(a, "event.custom", "poke"), set = node(a, "var.remote_set", "hp");
        a.find(set)->targ = kInt;
        lit(a, set, "Target", Value::entity(2)); lit(a, set, "Value", Value::integer(42));
        const int get = node(a, "var.remote_get", "hp"), p = print_node(a);
        a.find(get)->targ = kFloat;
        lit(a, get, "Target", Value::entity(2));
        chain(a, {poke, set, p}); a.link(get, "Value", p, "Text");
        const int peek = node(a, "event.custom", "peek"), get2 = node(a, "var.remote_get", "nothing"), p2 = print_node(a);
        a.find(get2)->targ = kInt;
        lit(a, get2, "Target", Value::entity(2));
        a.link(peek, "Then", p2, "In"); a.link(get2, "Value", p2, "Text");
        const int bad = node(a, "event.custom", "bad"), set2 = node(a, "var.remote_set", "hp");
        a.find(set2)->targ = kString;
        lit(a, set2, "Target", Value::entity(2)); lit(a, set2, "Value", Value::string("lots"));
        a.link(bad, "Then", set2, "In");

        w.add();
        w.script(2).add_variable("hp", kFloat, Value::number(10.0));

        check(w.build() && w.fire(1, "poke") == "42.0", "a variable of another entity's script can be set and read back");
        const Value* hp = w.inst(2).variable("hp");
        check(hp && hp->type == kFloat && hp->as_float() == 42.0, "it keeps its own type: the Int became a Float");
        check(w.fire(1, "peek") == "0", "reading a variable the other script does not have gives the default");
        w.fire(1, "bad");
        check(hp->type == kFloat && hp->as_float() == 42.0 && w.errors.empty(), "a value that cannot become the variable's type is not written");
    }
    {
        // Two scripts that send to each other for ever are stopped.
        World w;
        Graph& a = w.add();
        const int e1 = node(a, "event.custom", "ping"), s1 = node(a, "event.send", "ping");
        lit(a, s1, "Target", Value::entity(2)); chain(a, {e1, s1});
        const int ok1 = node(a, "event.custom", "ok"), okp = print_node(a, "fine");
        chain(a, {ok1, okp});
        Graph& b = w.add();
        const int e2 = node(b, "event.custom", "ping"), s2 = node(b, "event.send", "ping");
        lit(b, s2, "Target", Value::entity(1)); chain(b, {e2, s2});
        w.build();
        w.fire(1, "ping");
        check(w.errors.size() == 1 && w.errors[0].find("too deep") != std::string::npos, "two scripts sending to each other without end are stopped with an error");
        check(w.fire(1, "ok") == "fine", "and the scripts still run afterwards");
    }
    {
        // A dispatcher: the door announces, the lamp and the bell listen.
        World w;
        Graph& door = w.add();
        w.script(1).dispatchers.push_back(Dispatcher{"opened", {Param{"who", kString, Value()}}});
        const int open = node(door, "event.custom", "open"), call = node(door, "dispatch.call", "opened"), after = print_node(door, "after");
        lit(door, call, "who", Value::string("door"));
        chain(door, {open, call, after});
        auto listener = [&](const char* tag) {
            Graph& g = w.add();
            const int bp = node(g, "event.begin_play"), bind = node(g, "dispatch.bind", "opened");
            lit(g, bind, "Target", Value::entity(1)); lit(g, bind, "Event", Value::string("heard"));
            const int again = node(g, "dispatch.bind", "opened");   // binding twice is binding once
            lit(g, again, "Target", Value::entity(1)); lit(g, again, "Event", Value::string("heard"));
            chain(g, {bp, bind, again});
            const int heard = node(g, "event.custom", "heard"), cat = node(g, "math.add"), p = print_node(g);
            g.find(heard)->params = {Param{"who", kString, Value()}};
            g.find(cat)->targ = kString;
            lit(g, cat, "A", Value::string(tag));
            g.link(heard, "who", cat, "B"); g.link(cat, "Result", p, "Text"); g.link(heard, "Then", p, "In");
            const int leave = node(g, "event.custom", "leave"), unbind = node(g, "dispatch.unbind", "opened");
            lit(g, unbind, "Target", Value::entity(1)); lit(g, unbind, "Event", Value::string("heard"));
            chain(g, {leave, unbind});
        };
        listener("lamp:");
        listener("bell:");
        const bool built = w.build();
        check(built && w.fire(1, "open") == "after", "calling a dispatcher nobody bound to does nothing");
        w.fire(2, "event.begin_play");
        w.fire(3, "event.begin_play");
        check(w.fire(1, "open") == "lamp:door,bell:door,after",
              "every listener's event runs, in the order they bound, with the call's arguments; then the caller continues");
        w.fire(2, "leave");
        check(w.fire(1, "open") == "bell:door,after", "a listener that unbound is not called");
        w.units[2]->inst.reset();   // the bell's object is gone
        check(w.fire(1, "open") == "after" && w.errors.empty(), "a listener that no longer exists is skipped");
        Script again;
        check(from_text(to_text(w.script(1)), again) && again.dispatchers.size() == 1 && again.dispatchers[0].params.size() == 1 &&
                  to_text(again) == to_text(w.script(1)),
              "a dispatcher and its parameters survive the file");
    }
    {
        // Calling a function of another object's script, and getting its results.
        World w;
        Graph& a = w.add();
        const int ask = node(a, "event.custom", "ask"), call = node(a, "fn.call_remote", "area"), p = print_node(a);
        a.find(call)->params = {Param{"w", kInt, Value::integer(0)}, Param{"h", kInt, Value::integer(0)}};
        a.find(call)->results = {Param{"a", kInt, Value::integer(0)}};
        lit(a, call, "Target", Value::entity(2)); lit(a, call, "w", Value::integer(3)); lit(a, call, "h", Value::integer(4));
        chain(a, {ask, call, p}); a.link(call, "a", p, "Text");
        const int miss = node(a, "event.custom", "miss"), call2 = node(a, "fn.call_remote", "nothing"), p2 = print_node(a);
        a.find(call2)->results = {Param{"r", kString, Value()}, Param{"n", kInt, Value::integer(0)}};
        lit(a, call2, "Target", Value::entity(2));
        chain(a, {miss, call2, p2}); a.link(call2, "n", p2, "Text");
        w.add();
        Graph& f = w.script(2).add_graph(GraphKind::Function, "area");
        f.inputs = {Param{"w", kFloat, Value::number(0)}, Param{"h", kFloat, Value::number(0)}};
        f.outputs = {Param{"a", kFloat, Value::number(0)}, Param{"extra", kString, Value::string("x")}};   // one more than the caller asks for
        const int en = node(f, "fn.entry"), mul = node(f, "math.mul"), ret = node(f, "fn.return");
        f.find(mul)->targ = kFloat;
        f.link(en, "Then", ret, "In"); f.link(en, "w", mul, "A"); f.link(en, "h", mul, "B"); f.link(mul, "Result", ret, "a");
        check(w.build() && w.fire(1, "ask") == "12",
              "a function of another script is called with converted arguments, and its result comes back as the caller's type");
        check(w.fire(1, "miss") == "0" && w.errors.empty(), "calling a function the other script does not have gives the defaults");
        Script again;
        check(from_text(to_text(w.script(1)), again) && to_text(again) == to_text(w.script(1)), "the node's results survive the file");
    }
    {
        World w;
        Graph& a = w.add();
        const int ev = node(a, "event.begin_play"), s = node(a, "event.send"), g = node(a, "var.remote_get"), p = print_node(a);
        chain(a, {ev, s, p}); a.link(g, "Value", p, "Text");
        check(!w.build() && w.has_error("name the event") && w.has_error("name the variable"),
              "a Send Event with no event name and a remote Get with no variable name are compile errors");
    }
}

void test_waits() {
    std::printf("-- waits\n");
    {
        Rig r; Graph& g = r.events();
        r.script.add_variable("who", kString, Value::string("first"));
        const int ev = node(g, "event.begin_play"), a = print_node(g, "start"), d = node(g, "flow.delay");
        lit(g, d, "Duration", Value::number(1.0));
        const int get = node(g, "var.get", "who"), b = print_node(g);
        chain(g, {ev, a, d}); g.link(d, "Completed", b, "In"); g.link(get, "Value", b, "Text");
        r.build();
        std::string s = r.run();
        r.vm.tick(0.6);
        s += "|" + r.host.joined();
        *r.inst->variable("who") = Value::string("later");
        r.host.out.clear();
        r.vm.fire(*r.inst, "event.begin_play");   // while waiting: prints start, the Delay ignores it
        r.vm.tick(0.6);
        check(s == "start|start" && r.host.joined() == "start,later" && r.vm.pending_waits() == 0,
              "Delay resumes once, after its time, and reads values as they are then");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), d = node(g, "flow.retriggerable_delay"), p = print_node(g, "fired");
        lit(g, d, "Duration", Value::number(1.0));
        g.link(ev, "Then", d, "In"); g.link(d, "Completed", p, "In");
        r.build(); r.run();
        r.vm.tick(0.8); r.vm.fire(*r.inst, "event.begin_play"); r.vm.tick(0.8);
        const bool not_yet = r.host.out.empty();
        r.vm.tick(0.3);
        check(not_yet && r.host.joined() == "fired", "a Retriggerable Delay starts over when run again");
    }
    {
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "bad");
        const int en = node(f, "fn.entry"), d = node(f, "flow.delay");
        f.link(en, "Then", d, "In");
        check(!r.build() && r.has_error("cannot wait"), "a Delay inside a function is a compile error that says why");
    }
}

void test_timeline() {
    std::printf("-- timeline\n");
    auto build = [](Rig& r, const char* curve, bool loop) {
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), tl = node(g, "flow.timeline", curve);
        const int up = print_node(g), fin = print_node(g, "done");
        lit(g, tl, "Duration", Value::number(2.0));
        lit(g, tl, "Loop", Value::boolean(loop));
        g.link(ev, "Then", tl, "Play from Start");
        g.link(tl, "Update", up, "In"); g.link(tl, "Alpha", up, "Text"); g.link(tl, "Finished", fin, "In");
        const int rev = node(g, "event.custom", "back"), stop = node(g, "event.custom", "halt"), go = node(g, "event.custom", "go");
        g.link(rev, "Then", tl, "Reverse"); g.link(stop, "Then", tl, "Stop"); g.link(go, "Then", tl, "Play");
        return tl;
    };
    {
        Rig r;
        build(r, "", false);
        const bool ok = r.build();
        r.run();
        const bool quiet = r.host.out.empty() && r.vm.running_timelines() == 1;
        for (int i = 0; i < 5; ++i) r.vm.tick(0.5);
        check(ok && quiet && r.host.joined() == "0.25,0.5,0.75,1.0,done" && r.vm.running_timelines() == 0,
              "a Timeline runs Update every frame with Alpha going 0 to 1, then Finished once, and stops");
        r.host.out.clear();
        r.vm.fire(*r.inst, "back");
        r.vm.tick(0.5); r.vm.tick(0.5);
        r.vm.fire(*r.inst, "halt");
        r.vm.tick(0.5);
        const bool held = r.host.joined() == "0.75,0.5";
        r.vm.fire(*r.inst, "go");
        r.vm.tick(0.5); r.vm.tick(0.5); r.vm.tick(0.5);
        check(held && r.host.joined() == "0.75,0.5,0.75,1.0,done", "Reverse runs it back from where it is, Stop holds it, Play goes on from there");
    }
    {
        Rig r;
        build(r, "ease in", false);
        r.build(); r.run();
        r.vm.tick(1.0);
        check(r.host.joined() == "0.25", "the curve shapes Alpha: ease in is at a quarter when half the time has passed");
    }
    {
        Rig r;
        build(r, "", true);
        r.build(); r.run();
        for (int i = 0; i < 6; ++i) r.vm.tick(0.5);
        check(r.host.joined() == "0.25,0.5,0.75,0.0,0.25,0.5" && r.vm.running_timelines() == 1,
              "a looping Timeline wraps round and never finishes");
        r.vm.forget(*r.inst);
        check(r.vm.running_timelines() == 0, "forgetting an instance stops its timelines");
    }
    {
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "f");
        const int en = node(f, "fn.entry"), tl = node(f, "flow.timeline");
        f.link(en, "Then", tl, "Play");
        check(!r.build() && r.has_error("cannot wait"), "a Timeline in a function is a compile error, like a Delay");
    }
}

void test_user_types() {
    std::printf("-- enums and structs\n");
    {
        Rig r;
        r.script.enums.push_back(EnumDef{"State", {"Idle", "Chase", "Attack"}});
        const Type state(Kind::Enum, false, 1);
        r.script.add_variable("state", state, Value::enumeration(1, 1));
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), get = node(g, "var.get", "state"), p = print_node(g);
        const int sw = node(g, "flow.switch_enum"), pi = print_node(g, "i"), pc = print_node(g, "c"), pa = print_node(g, "a");
        g.find(sw)->targ = state;
        chain(g, {ev, p, sw});
        g.link(get, "Value", p, "Text"); g.link(get, "Value", sw, "Selection");
        g.link(sw, "Idle", pi, "In"); g.link(sw, "Chase", pc, "In"); g.link(sw, "Attack", pa, "In");
        const int eq = node(g, "math.equal"), pe = print_node(g);
        g.find(eq)->targ = state;
        lit(g, eq, "B", Value::enumeration(1, 2));
        g.link(get, "Value", eq, "A"); g.link(eq, "Result", pe, "Text");
        const int set = node(g, "event.custom", "set"), store = node(g, "var.set", "state");
        g.find(set)->params = {Param{"n", kInt, Value::integer(0)}};
        chain(g, {set, store, pe}); g.link(set, "n", store, "Value");
        const int again = node(g, "event.custom", "again");
        g.link(again, "Then", p, "In");
        const bool built = r.build();
        check(built && r.run() == "Chase,c", "an enum prints as its choice's name, and Switch on Enum runs that choice's output");
        const Value two = Value::integer(2);
        r.host.out.clear();
        r.vm.fire(*r.inst, "set", &two, 1);
        check(r.host.joined() == "true" && r.inst->variable("state")->type == state,
              "a number becomes the enum's value when stored, and enums compare as equal");
        check(r.run("again") == "Attack,a", "the stored value is the third choice");
        const Value nine = Value::integer(9);
        r.vm.fire(*r.inst, "set", &nine, 1);
        check(r.run("again") == "9" && r.host.errors.empty(), "a value outside the list prints as its number and runs no output");
        Script back;
        check(from_text(to_text(r.script), back) && back.enums.size() == 1 && back.enums[0].entries.size() == 3 &&
                  back.variables[0].type == state && back.variables[0].def.as_int() == 1 && to_text(back) == to_text(r.script),
              "an enum, its choices and a variable of it survive the file");
    }
    {
        Rig r;
        r.script.structs.push_back(StructDef{"Stats", {Param{"hp", kInt, Value::integer(10)}, Param{"name", kString, Value::string("nobody")}}});
        const Type stats(Kind::Struct, false, 1);
        r.script.add_variable("s", stats);
        r.script.add_variable("copy", stats);
        Graph& g = r.events();
        // Begin Play: what a struct nobody filled in holds.
        const int ev = node(g, "event.begin_play"), get = node(g, "var.get", "s"), br = node(g, "struct.break");
        const int pn = print_node(g), ph = print_node(g);
        g.find(br)->targ = stats;
        chain(g, {ev, pn, ph});
        g.link(get, "Value", br, "Struct"); g.link(br, "name", pn, "Text"); g.link(br, "hp", ph, "Text");
        // fill: s = Make(hp 5, name orc); copy = s
        const int fill = node(g, "event.custom", "fill"), mk = node(g, "struct.make"), set = node(g, "var.set", "s");
        const int setc = node(g, "var.set", "copy");
        g.find(mk)->targ = stats;
        lit(g, mk, "hp", Value::integer(5)); lit(g, mk, "name", Value::string("orc"));
        chain(g, {fill, set, setc});
        g.link(mk, "Struct", set, "Value"); g.link(get, "Value", setc, "Value");
        // hit: s.hp = 1
        const int hit = node(g, "event.custom", "hit"), sm = node(g, "struct.set", "hp");
        g.find(sm)->targ = stats;
        lit(g, sm, "hp", Value::integer(1));
        g.link(hit, "Then", sm, "In"); g.link(get, "Value", sm, "Struct");
        // show copy
        const int show = node(g, "event.custom", "show"), getc = node(g, "var.get", "copy"), brc = node(g, "struct.break"), pc = print_node(g);
        g.find(brc)->targ = stats;
        g.link(show, "Then", pc, "In"); g.link(getc, "Value", brc, "Struct"); g.link(brc, "hp", pc, "Text");

        const bool built = r.build();
        check(built && r.run() == "nobody,10", "a struct nobody filled in has the defaults its definition gives the members");
        r.vm.fire(*r.inst, "fill");
        check(r.run() == "orc,5", "Make Struct puts values together and Break Struct takes them apart");
        r.vm.fire(*r.inst, "hit");
        check(r.run() == "orc,1", "Set Member on a struct read from a variable changes the variable's struct");
        check(r.run("show") == "5", "a struct stored in another variable was copied, so it did not change");
        Script back;
        check(from_text(to_text(r.script), back) && back.structs.size() == 1 && back.structs[0].fields.size() == 2 &&
                  back.structs[0].fields[0].def.as_int() == 10 && to_text(back) == to_text(r.script),
              "a struct, its members and their defaults survive the file");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), sw = node(g, "flow.switch_enum"), mk = node(g, "struct.make"), p = print_node(g);
        chain(g, {ev, sw}); g.link(mk, "Struct", p, "Text");
        check(!r.build() && r.has_error("pick the enum"), "a Switch on Enum with no enum picked is a compile error");
    }
}

/// Scripts by path, standing in for files; and a script linked, compiled and running.
struct Files {
    Registry reg;
    std::map<std::string, Script> files;
    TestHost host;
    VM       vm{&host};
    Linked   linked;
    Program  prog;
    std::vector<CompileMessage> msgs;
    std::unique_ptr<Instance>   inst;
    std::string error;

    Files() { register_standard_library(reg); }
    Script& add(const char* path) {
        Script& s = files[path];
        s.name = path;
        s.add_graph(GraphKind::Event, "EventGraph");
        return s;
    }
    bool build(const char* path) {
        const ScriptLoader load = [this](const std::string& p, Script& out) {
            const auto it = files.find(p);
            if (it == files.end()) return false;
            out = it->second;
            return true;
        };
        msgs.clear();
        error.clear();
        if (!link(reg, files[path], load, linked, &error)) return false;
        if (!compile(reg, linked.script, prog, msgs)) {
            for (const auto& m : msgs) if (m.error) { error = m.text; break; }
            return false;
        }
        inst = vm.instantiate(prog, 1);
        return true;
    }
    std::string run(const char* event = "event.begin_play") {
        host.out.clear();
        vm.fire(*inst, event);
        return host.joined();
    }
};

void test_linking() {
    std::printf("-- parent scripts and libraries\n");
    {
        Files f;
        // base: a variable, a function, Begin Play, a custom event.
        Script& base = f.add("base");
        base.add_variable("hp", kInt, Value::integer(10));
        {
            Graph& fn = base.add_graph(GraphKind::Function, "describe");
            fn.outputs = {Param{"text", kString, Value()}};
            const int en = node(fn, "fn.entry"), ret = node(fn, "fn.return");
            lit(fn, ret, "text", Value::string("base"));
            fn.link(en, "Then", ret, "In");
            Graph& g = base.graphs[0];
            const int ev = node(g, "event.begin_play"), p1 = print_node(g, "parent begin"), call = node(g, "fn.call", "describe"), p2 = print_node(g);
            chain(g, {ev, p1, call, p2}); g.link(call, "text", p2, "Text");
            const int open = node(g, "event.custom", "open"), p3 = print_node(g, "parent open");
            chain(g, {open, p3});
        }
        // child: its own describe (which also asks the parent's), its own Begin Play (which also runs the parent's).
        Script& child = f.add("child");
        child.parent = "base";
        child.add_variable("extra", kInt, Value::integer(1));
        {
            Graph& fn = child.add_graph(GraphKind::Function, "describe");
            fn.outputs = {Param{"text", kString, Value()}};
            const int en = node(fn, "fn.entry"), up = node(fn, "fn.call", "Parent::describe"), cat = node(fn, "math.add"), ret = node(fn, "fn.return");
            fn.find(cat)->targ = kString;
            lit(fn, cat, "A", Value::string("child+"));
            chain(fn, {en, up}); fn.link(up, "Then", ret, "In");
            fn.link(up, "text", cat, "B"); fn.link(cat, "Result", ret, "text");
            Graph& g = child.graphs[0];
            const int ev = node(g, "event.begin_play"), p1 = print_node(g, "child begin"), up2 = node(g, "event.call", "Parent::event.begin_play");
            const int get = node(g, "var.get", "hp"), p2 = print_node(g);
            chain(g, {ev, p1, up2, p2}); g.link(get, "Value", p2, "Text");
        }
        const bool built = f.build("child");
        check(built, "a script with a parent links and compiles" + (f.error.empty() ? std::string() : ": " + f.error));
        const std::string got = built ? f.run() : std::string();
        check(got == "child begin,parent begin,child+base,10",
              "the child's event runs, can run the parent's, and the parent's call to a replaced function runs the child's (got '" + got + "')");
        check(built && f.run("open") == "parent open", "an event only the parent has is inherited");
        check(built && f.inst->variable("hp") && f.inst->variable("extra") && f.prog.vars.size() == 2 && f.prog.vars[0].name == "hp",
              "the parent's variables come first, then the child's");
        check(built && f.linked.origins.size() == 4 && f.linked.origins[0].file.empty() && f.linked.origins[1].file.empty() &&
                  f.linked.origins[2].file == "base" && f.linked.origins[2].graph == 0 && f.linked.origins[3].graph == 1,
              "the child's own graphs keep their place; the parent's follow and say where they came from");
        check(f.build("base") && f.run() == "parent begin,base", "the parent on its own is unchanged by having a child");

        // A grandchild that replaces describe again still reaches both versions above it.
        Script& grand = f.add("grand");
        grand.parent = "child";
        {
            Graph& fn = grand.add_graph(GraphKind::Function, "describe");
            fn.outputs = {Param{"text", kString, Value()}};
            const int en = node(fn, "fn.entry"), up = node(fn, "fn.call", "Parent::describe"), cat = node(fn, "math.add"), ret = node(fn, "fn.return");
            fn.find(cat)->targ = kString;
            lit(fn, cat, "A", Value::string("grand+"));
            chain(fn, {en, up}); fn.link(up, "Then", ret, "In");
            fn.link(up, "text", cat, "B"); fn.link(cat, "Result", ret, "text");
        }
        check(f.build("grand") && f.run() == "child begin,parent begin,grand+child+base,10",
              "three levels: each replacement can call the one above it");
    }
    {
        // Types: each script's own keep their numbers; the parent's are added after.
        Files f;
        Script& base = f.add("base");
        base.enums.push_back(EnumDef{"Colour", {"Red", "Green"}});
        base.add_variable("c", Type(Kind::Enum, false, 1), Value::enumeration(1, 1));
        Script& child = f.add("child");
        child.parent = "base";
        child.enums.push_back(EnumDef{"Mode", {"A", "B"}});
        child.add_variable("m", Type(Kind::Enum, false, 1), Value::enumeration(1, 1));
        Graph& g = child.graphs[0];
        const int ev = node(g, "event.begin_play"), gc = node(g, "var.get", "c"), gm = node(g, "var.get", "m"), p1 = print_node(g), p2 = print_node(g);
        chain(g, {ev, p1, p2}); g.link(gc, "Value", p1, "Text"); g.link(gm, "Value", p2, "Text");
        check(f.build("child") && f.run() == "Green,B" && f.linked.script.enums.size() == 2 && f.linked.script.enums[0].name == "Mode",
              "a parent's enum and the child's own enum stay apart after linking");
        check(f.files["base"].variables[0].type == Type(Kind::Enum, false, 1), "linking leaves the files it read untouched");
    }
    {
        // A library: its functions, callable as the script's own.
        Files f;
        Script& lib = f.add("mathlib");
        {
            Graph& fn = lib.add_graph(GraphKind::Function, "twice");
            fn.pure = true;
            fn.inputs = {Param{"x", kInt, Value::integer(0)}};
            fn.outputs = {Param{"y", kInt, Value::integer(0)}};
            const int en = node(fn, "fn.entry"), mul = node(fn, "math.mul"), ret = node(fn, "fn.return");
            fn.find(mul)->targ = kInt;
            lit(fn, mul, "B", Value::integer(2));
            fn.link(en, "x", mul, "A"); fn.link(mul, "Result", ret, "y");
            const int ev = node(lib.graphs[0], "event.begin_play"), p = print_node(lib.graphs[0], "the library's own event");
            chain(lib.graphs[0], {ev, p});
        }
        Script& s = f.add("user");
        s.imports = {"mathlib"};
        Graph& g = s.graphs[0];
        const int ev = node(g, "event.begin_play"), call = node(g, "fn.call", "twice"), p = print_node(g);
        lit(g, call, "x", Value::integer(21));
        g.link(ev, "Then", p, "In"); g.link(call, "y", p, "Text");
        check(f.build("user") && f.run() == "42", "a library's function is called like the script's own, and its events do not come along");
        Script back;
        check(from_text(to_text(s), back) && back.imports.size() == 1 && back.imports[0] == "mathlib" && to_text(back) == to_text(s),
              "the libraries a script uses survive the file");
    }
    {
        Files f;
        f.add("a").parent = "b";
        f.add("b").parent = "a";
        check(!f.build("a") && f.error.find("circle") != std::string::npos, "scripts that inherit from each other in a circle are refused");
        f.add("c").parent = "nowhere";
        check(!f.build("c") && f.error.find("nowhere") != std::string::npos, "a parent that cannot be read is an error that names it");
    }
}

void test_errors() {
    std::printf("-- broken graphs\n");
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), br = node(g, "flow.branch"), mk = node(g, "vec3.make");
        g.link(ev, "Then", br, "In"); g.link(mk, "Result", br, "Condition");
        check(!r.build() && r.has_error("cannot connect vec3"), "a wire between incompatible types is refused: " + r.first_error());
    }
    {
        Rig r; Graph& g = r.events();
        node(g, "no.such.node");
        check(!r.build() && r.has_error("unknown node kind"), "an unknown node kind is an error, not a crash");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), a = print_node(g, "a"), b = print_node(g, "b");
        g.link(ev, "Then", a, "In"); g.link(ev, "Then", b, "In");
        check(!r.build() && r.has_error("two wires"), "two wires out of one flow pin are refused");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), a = node(g, "math.add"), b = node(g, "math.add"), p = print_node(g);
        g.link(a, "Result", b, "A"); g.link(b, "Result", a, "A");
        g.link(ev, "Then", p, "In"); g.link(a, "Result", p, "Text");
        check(!r.build() && r.has_error("loop"), "data wires that form a loop are refused");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), wh = node(g, "flow.while"), p = print_node(g, "x");
        lit(g, wh, "Condition", Value::boolean(true));
        g.link(ev, "Then", wh, "In"); g.link(wh, "Loop Body", p, "In");
        r.build();
        r.vm.instruction_budget = 5000;
        r.run();
        check(r.host.errors.size() == 1 && r.host.errors[0].find("never ends") != std::string::npos,
              "a loop that never ends is stopped and reported");
        r.host.errors.clear();
        check(r.vm.fire(*r.inst, "event.begin_play") && r.host.errors.size() == 1, "and the VM is usable afterwards");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), dv = node(g, "math.div"), p = print_node(g);
        g.find(dv)->targ = kInt; lit(g, dv, "A", Value::integer(5));
        g.link(ev, "Then", p, "In"); g.link(dv, "Result", p, "Text");
        check(r.build() && r.run() == "0" && r.host.errors.size() == 1, "dividing by zero gives 0 and reports the node");
    }
    {
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "forever");
        const int en = node(f, "fn.entry"), c = node(f, "fn.call", "forever");
        f.link(en, "Then", c, "In");
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), c2 = node(g, "fn.call", "forever");
        g.link(ev, "Then", c2, "In");
        r.build(); r.run();
        check(r.host.errors.size() == 1 && r.host.errors[0].find("too deep") != std::string::npos,
              "a function that calls itself without end is stopped");
    }
}

void test_text() {
    std::printf("-- text format\n");
    Rig r; Graph& g = r.events();
    r.script.add_variable("hp", kFloat, Value::number(100)).exposed = true;
    r.script.add_variable("names", Type(Kind::String, true), Value::array(kString, {Value::string("a\tb")}));
    const int ev = node(g, "event.begin_play"), sw = node(g, "flow.switch_int");
    g.find(sw)->cases = {"1", "2"};
    const int ce = node(g, "event.custom", "go");
    g.find(ce)->params = {Param{"v", kVec3, Value::vec3({1, 2, 3})}};
    const int p = print_node(g, "line one\nline two");
    g.find(p)->comment = "says hello";
    g.link(ev, "Then", sw, "In"); g.link(sw, "2", p, "In"); g.link(ce, "Then", p, "In");
    Graph& f = r.script.add_graph(GraphKind::Function, "f");
    f.inputs = {Param{"x", kInt, Value::integer(3)}};
    f.locals.push_back(Variable{"tmp", kString, Value::string("t"), false, "", ""});
    node(f, "fn.entry");

    const std::string text = to_text(r.script);
    Script back;
    std::string err;
    const bool ok = from_text(text, back, &err);
    check(ok, "a script reads back from its own text" + (ok ? std::string() : ": " + err));
    check(to_text(back) == text, "and writes the same text again");
    Program a, b;
    std::vector<CompileMessage> m;
    const bool ca = compile(r.reg, r.script, a, m), cb = compile(r.reg, back, b, m);
    check(ca && cb && disassemble(a) == disassemble(b), "the reloaded script compiles to the same program");
    Script junk;
    check(!from_text("LOGIC 3\n", junk, &err) && !err.empty(), "text that is not a script is refused with a reason");
}

void test_editing() {
    std::printf("-- editing: knots, comment boxes, copy and paste\n");
    {
        // A knot on a flow wire passes control along; one on a data wire passes the value.
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), k1 = node(g, "flow.reroute"), p = print_node(g);
        g.find(k1)->targ = kExec;
        const int add = node(g, "math.add"), k2 = node(g, "flow.reroute");
        g.find(add)->targ = kInt; g.find(k2)->targ = kInt;
        lit(g, add, "A", Value::integer(2)); lit(g, add, "B", Value::integer(3));
        g.link(ev, "Then", k1, "In"); g.link(k1, "Out", p, "In");
        g.link(add, "Result", k2, "In"); g.link(k2, "Out", p, "Text");
        check(r.build() && r.run() == "5", "a knot passes flow on a flow wire and the value on a data wire");
    }
    {
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), p = print_node(g, "x");
        chain(g, {ev, p});
        CommentBox b;
        b.id = g.next_id++;
        b.x = 10; b.y = -20.5f; b.w = 400; b.h = 220;
        b.text = "what this\tgroup does\nsecond line";
        b.color[0] = 0.9f; b.color[1] = 0.2f; b.color[2] = 0.1f;
        g.boxes.push_back(b);
        Script back;
        const std::string text = to_text(r.script);
        const bool read = from_text(text, back);
        const bool same = read && back.graphs.size() == 1 && back.graphs[0].boxes.size() == 1 &&
                          back.graphs[0].boxes[0].text == b.text && back.graphs[0].boxes[0].y == b.y &&
                          back.graphs[0].boxes[0].w == 400 && back.graphs[0].boxes[0].color[0] == 0.9f && to_text(back) == text;
        check(same, "a comment box survives the file: place, size, colour, text with a tab and a line break");
        check(back.graphs[0].next_id > b.id, "its id is not handed out again after loading");
        check(r.build() && r.run() == "x", "and the compiler does not see it");
    }
    {
        // Copy two wired nodes out of one graph and paste them into another script.
        Rig a; Graph& g = a.events();
        const int ev = node(g, "event.begin_play"), add = node(g, "math.add"), p = print_node(g);
        g.find(add)->targ = kInt;
        lit(g, add, "A", Value::integer(40)); lit(g, add, "B", Value::integer(2));
        g.find(add)->x = 300; g.find(add)->y = 100; g.find(p)->x = 500; g.find(p)->y = 80;
        chain(g, {ev, p}); g.link(add, "Result", p, "Text");
        const std::string clip = selection_text(g, {add, p});

        Rig b; Graph& h = b.events();
        const int ev2 = node(h, "event.begin_play");
        node(h, "math.add"); node(h, "math.add");   // so the ids in the target differ from the source's
        const std::vector<int> made = paste_selection(h, clip, 1000.0f, 2000.0f);
        bool placed = made.size() == 2;
        int  new_print = 0;
        if (placed) {
            const Node* n0 = h.find(made[0]);
            const Node* n1 = h.find(made[1]);
            placed = n0 && n1 && n0->x == 1000.0f && n0->y == 2020.0f && n1->x == 1200.0f && n1->y == 2000.0f && made[0] != add;
            new_print = n1 && n1->def == "print" ? n1->id : 0;
        }
        check(placed, "pasted nodes get new ids and keep their layout, top-left corner where asked");
        if (new_print) h.link(ev2, "Then", new_print, "In");
        check(b.build() && b.run() == "42", "the wire between the copied nodes and their literals came along; the wire to a node left behind did not");
        check(paste_selection(h, "hello", 0, 0).empty() && paste_selection(h, to_text(a.script), 0, 0).empty(),
              "other clipboard text, or a whole script, is not pasted");
        const std::vector<int> twice = paste_selection(h, clip, 0, 0);
        check(twice.size() == 2 && twice[0] != made[0] && twice[1] != made[1], "pasting again makes another copy");
    }
    {
        Rig r;
        Graph& f = r.script.add_graph(GraphKind::Function, "f");
        const int en = node(f, "fn.entry"), ret = node(f, "fn.return");
        const size_t before = f.nodes.size();
        const std::vector<int> made = paste_selection(f, selection_text(f, {en, ret}), 0, 0);
        check(made.size() == 1 && f.nodes.size() == before + 1, "a function's entry node is not duplicated by paste");
    }
}

void test_debugger() {
    std::printf("-- pausing\n");
    Rig r; Graph& g = r.events();
    const int ev = node(g, "event.begin_play"), a = print_node(g, "a"), b = print_node(g, "b"), c = print_node(g, "c");
    chain(g, {ev, a, b, c});
    r.build();
    r.vm.set_breakpoint(&r.prog, 0, b, true);
    r.run();
    check(r.vm.state() == RunState::Paused && r.vm.paused_at().node == b && r.host.joined() == "a",
          "a breakpoint stops before its node runs");
    check(!r.vm.fire(*r.inst, "event.begin_play"), "nothing else runs while paused");
    r.vm.resume(VM::Step::Over);
    check(r.vm.state() == RunState::Paused && r.vm.paused_at().node == c && r.host.joined() == "a,b",
          "Step runs one node and stops at the next");
    r.vm.resume();
    check(r.vm.state() == RunState::Idle && r.host.joined() == "a,b,c", "Continue runs to the end");
    r.vm.clear_breakpoints();
    check(r.run() == "a,b,c", "with the breakpoint cleared the event runs through");

    // Stepping off the end of an event is "continue": the next event runs through.
    r.vm.set_breakpoint(&r.prog, 0, c, true);
    r.run();
    r.vm.resume(VM::Step::Over);
    r.vm.clear_breakpoints();
    check(r.vm.state() == RunState::Idle && r.run() == "a,b,c", "stepping past the last node does not stop the next event at its first");

    // A paused run can be dropped (the script is going away).
    r.vm.set_breakpoint(&r.prog, 0, b, true);
    r.run();
    r.vm.abort();
    r.vm.clear_breakpoints();
    check(r.vm.state() == RunState::Idle && r.run() == "a,b,c", "a paused run can be aborted, and the VM is usable afterwards");

    {
        // A node fed by pure nodes: its code is interleaved with theirs, and
        // it must still stop once, and step to the NEXT node.
        Rig q; Graph& h = q.events();
        const int e2 = node(h, "event.begin_play"), p1 = print_node(h), p2 = print_node(h, "z");
        const int add = node(h, "math.add"), mul = node(h, "math.mul"), cat = node(h, "math.add");
        h.find(add)->targ = kInt; h.find(mul)->targ = kInt; h.find(cat)->targ = kString;
        lit(h, add, "A", Value::integer(1)); lit(h, add, "B", Value::integer(2));
        lit(h, mul, "B", Value::integer(5));
        lit(h, cat, "A", Value::string("n="));
        chain(h, {e2, p1, p2});
        h.link(add, "Result", mul, "A"); h.link(mul, "Result", cat, "B"); h.link(cat, "Result", p1, "Text");
        const bool built = q.build();
        q.vm.set_breakpoint(&q.prog, 0, p1, true);
        q.run();
        const bool once = q.vm.state() == RunState::Paused && q.vm.paused_at().node == p1 && q.host.joined().empty();
        q.vm.resume(VM::Step::Over);
        check(built && once && q.vm.state() == RunState::Paused && q.vm.paused_at().node == p2 && q.host.joined() == "n=15",
              "a node fed by pure nodes stops once, before any of it runs, and Step goes to the next node");
        q.vm.resume();
        check(q.vm.state() == RunState::Idle && q.host.joined() == "n=15,z", "Continue from there finishes the run");
        q.vm.clear_breakpoints();
        q.vm.set_breakpoint(&q.prog, 0, e2, true);
        q.run();
        check(q.vm.state() == RunState::Paused && q.vm.paused_at().node == e2 && q.host.joined().empty(),
              "a breakpoint on the event node itself stops before anything runs");
        q.vm.resume(VM::Step::Over);
        check(q.vm.state() == RunState::Paused && q.vm.paused_at().node == p1, "and Step from it goes to the first node");
        q.vm.resume();
    }
    {
        // What is on a pin: a flow node's outputs are readable through the debug information.
        Rig q; Graph& h = q.events();
        q.script.add_variable("n", kInt, Value::integer(4));
        const int e2 = node(h, "event.custom", "go"), set = node(h, "var.set", "n"), p2 = print_node(h, "done");
        h.find(e2)->params = {Param{"amount", kInt, Value::integer(0)}};
        chain(h, {e2, set, p2}); h.link(e2, "amount", set, "Value");
        q.build();
        q.vm.set_breakpoint(&q.prog, 0, p2, true);
        const Value arg = Value::integer(31);
        q.vm.fire(*q.inst, "go", &arg, 1);
        const NodeOutputs* ev_out = q.prog.find_outputs(0, e2);
        const NodeOutputs* set_out = q.prog.find_outputs(0, set);
        const Value* amount = ev_out ? q.vm.frame_register(*q.inst, ev_out->fn, ev_out->base) : nullptr;
        const Value* stored = set_out ? q.vm.frame_register(*q.inst, set_out->fn, set_out->base) : nullptr;
        check(q.vm.state() == RunState::Paused && amount && amount->type == kInt && amount->as_int() == 31 && stored &&
                  stored->as_int() == 31,
              "while paused, the values on a flow node's output pins can be read");
        q.vm.resume();
        check(q.host.joined() == "done" && q.vm.frame_register(*q.inst, ev_out->fn, ev_out->base)->as_int() == 31,
              "and after the run too: an event graph keeps them");
    }
    {
        // Tracing: which nodes ran, and when.
        Rig q; Graph& h = q.events();
        const int e2 = node(h, "event.begin_play"), br = node(h, "flow.branch"), yes = print_node(h, "yes"), no = print_node(h, "no");
        lit(h, br, "Condition", Value::boolean(true));
        h.link(e2, "Then", br, "In"); h.link(br, "True", yes, "In"); h.link(br, "False", no, "In");
        q.build();
        q.run();
        check(q.vm.last_run(*q.inst, 0, yes) < 0.0, "nothing is traced while tracing is off");
        q.vm.trace = true;
        q.vm.trace_time = 5.0;
        q.run();
        q.vm.trace_time = 9.0;
        check(q.vm.last_run(*q.inst, 0, br) == 5.0 && q.vm.last_run(*q.inst, 0, yes) == 5.0 && q.vm.last_run(*q.inst, 0, no) < 0.0,
              "with tracing on, the nodes that ran are stamped and the branch not taken is not");
    }
}

void test_tools() {
    std::printf("-- find, collapse, watch, call stack\n");
    {   // begin -> health = health - 10 -> print(health) -> print "end"
        Rig r; Graph& g = r.events();
        r.script.add_variable("health", kFloat, Value::number(50.0));
        const int ev = node(g, "event.begin_play"), set = node(g, "var.set", "health"), get = node(g, "var.get", "health");
        const int sub = node(g, "math.sub"), p = print_node(g), end = print_node(g, "the end");
        lit(g, sub, "B", Value::number(10.0));
        g.link(get, "Value", sub, "A"); g.link(sub, "Result", set, "Value"); g.link(get, "Value", p, "Text");
        chain(g, {ev, set, p, end});
        const bool built = r.build();
        const std::string before = r.run();
        check(built && !before.empty(), "a graph to work on: " + r.first_error());

        check(find_in_script(r.reg, r.script, "THE end").size() == 1 && find_in_script(r.reg, r.script, "the end")[0].node == end,
              "a word in a pin's value is found, whatever its capitals");
        check(find_in_script(r.reg, r.script, "health").size() == 3 && find_in_script(r.reg, r.script, "health")[0].graph == -1,
              "a variable is found where it is declared, read and set");
        check(find_uses(r.reg, r.script, NameOf::Variable, "health").size() == 2 && find_uses(r.reg, r.script, NameOf::Event, "health").empty(),
              "the uses of a variable are the nodes that read or set it");
        check(find_in_script(r.reg, r.script, "  ").empty(), "nothing typed finds nothing");

        const Script was = r.script;
        check(!collapse_to_function(r.reg, r.script, r.script, 0, {ev, set}, "Hurt").why.empty() && r.script.graphs.size() == 1,
              "an event is not taken into a function, and nothing was changed");
        // `get` stays outside: it is read again after health was set, so it has to be read inside.
        const Collapsed c = collapse_to_function(r.reg, r.script, r.script, 0, {set, sub, p}, "Hurt");
        check(c.why.empty() && c.function == 1 && r.script.graphs[1].name == "Hurt" && !r.script.graphs[1].pure, "three nodes become a function: " + c.why);
        check(r.script.graphs[1].inputs.empty() && r.script.graphs[0].nodes.size() == 3, "what the function can read itself it is not handed, and the unused node is gone");
        r.host.out.clear();
        check(r.build() && r.run() == before, "and the script does the same as before: " + r.first_error());
        const Collapsed again = collapse_to_function(r.reg, r.script, r.script, 0, {end}, "Hurt");
        check(again.why.empty() && r.script.graphs[2].name == "Hurt2" && r.build() && r.run() == before, "a name that is taken gets a number");
    }
    {   // values only: print((a + 2) * a)
        Rig r; Graph& g = r.events();
        r.script.add_variable("a", kFloat, Value::number(3.0));
        const int ev = node(g, "event.begin_play"), get = node(g, "var.get", "a"), add = node(g, "math.add"), mul = node(g, "math.mul"), p = print_node(g);
        lit(g, add, "B", Value::number(2.0));
        g.link(get, "Value", add, "A"); g.link(add, "Result", mul, "A"); g.link(get, "Value", mul, "B"); g.link(mul, "Result", p, "Text");
        chain(g, {ev, p});
        r.build();
        const std::string before = r.run();
        const Collapsed   c = collapse_to_function(r.reg, r.script, r.script, 0, {add, mul}, "Sum");
        check(c.why.empty() && r.script.graphs[1].pure && r.script.graphs[1].inputs.size() == 1 && r.script.graphs[1].inputs[0].name == "a" &&
                  r.script.graphs[1].outputs.size() == 1, "nodes without flow become a pure function with one input and one result: " + c.why);
        check(r.build() && r.run() == before && before.find("15") != std::string::npos, "which works out the same: " + r.first_error());
    }
    {   // for 0..2 { print Index } -> print "done"
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), loop = node(g, "flow.for"), p = print_node(g), done = print_node(g, "done");
        lit(g, loop, "Last Index", Value::integer(2));
        g.link(ev, "Then", loop, "In"); g.link(loop, "Loop Body", p, "In"); g.link(loop, "Index", p, "Text"); g.link(loop, "Completed", done, "In");
        r.build();
        const std::string before = r.run();
        check(!collapse_to_function(r.reg, r.script, r.script, 0, {p, done}, "F").why.empty(), "two beginnings are refused");
        const Collapsed c = collapse_to_function(r.reg, r.script, r.script, 0, {loop, p}, "Count");
        check(c.why.empty() && r.build() && r.run() == before && before == "0,1,2,done", "a loop with its body becomes a function: " + c.why + r.first_error() + " " + before);
    }
    {   // a branch of which one way ends
        Rig r; Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), br = node(g, "flow.branch"), a = print_node(g, "a"), b = print_node(g, "b"), d = node(g, "flow.delay");
        g.link(ev, "Then", br, "In"); g.link(br, "True", a, "In"); g.link(a, "Then", d, "In"); g.link(br, "False", b, "In");
        check(!collapse_to_function(r.reg, r.script, r.script, 0, {br, a}, "F").why.empty(), "two ways out are refused");
        check(!collapse_to_function(r.reg, r.script, r.script, 0, {br, a, b}, "F").why.empty(), "so is one way that goes on while the other ends");
        check(!collapse_to_function(r.reg, r.script, r.script, 0, {d}, "F").why.empty(), "and a node that waits");
        g.link(b, "Then", d, "In");
        check(collapse_to_function(r.reg, r.script, r.script, 0, {br, a, b}, "F").why.empty() && r.build(), "two ways that meet are fine: " + r.first_error());
    }
    {   // Outer(n) calls Inner(n + 1), which is stopped
        Rig r;
        Graph& in = r.script.add_graph(GraphKind::Function, "Inner");
        in.inputs.push_back({"depth", kFloat, Value::number(0.0)});
        const int ie = node(in, "fn.entry"), ip = print_node(in, "here"), ir = node(in, "fn.return");
        chain(in, {ie, ip, ir});
        Graph& out = r.script.add_graph(GraphKind::Function, "Outer");
        out.inputs.push_back({"n", kFloat, Value::number(0.0)});
        const int oe = node(out, "fn.entry"), add = node(out, "math.add"), call = node(out, "fn.call", "Inner"), oret = node(out, "fn.return");
        lit(out, add, "B", Value::number(1.0));
        out.link(oe, "n", add, "A"); out.link(add, "Result", call, "depth");
        chain(out, {oe, call, oret});
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), top = node(g, "fn.call", "Outer");
        lit(g, top, "n", Value::number(4.0));
        chain(g, {ev, top});
        StructDef item;
        item.name = "Item";
        item.fields.push_back({"count", kInt, Value::integer(0)});
        r.script.structs.push_back(item);
        r.script.enums.push_back({"Mood", {"Calm", "Angry"}});
        r.script.add_variable("max health", kFloat, Value::number(80.0));
        r.script.add_variable("max", kInt, Value::integer(7));
        r.script.add_variable("at", kVec3, Value::vec3({3.0f, 0.0f, 4.0f}));
        r.script.add_variable("bag", Type(Kind::Int, true), Value::array(kInt, {Value::integer(5), Value::integer(6)}));
        r.script.add_variable("mood", Type(Kind::Enum, false, 1));
        r.script.add_variable("item", Type(Kind::Struct, false, 1));
        const bool built = r.build();
        check(built, "functions that call each other: " + r.first_error());
        if (!built) return;
        check(rename_param(r.reg, r.script, 0, true, "depth", "how deep") && !rename_param(r.reg, r.script, 0, true, "how deep", "In") && r.build() &&
                  r.script.graphs[1].links.size() == 4, "a parameter gets another name: " + r.first_error());
        check(rename_param(r.reg, r.script, 0, true, "how deep", "depth") && r.build(), "and its old one back");
        r.vm.set_breakpoint(&r.prog, 0, ip, true);
        r.run();
        const auto calls = r.vm.calls();
        check(calls.size() == 3 && calls[0].at.graph == 0 && calls[0].at.node == ip && calls[1].at.graph == 1 && calls[1].at.node == call &&
                  calls[2].at.graph == 2 && calls[2].at.node == top && calls[2].fn == 0, "the call stack names each call, the innermost first");
        const int fn = r.prog.find_function("Outer");
        const Value* n = r.vm.frame_register(*r.inst, fn, 0);
        check(n && n->as_float() == 4.0, "the values of a function that waits for another can be seen");
        const auto& named = r.prog.fns[static_cast<std::size_t>(r.prog.find_function("Inner"))].named;
        check(named.size() == 1 && named[0].first == "depth" && r.vm.call_register(0, named[0].second)->as_float() == 5.0, "parameters have their names");

        WatchNames names;
        for (const VarInfo& v : r.prog.vars) names.names.push_back(v.name);
        names.value = [&](const std::string& name) -> const Value* { return r.inst->variable(name); };
        const auto is = [&](const char* text, const char* wanted) {
            Value v; std::string why;
            const std::string got = work_out(r.prog, text, names, v, why) ? shown_value(r.prog, v) : "? " + why;
            check(got == wanted, std::string(text) + " -> " + got);
        };
        is("max health / 4 + max", "27.0");
        is("2 + 3 * (4 - 1)", "11");
        is("max % 4 == 3 and not (max > 10)", "true");
        is("at.z - at.x", "1.0");
        is("length(at)", "5.0");
        is("at * 2 == at + at", "true");
        is("bag[1] + count(bag)", "8");
        is("bag", "[5, 6]");
        is("mood", "Calm");
        is("mood == \"Calm\"", "true");
        is("item", "{count: 0}");
        is("item.count + 1", "1");
        is("max(max, 9)", "9");
        is("-max", "-7");
        for (const char* wrong : {"", "max +", "bag[2]", "(max", "nobody", "max 3", "max / 0", "at.q", "\"open", "count(max)", "bag[0", "max max health"}) {
            Value v; std::string why;
            const bool worked = work_out(r.prog, wrong, names, v, why);
            check(!worked && !why.empty(), std::string("refused: ") + wrong + " (" + why + ")");
        }
        r.vm.resume();
        check(r.vm.calls().empty(), "no calls while nothing is stopped");
    }
}

void test_collections() {
    std::printf("-- maps, sets, struct defaults\n");
    const Type by_text = kFloat.as_map(Form::MapString), by_number = kString.as_map(Form::MapInt), names = kString.as_set();
    for (const Type t : {by_text, by_number, names, kVec3.as_map(Form::MapEntity), kInt.as_array(), Type(Kind::Struct, true, 2, Form::MapString)}) {
        Type back;
        check(parse_type(type_name(t), back) && back == t, "the type " + type_name(t) + " survives its text");
    }
    Value m = Value::collection(by_text);
    check(m.put(Value::string("iron"), Value::number(3)) && m.put(Value::string("a|b\\"), Value::number(1)) && m.put(Value::string(""), Value::number(9)) &&
              !m.put(Value::string("iron"), Value::number(4)) && m.items().size() == 3 && m.items()[static_cast<size_t>(m.find(Value::string("iron")))].as_float() == 4.0,
          "a map keeps one value for each key");
    Value back;
    check(parse_literal(by_text, literal_text(m), back) && equals(m, back), "a map survives its text, odd keys included: " + literal_text(m));
    Value copy = clone(m);
    check(copy.take(Value::string("iron")) && !copy.take(Value::string("iron")) && m.items().size() == 3 && !equals(m, copy), "a copy of a map is its own");
    Value s = Value::collection(names);
    for (const char* n : {"c", "a", "b", "a"}) s.put(Value::string(n));
    check(display_string(s) == "{a, b, c}" && parse_literal(names, literal_text(s), back) && equals(s, back), "a set has each thing once, in order: " + display_string(s));
    {   // many
        Value big = Value::collection(Type(kInt).as_map(Form::MapInt));
        for (int i = 0; i < 20000; ++i) big.put(Value::integer((i * 7919) % 20011), Value::integer(i));
        bool all = big.items().size() == 20000;
        for (int i = 0; i < 20000; i += 37) { const int at = big.find(Value::integer((i * 7919) % 20011)); all = all && at >= 0 && big.items()[static_cast<size_t>(at)].as_int() == i; }
        check(all, "20,000 entries are all found again");
    }
    {   // a struct says what its members are, so it can be read without its definition
        const Type st(Kind::Struct, false, 1);
        Value      v = Value::default_of(st);
        v.fields() = {Value::integer(5), Value::string("x|y"), Value::vec3({1, 2, 3}), Value::array(kInt, {Value::integer(1), Value::integer(2)})};
        check(parse_literal(st, literal_text(v), back) && equals(v, back), "a struct survives its text: " + literal_text(v));
        EntityText names_of;
        names_of.write = [](uint32_t e) { return "id" + std::to_string(e * 10); };
        names_of.read  = [](std::string_view t) { return static_cast<uint32_t>(std::atoi(std::string(t.substr(2)).c_str()) / 10); };
        v.fields() = {Value::entity(7)};
        check(literal_text(v, &names_of) == "entity:id70" && parse_literal(st, "entity:id70", back, &names_of) && equals(v, back), "with objects by another name where that is asked for");
    }

    Rig r; Graph& g = r.events();
    r.script.structs.push_back(StructDef{"Item", {{"count", kInt, Value::integer(1)}, {"name", kString, Value::string("stone")}}});
    const Type item(Kind::Struct, false, 1);
    Value one = Value::default_of(item);
    one.fields() = {Value::integer(12)};               // the second member was added to the struct later
    r.script.add_variable("one", item, one);
    Value shop = Value::collection(item.as_map(Form::MapString));
    shop.put(Value::string("axe"), one);
    r.script.add_variable("shop", item.as_map(Form::MapString), shop);
    r.script.add_variable("gold", by_text, m);
    r.script.add_variable("seen", names);
    const int ev = node(g, "event.begin_play"), set = node(g, "map.set"), gold = node(g, "var.get", "gold");
    lit(g, set, "Key", Value::string("wood")); lit(g, set, "Value", Value::number(2.5));
    const int loop = node(g, "flow.for_each_map"), p = print_node(g), add = node(g, "set.add"), seen = node(g, "var.get", "seen");
    g.link(ev, "Then", set, "In"); g.link(gold, "Value", set, "Map"); g.link(set, "Then", loop, "In"); g.link(gold, "Value", loop, "Map");
    g.link(loop, "Loop Body", p, "In"); g.link(loop, "Value", p, "Text"); g.link(p, "Then", add, "In"); g.link(seen, "Value", add, "Set"); g.link(loop, "Key", add, "Item");
    const int get = node(g, "map.get"), has = node(g, "set.has"), p2 = print_node(g), p3 = print_node(g), p4 = print_node(g);
    g.link(gold, "Value", get, "Map"); lit(g, get, "Key", Value::string("wood"));
    g.link(seen, "Value", has, "Set"); lit(g, has, "Item", Value::string("wood"));
    const int cnt = node(g, "map.count"), sg = node(g, "var.get", "shop");
    g.link(sg, "Value", cnt, "Map");
    g.link(loop, "Completed", p2, "In"); g.link(get, "Value", p2, "Text"); chain(g, {p2, p3, p4}); g.link(has, "Result", p3, "Text"); g.link(cnt, "Count", p4, "Text");
    check(r.build(), "nodes about maps and sets take their types from the wires: " + r.first_error());
    if (!r.inst) return;
    check(r.run() == "9.0,1.0,4.0,2.5,2.5,true,1", "set, go through, find, has, count: " + r.host.joined());
    check(r.inst->variable("one")->fields().size() == 2 && r.inst->variable("one")->fields()[0].as_int() == 12 && r.inst->variable("one")->fields()[1].str() == "stone",
          "a struct variable starts with its own values, and the definition's where it has none");
    check(r.inst->variable("shop")->items()[0].fields().size() == 2, "so do the structs in a map");
    check(r.prog.vars[2].def.items().size() == 3 && r.inst->variable("gold")->items().size() == 4, "the default itself is not written to");
    Script read;
    check(from_text(to_text(r.script), read) && to_text(read) == to_text(r.script) && equals(read.variables[1].def, shop), "all of it is in the file");
    drop_member(read, item, 0);
    check(read.variables[0].def.fields().empty() && read.variables[1].def.items()[0].fields().empty() && shop.items()[0].fields().size() == 1,
          "a member taken out of a struct is taken out of every value of it");
    {
        Rig q; Graph& h = q.events();
        q.script.add_variable("gold", by_text);
        const int e = node(h, "event.begin_play"), a = node(h, "array.add"), v = node(h, "var.get", "gold");
        h.link(e, "Then", a, "In"); h.link(v, "Value", a, "Array");
        check(!q.build() && q.has_error("cannot connect"), "a map does not go into a node for arrays");
    }
    WatchNames w;
    for (const VarInfo& v : r.prog.vars) w.names.push_back(v.name);
    w.value = [&](const std::string& name) -> const Value* { return r.inst->variable(name); };
    const auto shown = [&](const char* text) { Value v; std::string why; return work_out(r.prog, text, w, v, why) ? shown_value(r.prog, v) : "? " + why; };
    check(shown("gold[\"wood\"] * 2") == "5.0" && shown("gold.count") == "4" && shown("shop[\"axe\"].name") == "stone" && shown("shop") == "{axe: {count: 12, name: stone}}" &&
              shown("gold[\"gone\"]").front() == '?' && shown("seen").front() == '{', "a watch looks into maps by their key: " + shown("shop"));
}

/// A macro with the pins it is given; its Inputs node is 1, its Outputs node 2.
Graph& add_macro(Script& s, const char* name, std::vector<Param> in, std::vector<Param> out) {
    Graph& m  = s.add_graph(GraphKind::Macro, name);
    m.inputs  = std::move(in);
    m.outputs = std::move(out);
    node(m, "fn.entry");
    node(m, "fn.return");
    return m;
}

void test_macros() {
    std::printf("-- macros\n");
    const Param in{"In", kExec, {}}, then{"Then", kExec, {}};
    {
        // Two ways out, a value in and one back: "Is it big?".
        Rig r;
        add_macro(r.script, "sort", {in, Param{"x", kFloat, Value::number(5)}}, {Param{"Big", kExec, {}}, Param{"Small", kExec, {}}, Param{"twice", kFloat, Value::number(0)}});
        {
            Graph& m = *r.script.find_graph("sort");
            const int br = node(m, "flow.branch"), gt = node(m, "math.greater"), mul = node(m, "math.mul");
            m.find(gt)->targ = m.find(mul)->targ = kFloat;
            lit(m, gt, "B", Value::number(10)); lit(m, mul, "B", Value::number(2));
            m.link(1, "In", br, "In"); m.link(1, "x", gt, "A"); m.link(gt, "Result", br, "Condition");
            m.link(br, "True", 2, "Big"); m.link(br, "False", 2, "Small");
            m.link(1, "x", mul, "A"); m.link(mul, "Result", 2, "twice");
        }
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), a = node(g, "macro.use", "sort"), b = node(g, "macro.use", "sort");
        const int big = print_node(g, "big"), small = print_node(g, "small"), t = print_node(g);
        lit(g, b, "x", Value::integer(40));
        g.link(ev, "Then", a, "In"); g.link(a, "Small", small, "In"); g.link(small, "Then", b, "In"); g.link(b, "Big", big, "In");
        chain(g, {big, t}); g.link(b, "twice", t, "Text");
        check(r.build() && r.run() == "small,big,80.0", "a macro goes out at different places and gives values back: " + r.first_error() + r.host.joined());
        check(r.prog.uses.size() == 2 && r.prog.uses[0].node == a && r.prog.uses[1].node == b && r.prog.fns.size() == 1, "it is written out where it is used, not called");
        Script again;
        check(from_text(to_text(r.script), again) && again.graphs[0].kind == GraphKind::Macro && to_text(again) == to_text(r.script), "a macro survives the file");
        check(rename_param(r.reg, r.script, 0, false, "Big", "Large") && rename_param(r.reg, r.script, 0, true, "x", "value") && r.build() && r.run() == "small,big,80.0",
              "its pins can be renamed, flow pins too: " + r.first_error());
        check(find_uses(r.reg, r.script, NameOf::Macro, "sort").size() == 2, "every use of a macro is found");
        r.script.find_graph("sort")->outputs.pop_back();
        check(!r.build() && r.has_error("has no output 'twice'"), "a wire to a pin the macro does not have any more is an error at the node");
    }
    {
        // It waits, and it has its own state and variables for each use.
        Rig r;
        add_macro(r.script, "pause", {in}, {then});
        {
            Graph& m = *r.script.find_graph("pause");
            m.locals.push_back(Variable{"n", kInt, Value::integer(0), false, {}, {}});
            const int get = node(m, "local.get", "n"), add = node(m, "math.add"), set = node(m, "local.set", "n"), p = print_node(m), d = node(m, "flow.delay");
            m.find(add)->targ = kInt; lit(m, add, "B", Value::integer(1)); lit(m, d, "Duration", Value::number(1));
            m.link(1, "In", set, "In"); m.link(get, "Value", add, "A"); m.link(add, "Result", set, "Value");
            chain(m, {set, p, d}); m.link(set, "Value", p, "Text"); m.link(d, "Completed", 2, "Then");
        }
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), a = node(g, "macro.use", "pause"), b = node(g, "macro.use", "pause"), p = print_node(g, "end");
        chain(g, {ev, a, b, p});
        check(r.build(), "a macro may wait in an event graph: " + r.first_error());
        r.run(); r.vm.tick(1.1); r.vm.tick(1.1);
        const std::string once = r.host.joined();
        r.run(); r.vm.tick(1.1); r.vm.tick(1.1);
        check(once == "1,1,end" && r.host.joined() == "2,2,end", "each use has its own variables, and keeps them: " + once + " then " + r.host.joined());

        Graph& f = r.script.add_graph(GraphKind::Function, "f");
        const int en = node(f, "fn.entry"), u = node(f, "macro.use", "pause");
        chain(f, {en, u});
        check(!r.build() && r.has_error("in the macro 'pause'") && r.has_error("cannot wait") && r.msgs[0].graph == 2 && r.msgs[0].node == u,
              "in a function it may not, and that is said at the node that uses it");
    }
    {
        // Macros in macros, and one that uses itself.
        Rig r;
        add_macro(r.script, "say", {in, Param{"what", Type(Kind::Any), {}}}, {then});
        { Graph& m = *r.script.find_graph("say"); const int p = print_node(m); m.link(1, "In", p, "In"); m.link(1, "what", p, "Text"); m.link(p, "Then", 2, "Then"); }
        add_macro(r.script, "twice", {in, Param{"n", kInt, Value::integer(7)}}, {then});
        {
            Graph& m = *r.script.find_graph("twice");
            const int a = node(m, "macro.use", "say"), b = node(m, "macro.use", "say");
            m.link(1, "In", a, "In"); chain(m, {a, b}); m.link(b, "Then", 2, "Then"); m.link(1, "n", a, "what"); m.link(1, "n", b, "what");
        }
        Graph& g = r.events();
        const int ev = node(g, "event.begin_play"), a = node(g, "macro.use", "twice"), v = node(g, "macro.use", "say"), vec = node(g, "vec3.make");
        chain(g, {ev, a, v}); g.link(vec, "Result", v, "what");
        check(r.build() && r.run().rfind("7,7,", 0) == 0 && r.host.out.size() == 3, "macros in macros; a pin of any type takes what it is wired to: " + r.first_error() + r.host.joined());
        // Through the debugger: stop inside, see the way out.
        const int pn = 3;
        r.vm.set_breakpoint(&r.prog, 0, pn, true);
        r.run();
        const auto calls = r.vm.calls();
        check(r.vm.state() == RunState::Paused && calls.size() == 3 && calls[0].at.graph == 0 && calls[0].at.node == pn && calls[1].at.graph == 1 && calls[1].at.node == 3 &&
                  calls[2].at.graph == 2 && calls[2].at.node == a && calls[2].depth == 0, "a breakpoint in a macro stops in every use, and the calls show where it is used");
        r.vm.resume(VM::Step::Over);
        check(r.vm.state() == RunState::Paused && r.vm.paused_at().node == 2 && r.vm.paused_at().graph == 0, "a step goes on to the macro's Outputs");
        r.vm.resume();
        check(r.vm.paused_at().use != calls[0].at.use && r.vm.paused_at().node == pn, "and the next stop is the second use");
        r.vm.abort();

        Graph& m = *r.script.find_graph("say");
        const int self = node(m, "macro.use", "twice"); m.link(1, "In", self, "In");
        m.links.erase(m.links.begin());
        check(!r.build() && r.has_error("uses itself"), "a macro that uses itself is an error");
        node(m, "event.tick");
        check(!r.build() && r.has_error("an event cannot be in a macro"), "and so is an event in one");
    }
    {
        // Nodes become a macro: two ways in, a wait, two ways out.
        Rig r; Graph& g = r.events();
        r.script.add_variable("n", kInt, Value::integer(3));
        const int ev = node(g, "event.begin_play"), e2 = node(g, "event.custom", "two"), gate = node(g, "flow.gate"), d = node(g, "flow.delay"), get = node(g, "var.get", "n"), p = print_node(g), after = print_node(g, "after");
        lit(g, d, "Duration", Value::number(1));
        g.link(ev, "Then", gate, "Enter"); g.link(e2, "Then", gate, "Close"); g.link(gate, "Exit", p, "In"); g.link(get, "Value", p, "Text"); chain(g, {p, d}); g.link(d, "Completed", after, "In");
        r.build();
        const auto run = [&] { std::string s = r.run(); r.vm.tick(1.1); s = r.host.joined(); r.run("two"); return s + "|" + r.run(); };
        const std::string was = run();
        const Collapsed c = collapse_to_macro(r.reg, r.script, r.script, 0, {gate, d, p}, "Doorway");
        check(c.why.empty() && r.build() && run() == was && was == "3,after|", "nodes with two ways in and a wait become a macro, and the script does the same: " + c.why + r.first_error());
        const Graph& m = r.script.graphs[static_cast<size_t>(c.function)];
        check(m.inputs.size() == 3 && m.outputs.size() == 1, "one pin for each place the flow comes in, and for the value");
        check(!collapse_to_macro(r.reg, r.script, r.script, 0, {ev}, "X").why.empty(), "an event stays outside");
    }
    {
        // From a library, and a parent's macro of the same name.
        Files f;
        Script& lib = f.add("lib");
        { Graph& m = add_macro(lib, "hello", {in}, {then}); const int p = print_node(m, "lib"); m.link(1, "In", p, "In"); m.link(p, "Then", 2, "Then"); }
        Script& base = f.add("base");
        { Graph& m = add_macro(base, "hi", {in}, {then}); const int p = print_node(m, "base"); m.link(1, "In", p, "In"); m.link(p, "Then", 2, "Then"); }
        { Graph& g = base.graphs[0]; const int ev = node(g, "event.custom", "greet"), u = node(g, "macro.use", "hi"); chain(g, {ev, u}); }
        Script& s = f.add("user");
        s.parent = "base"; s.imports = {"lib"};
        { Graph& m = add_macro(s, "hi", {in}, {then}); const int p = print_node(m, "own"); m.link(1, "In", p, "In"); m.link(p, "Then", 2, "Then"); }
        { Graph& g = s.graphs[0]; const int ev = node(g, "event.begin_play"), a = node(g, "macro.use", "hello"), b = node(g, "macro.use", "hi"), c = node(g, "event.call", "greet"); chain(g, {ev, a, b, c}); }
        check(f.build("user") && f.run() == "lib,own,base", "macros come from libraries and parents, and each script uses its own: " + f.error + f.host.joined());
    }
}

void test_interfaces() {
    std::printf("-- interfaces\n");
    Files f;
    // What it promises: a function with a struct in it, and an event.
    Script& door = f.add("scripts/Door.lgraph");
    door.is_interface = true;
    door.enums.push_back(EnumDef{"State", {"Shut", "Open"}});
    door.structs.push_back(StructDef{"Key", {Param{"name", kString, Value::string("none")}, Param{"state", Type(Kind::Enum, false, 1), Value::enumeration(1, 0)}}});
    const Type key(Kind::Struct, false, 1);
    {
        Graph& fn = door.add_graph(GraphKind::Function, "open");
        fn.inputs = {Param{"key", key, Value::default_of(key)}}; fn.outputs = {Param{"ok", kBool, Value::boolean(false)}};
        const int en = node(fn, "fn.entry"), p = print_node(fn, "it does not open"), ret = node(fn, "fn.return");
        chain(fn, {en, p, ret});
        const int ev = node(door.graphs[0], "event.custom", "knock");
        door.graphs[0].find(ev)->params = {Param{"times", kInt, Value::integer(0)}};
    }
    // One that keeps it all (its own types are numbered differently), one that leaves a function out.
    Script& gate = f.add("gate");
    gate.enums.push_back(EnumDef{"Colour", {"Red", "Green"}});
    gate.structs.push_back(StructDef{"Size", {Param{"w", kFloat, Value::number(1)}}});
    gate.interfaces = {"scripts/Door.lgraph"};
    const std::vector<Promise> all = promises_of(door);
    std::string why;
    check(all.size() == 2 && kept(gate, door, all[0], why) == Kept::Missing, "what an interface promises, and that a script does not have it");
    for (const Promise& p : all) keep(gate, door, p);
    check(kept(gate, door, all[0], why) == Kept::Yes && kept(gate, door, all[1], why) == Kept::Yes && gate.structs.size() == 2 && gate.structs[1].name == "Key" &&
              gate.structs[1].fields[1].type == Type(Kind::Enum, false, 2), "it can be given to the script, types and all: " + why);
    {
        Graph& fn = *gate.find_graph("open");
        const int br = node(fn, "struct.break"), p = print_node(fn), q = print_node(fn);
        fn.find(br)->targ = Type(Kind::Struct, false, 2);
        fn.links.clear();
        chain(fn, {1, p, q, 2}); fn.link(1, "key", br, "Struct"); fn.link(br, "name", p, "Text"); fn.link(br, "state", q, "Text"); lit(fn, 2, "ok", Value::boolean(true));
    }
    Script& wall = f.add("wall");
    wall.interfaces = {"scripts/Door.lgraph"};
    Script& plain = f.add("plain");

    // Whoever calls: with pins from the interface.
    Script& who = f.add("who");
    Graph&  g = who.graphs[0];
    const int ev = node(g, "event.custom", "go"), call = node(g, "fn.call_remote", "open"), p = print_node(g), has = node(g, "interface.implements"), q = print_node(g);
    g.find(ev)->params = {Param{"at", kEntity, {}}};
    g.find(call)->iface = "scripts/Door.lgraph";
    const ScriptLoader load = [&](const std::string& n, Script& o) { const auto it = f.files.find(n); if (it == f.files.end()) return false; o = it->second; return true; };
    check(refresh_interface_pins(who, load) && g.find(call)->params.size() == 1 && g.find(call)->results.size() == 1 && who.structs.size() == 1 && !refresh_interface_pins(who, load),
          "a call takes its pins from the interface");
    const int mk = node(g, "struct.make"); g.find(mk)->targ = Type(Kind::Struct, false, 1);
    lit(g, mk, "name", Value::string("gold")); lit(g, mk, "state", Value::enumeration(1, 1));
    lit(g, has, "Interface", Value::string("door"));
    chain(g, {ev, call, p, q}); g.link(ev, "at", call, "Target"); g.link(mk, "Struct", call, "key"); g.link(call, "ok", p, "Text");
    g.link(ev, "at", has, "Entity"); g.link(has, "Result", q, "Text");
    const int all_ev = node(g, "event.custom", "all"), objs = node(g, "interface.objects"), each = node(g, "flow.for_each"), each_p = print_node(g);
    lit(g, objs, "Interface", Value::string("Door"));
    g.link(all_ev, "Then", each, "In"); g.link(objs, "Objects", each, "Array"); g.link(each, "Loop Body", each_p, "In"); g.link(each, "Element", each_p, "Text");

    World w;
    std::string err;
    const auto place = [&](const char* name) {
        Linked l;
        w.add();
        if (!link(w.reg, f.files[name], load, l, &err)) return false;
        w.units.back()->script = l.script;
        return true;
    };
    const bool ok = place("who") && place("gate") && place("wall") && place("plain") && w.build();
    for (const auto& m : w.msgs) if (m.error) err += m.text + "; ";
    check(ok, "scripts with interfaces link and compile: " + err);
    if (!ok) return;
    const auto go = [&](uint32_t at) { const Value a = Value::entity(at); return w.fire(1, "go", &a, 1); };
    check(go(2) == "gold,Open,true,true", "the function of whoever promises it runs; a struct arrives with its members although each script numbers its types itself: " + w.joined());
    check(go(3) == "it does not open,false,true", "for a function the script does not have, the interface's own stands in: " + w.joined());
    check(go(4) == "false,false" && go(99) == "false,false", "an object that does not promise it gives the defaults: " + w.joined());
    w.fire(1, "all");
    check(w.out.size() == 2, "every object with the interface is found: " + w.joined());

    // The interface changes: callers follow, and a script that does not match any more is told so.
    Graph& open = *f.files["scripts/Door.lgraph"].find_graph("open");
    open.inputs[0].name = "with"; open.inputs.push_back(Param{"force", kFloat, Value::number(0)});
    check(kept(gate, f.files["scripts/Door.lgraph"], promises_of(f.files["scripts/Door.lgraph"])[1], why) == Kept::Different && why.find("force") != std::string::npos, "what is different is said: " + why);
    Linked l;
    check(link(w.reg, who, load, l, &err) && l.script.graphs[0].find(call)->params.size() == 2, "a caller has the new pins at once");
    Program prog; std::vector<CompileMessage> msgs;
    check(compile(w.reg, l.script, prog, msgs), "and its wires stay on a pin that only got another name");
    Script again;
    check(from_text(to_text(who), again) && again.graphs[0].find(call)->iface == "scripts/Door.lgraph" && from_text(to_text(f.files["scripts/Door.lgraph"]), again) && again.is_interface &&
              from_text(to_text(gate), again) && again.interfaces.size() == 1, "interfaces survive the file");
    (void)plain;
}

void test_speed() {
    std::printf("-- speed (informational)\n");
    Rig r; Graph& g = r.events();
    r.script.add_variable("sum", kFloat);
    const int ev = node(g, "event.begin_play"), fl = node(g, "flow.for");
    lit(g, fl, "Last Index", Value::integer(199999));
    const int get = node(g, "var.get", "sum"), add = node(g, "math.add"), set = node(g, "var.set", "sum");
    g.link(ev, "Then", fl, "In"); g.link(fl, "Loop Body", set, "In");
    g.link(get, "Value", add, "A"); g.link(fl, "Index", add, "B"); g.link(add, "Result", set, "Value");
    r.build();
    r.vm.instruction_budget = 100'000'000;
    const auto t0 = std::chrono::steady_clock::now();
    r.run();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const double sum = r.inst->variable("sum")->as_float();
    check(sum == 199999.0 * 200000.0 / 2.0, "200,000 loop passes compute the right sum");
    std::printf("     200,000 passes (get, convert, add, set) in %.1f ms = %.0f ns per pass\n", ms, ms * 1e6 / 200000.0);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== vscript_check: visual scripting core ===\n");
    test_values();
    test_flow();
    test_state_nodes();
    test_pure_and_variables();
    test_functions_and_events();
    test_between_scripts();
    test_waits();
    test_timeline();
    test_user_types();
    test_linking();
    test_errors();
    test_text();
    test_editing();
    test_debugger();
    test_tools();
    test_collections();
    test_macros();
    test_interfaces();
    test_speed();
    if (g_fail) {
        std::printf("vscript_check: %d FAILED, %d passed\n", g_fail, g_pass);
        return 1;
    }
    std::printf("vscript_check: ALL OK (%d checks)\n", g_pass);
    return 0;
}
