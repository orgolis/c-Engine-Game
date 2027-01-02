#pragma once

// ============================================================================
// vscript/program.h -- what a Script compiles to.
// ============================================================================
//
// A Program is flat bytecode for a register machine. Function 0 is the "event
// unit": every event graph of the script, compiled together, sharing one set of
// registers that live as long as the instance does. That is what lets a Delay
// in the middle of an event resume later with every pin value still there.
// Functions 1..n are the script's functions; each call gets a fresh frame.
//
// Exec flow is compiled to jumps. A chain of nodes ends in OP_END, which pops a
// continuation (pushed by Sequence and by loops, so they regain control when
// the chain they started finishes) or, when there is none, leaves the frame.

#include "vscript/registry.h"
#include "vscript/value.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schizo::vs {

enum Op : uint16_t {
    OP_NOP = 0,
    OP_LOADK,    // R[a] = K[b]                       (arrays are copied so the constant stays intact)
    OP_MOVE,     // R[a] = R[b]
    OP_COPY,     // R[a] = deep copy of R[b]
    OP_GETV,     // R[a] = variable b
    OP_SETV,     // variable a = deep copy of R[b]
    OP_SELF,     // R[a] = the instance's entity
    OP_CONV,     // R[a] = R[b] converted to type T[c]
    OP_JMP,      // pc = a
    OP_JMPT,     // if R[a] is true: pc = b
    OP_JMPF,     // if R[a] is false: pc = b
    OP_PUSHC,    // push continuation a
    OP_END,      // end of an exec chain: pop a continuation, else leave the frame
    OP_CALLN,    // native N[a], inputs at R[b...], outputs at R[c...]
    OP_CALLF,    // function a, arguments at R[b...], results to R[c...]
    OP_CALLE,    // event a of this instance, arguments at R[b...]
    OP_RET,      // leave the function now (results are in its result registers)
    // per-instance node state (Do Once, Gate, Flip Flop, Delay ...)
    OP_STSET,    // state[a] = b
    OP_STLOAD,   // R[a] = Int(state[b])
    OP_STSTORE,  // state[a] = R[b] as an integer
    OP_JSTEQ,    // if state[a] == b: pc = c
    OP_LATENT,   // wait R[a] seconds, then run from pc b; state[c] marks it pending; d = 1 restarts a pending wait
    // arrays
    OP_ALEN,     // R[a] = Int(length of R[b])
    OP_AGET,     // R[a] = R[b][R[c]], or the element default when out of range
    OP_MKARR,    // R[a] = array of element type T[c] from R[b .. b+d)
    OP_SELECT,   // R[a] = R[b + clamp(R[c], 0, d-1)]
    // any type
    OP_EQ,       // R[a] = Bool(R[b] equals R[c])
    OP_NE,
    // Int
    OP_ADDI, OP_SUBI, OP_MULI, OP_DIVI, OP_MODI, OP_NEGI,
    OP_LTI, OP_LEI, OP_GTI, OP_GEI, OP_EQI, OP_NEI,
    // Float
    OP_ADDF, OP_SUBF, OP_MULF, OP_DIVF, OP_NEGF,
    OP_LTF, OP_LEF, OP_GTF, OP_GEF, OP_EQF, OP_NEF,
    // Bool
    OP_NOT, OP_AND, OP_OR, OP_XOR,
    // other instances (found through Host::find_instance)
    OP_SENDE,    // run event K[a] on the script of entity R[c], arguments R[b .. b+d)
    OP_GETVO,    // R[a] = variable K[c] of entity R[b]'s script, as type T[d]
    OP_SETVO,    // variable K[c] of entity R[a]'s script = R[b]
    OP_TIMELINE, // command d on timeline c (Program::timelines): duration R[a], loop R[b]
    OP_DISPATCH, // run every listener bound to dispatcher K[a] of this instance, arguments R[b .. b+d)
    OP_BIND,     // d=1 bind / d=0 unbind: dispatcher K[a] of entity R[b] (0 = this one) -> this script's event named R[c]
    OP_CALLFO,   // call function K[a] of entity R[b]: arguments R[b+1 ..], results to R[c ..]; d = nargs | nresults << 8
    OP_ENUMSTR,  // R[a] = the name of value R[b] in enum c (Program::enums)
    OP_MKSTRUCT, // R[a] = struct of type T[c] with fields R[b .. b+d)
    OP_FIELD,    // R[a] = field c of struct R[b]; the default of T[d] when the struct has no such field yet
    OP_SETFIELD, // field c of struct R[a] = R[b], in place
    OP_AKEY,     // R[a] = key R[c] of map R[b], counted from 0
    OP_COUNT_,
};

struct Instr {
    uint16_t op = OP_NOP;
    uint16_t d = 0;
    int32_t  a = 0, b = 0, c = 0;
};
static_assert(sizeof(Instr) == 16, "an instruction is 16 bytes");

struct FnInfo {
    std::string name;
    int  graph = -1;          // index into the script's graphs; -1 for the event unit
    int  entry = 0;           // first instruction
    int  nparams = 0;         // parameters are registers [0, nparams)
    int  nresults = 0;        // results are registers [result_base, result_base + nresults)
    int  result_base = 0;
    bool pure = false;
    std::vector<Value> proto; // initial value of every register
    std::vector<std::pair<std::string, int>> named;   // debug information: parameters and local variables, and their registers
    std::vector<int>   boxed; // registers whose initial value must be deep-copied per frame (arrays, structs)
};

struct EventInfo {
    std::string      name;
    int              entry = 0;       // instruction to start at, in the event unit
    std::vector<int> param_regs;      // event unit registers the arguments are copied into
    std::vector<Type> param_types;    // and the type each one must have
    bool             custom = false;  // a Custom Event node, as opposed to a host event
    int              graph = 0;
    int              node = 0;
};

struct VarInfo {
    std::string name;
    Type        type;
    Value       def;
    bool        exposed = false;
};

/// A node, as its author knows it. One inside a macro is in the macro's graph, and `use` says
/// for which of the places that use the macro this was compiled.
struct Where {
    int32_t graph = -1;
    int32_t node = 0;
    int32_t use = 0;          // 0: not in a macro; else Program::uses[use - 1] is the node that uses it
};

/// A Timeline node: a value that runs from 0 to 1 over a duration, with a flow
/// output every frame while it runs and one when it arrives.
struct TimelineInfo {
    int32_t slot = 0;        // state: 0 stopped, 1 running forward, 2 running backward
    int32_t out_base = 0;    // event unit registers: Alpha, then Time
    int32_t update_pc = 0;   // where the Update output continues
    int32_t finish_pc = 0;   // where the Finished output continues
    int32_t curve = 0;       // 0 linear, 1 ease in, 2 ease out, 3 ease in and out
};
enum : uint16_t { kTimelinePlay = 0, kTimelinePlayFromStart, kTimelineStop, kTimelineReverse, kTimelineReverseFromEnd };

/// Debug information: where a node keeps its data outputs. `base` is the
/// register of its first data output, in function `fn` (0 = the event unit,
/// whose registers live as long as the instance). Pure nodes have none: they
/// are computed where they are used.
struct NodeOutputs {
    int32_t graph = -1;
    int32_t node = 0;
    int32_t fn = 0;
    int32_t base = 0;
    int32_t use = 0;          // (see Where)
};

/// A member of a struct, for showing a value as text.
struct FieldInfo {
    std::string name;
    Type        type;
};

struct Program {
    std::string            name;
    std::vector<Instr>     code;
    std::vector<Where>     where;      // per instruction: the node it was compiled from
    std::vector<Where>     stmt;       // per instruction: the flow node whose run STARTS here (node 0: none).
                                       // Breakpoints and steps stop only at these: a node's own code is
                                       // interleaved with the pure nodes that feed it, so "the node changed"
                                       // happens several times while one node runs.
    std::vector<Value>     consts;
    std::vector<Type>      types;
    std::vector<const NodeDef*> natives;
    std::vector<FnInfo>    fns;        // [0] is the event unit
    std::vector<EventInfo> events;
    std::vector<VarInfo>   vars;
    std::vector<std::string> graph_names;
    int                    nstate = 0; // per-instance node state slots
    std::vector<NodeOutputs> outputs;  // debug information, one entry per node that keeps outputs
    std::vector<TimelineInfo> timelines;
    std::vector<std::vector<std::string>> enums;   // the names of each enum's choices, for showing a value as text
    std::vector<std::vector<FieldInfo>> structs;      // and the members of each struct
    std::vector<std::string> enum_names, struct_names;   // what they are called: how two scripts tell that they mean the same
    std::vector<Where>     uses;       // every node that uses a macro, also those in other macros
    std::vector<std::string> interfaces;   // the names of the interfaces the script promises to have (interface.h)

    /// `use`: which use of a macro, when the node is in one; the first when that one has none.
    const NodeOutputs* find_outputs(int graph, int node, int use = 0) const {
        const NodeOutputs* any = nullptr;
        for (const NodeOutputs& o : outputs) {
            if (o.graph != graph || o.node != node) continue;
            if (o.use == use) return &o;
            if (!any) any = &o;
        }
        return any;
    }

    int find_event(std::string_view n) const {
        for (size_t i = 0; i < events.size(); ++i)
            if (events[i].name == n) return static_cast<int>(i);
        return -1;
    }
    int find_function(std::string_view n) const {
        for (size_t i = 1; i < fns.size(); ++i)
            if (fns[i].name == n) return static_cast<int>(i);
        return -1;
    }
    int find_variable(std::string_view n) const {
        for (size_t i = 0; i < vars.size(); ++i)
            if (vars[i].name == n) return static_cast<int>(i);
        return -1;
    }
};

struct CompileMessage {
    bool        error = true;   // false: a warning
    int         graph = -1;     // index into the script's graphs
    int         node = 0;       // node id, 0 when the message is about the graph or script
    std::string text;
};

/// Compile `script` against `reg`. Returns true when there are no errors;
/// `messages` gets errors and warnings either way. On failure `out` is not
/// runnable.
bool compile(const Registry& reg, const Script& script, Program& out, std::vector<CompileMessage>& messages);

/// One line per instruction, for tests and for reading what the compiler did.
std::string disassemble(const Program& p);

}  // namespace schizo::vs
