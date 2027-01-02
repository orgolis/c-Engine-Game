#pragma once

// ============================================================================
// vscript/watch.h -- works out what somebody typed while a script runs:
//
//     health            health / max_health * 100      bag[2].count
//     not open and key  length(velocity) > 4           count(bag)
//
// It reads and changes nothing: no flow, no calls into the script or the game.
// A name may have spaces in it, as variables do.
// ============================================================================

#include "vscript/program.h"
#include "vscript/value.h"

#include <functional>
#include <string>
#include <vector>

namespace schizo::vs {

struct WatchNames {
    std::vector<std::string>                          names;   // what there is
    std::function<const Value*(const std::string&)>   value;   // null: not now
};

/// False, with the reason in `why`, when it cannot be worked out.
bool work_out(const Program& program, const std::string& text, const WatchNames& names, Value& out, std::string& why);

/// A value as somebody debugging reads it: a choice by its name, a struct with its members.
std::string shown_value(const Program& program, const Value& v);

}  // namespace schizo::vs
