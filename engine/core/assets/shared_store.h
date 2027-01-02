#pragma once

// ====================
// SharedStore -- finished work that several computers have together
// ====================
//
// What one computer has made of a model (its levels of detail, its collision shape), another one
// or the build server need not make again. The place is a folder that all of them see (a network
// drive, a synchronized folder, a build server's cache) or a web address, where GET fetches a file
// and PUT puts one there. KeptFiles asks here for what is not on this computer, by the hash of the
// contents it was made of, and checks what it gets like a file of its own (kept_files.h).
//
// Nobody waits for what is given: it is written by a thread of its own. A place that does not
// answer is left alone until the next start.

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gws::assets {

/// Runs curl, which Windows and every Linux bring, told by its input: no pass and no address is in a
/// list of running programs. Its exit code (0: done); -1: it did not start.
int run_curl(const std::string& what);
/// A value for a line of that input.
std::string curl_quoted(const std::string& s);

class SharedStore {
public:
    struct Counts { size_t found = 0, missing = 0, given = 0; };

    /// A folder or an http(s) address; empty: none, which is how it starts. `give`: also put there
    /// what is made here. `pass`: goes along to a web address as "Authorization: Bearer".
    void use(std::string place, bool give = true, std::string pass = {});
    bool on() const;
    std::string place() const;
    /// From any thread. False: it is not there, or the place does not answer.
    bool get(const std::string& name, std::vector<unsigned char>& bytes);
    void put(const std::string& name, std::vector<unsigned char> bytes);
    /// Waits until everything given so far is there (or could not be put there).
    void finish();
    /// Why it is not used any more; empty while all is well.
    std::string trouble() const;
    Counts counts() const;

private:
    struct Place { std::string at, pass; bool web = false, give = false; size_t turn = 0; };
    void writes();
    void give_up(const Place& p, const std::string& why, bool only_giving);

    mutable std::mutex      m_;
    std::condition_variable more_, done_;
    Place                   place_;
    bool                    no_get_ = false, no_put_ = false, running_ = false, busy_ = false;
    std::string             trouble_;
    std::deque<std::pair<std::string, std::vector<unsigned char>>> waiting_;
    size_t                  waiting_bytes_ = 0;
    Counts                  counts_;
};

/// The one of this program. Never destroyed: a thread may still be writing when the program ends.
SharedStore& shared_store();
/// GWS_SHARED_CACHE, GWS_SHARED_CACHE_GIVE=0 and GWS_SHARED_CACHE_PASS, for a build server and for
/// tests: they come before `place` and `give`.
void use_shared_store(std::string place, bool give);

}  // namespace gws::assets
