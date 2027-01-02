#pragma once
// The call stacks in a crash or hang report on Linux, in the same lines as on Windows:
//     #03  editor               +0x00298541  symbol+0x12   [0x...]
// so `gws crash` groups reports of both systems alike. Another thread is asked with a
// signal to write its own stack down; nothing here allocates inside that signal.

#include <string>

namespace gws::diag::linux_stacks {

/// Once, before anything can crash: backtrace() loads a library the first time, and a
/// crash is no moment for that. Also gives this thread a stack of its own for signals,
/// without which a program that ran out of stack could report nothing.
void prepare();

/// This thread's stack. `from`: an address on it where it starts (where it crashed, or
/// the caller to begin with), so that the handler's own calls are left out.
std::string here(const char* what, const void* from);

/// Where the program was when the signal came (`context` as a handler gets it).
const void* address_of(const void* context);

/// The thread to ask with stack_of(): the calling one.
int this_thread();
std::string stack_of(int thread, const char* what);

/// All but the calling thread and `but`, 16 at most.
std::string other_threads(int but = 0);

std::string memory();         // one line
std::string system();         // lines for the report's "system"

}  // namespace gws::diag::linux_stacks
