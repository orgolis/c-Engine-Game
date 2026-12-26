// ============================================================================
// assistant_check -- what an AI assistant sends to the open editor arrives whole, is read as
// it was meant, and several changes are one undo step or none.
//
//   1. The link: texts there and back, big ones, one after the other, nobody there, an editor
//      that is closed while somebody waits.
//   2. Requests and blocks (assistant_text.h), and what is wrong with them.
//   3. A group of undo steps.
// ============================================================================
#include "assistant_text.h"
#include "gws/platform/local_link.h"
#include "undo_redo_manager.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    ok ? ++g_pass : ++g_fail;
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
}

void link() {
    using namespace gws::platform;
    using namespace std::chrono_literals;
    std::printf("1. The link\n");
    const std::string name = "check-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() % 1000000007);
    std::string answer;
    check(!local_server_there(name) && ask_local(name, "x", answer, 1.0) == LinkResult::NobodyThere, "with nobody there it says so at once");
    LocalServer server;
    std::atomic<int> woken{0};
    check(server.open(name, [&] { ++woken; }) && local_server_there(name), "a server is there once it listens");
    LocalServer other;
    check(!other.open(name), "a second one cannot take its name");

    std::atomic<bool> stop{false};
    std::thread program([&] {                  // the editor's frames
        while (!stop) {
            if (auto r = server.take()) server.answer("<" + *r + ">");
            std::this_thread::sleep_for(1ms);
        }
    });
    check(ask_local(name, "state", answer, 5.0) == LinkResult::Ok && answer == "<state>", "a question comes back answered");
    const std::string big(5u << 20, 'y');
    check(ask_local(name, big, answer, 10.0) == LinkResult::Ok && answer == "<" + big + ">", "five megabytes, too");
    check(ask_local(name, "", answer, 5.0) == LinkResult::Ok && answer == "<>", "and nothing at all");
    std::atomic<int> right{0};
    std::vector<std::thread> many;
    for (int i = 0; i < 8; ++i)
        many.emplace_back([&, i] {
            std::string a;
            for (int k = 0; k < 10; ++k) {
                const std::string q = std::to_string(i * 100 + k);
                if (ask_local(name, q, a, 10.0) == LinkResult::Ok && a == "<" + q + ">") ++right;
            }
        });
    for (auto& t : many) t.join();
    check(right == 80 && woken == 83, "eight at the same time each get their own answers (" + std::to_string(right) + " of 80)");
    stop = true;
    program.join();

    LinkResult r = LinkResult::Ok;
    std::thread waits([&] { std::string a; r = ask_local(name, "slow", a, 30.0); });
    while (woken < 84) std::this_thread::sleep_for(1ms);
    const auto from = std::chrono::steady_clock::now();
    server.close();
    waits.join();
    const bool quick = std::chrono::steady_clock::now() - from < 5s;
    check(quick && !local_server_there(name), "closing does not wait for an answer, and nobody waits on");
    check(server.open(name) && ask_local(name, "x", answer, 0.3) != LinkResult::Ok, "a program that does not answer: the one who asks gives up");
}

void text() {
    using namespace schizo::editor::assistant;
    std::printf("2. Requests\n");
    const Request r = request_of("find name=\"Old Lamp\" has=Light\n[SET #1]\nA=1\n");
    check(r.verb == "find" && r.words == std::vector<std::string>{"name=Old Lamp", "has=Light"} && r.body == "[SET #1]\nA=1\n", "a line with its words, and what is below it");
    std::vector<Block> b;
    check(blocks_of("; a note\n[SET #12]\nLIGHT_INTENSITY = 5\n\n[ADD]\nNAME=A = B\nAT=1,2,3\n[DELETE Old Lamp]\r\n", b).empty() && b.size() == 3 &&
          b[0].who == "#12" && b[0].at == 2 && *b[0].find("LIGHT_INTENSITY") == "5" && b[1].lines.size() == 2 && *b[1].find("NAME") == "A = B" &&
          b[2].what == Block::What::Delete && b[2].who == "Old Lamp", "blocks with their lines");
    const auto wrong = [](const char* t) { std::vector<Block> x; return blocks_of(t, x); };
    check(wrong("A=1").find("line 1") == 0 && wrong("[SET #1]\nwhat").find("line 2") == 0 && !wrong("[SET]\nA=1").empty() && !wrong("[MOVE #1]").empty() &&
          !wrong("[SET #1\nA=1").empty() && !wrong("[ADD Lamp]").empty() && !wrong("  \n").empty(), "what is wrong is said with its line");
    float v[3];
    check(numbers("1, -2.5,3e1", 3, v) && v[1] == -2.5f && v[2] == 30.0f && !numbers("1,2", 3, v) && !numbers("1,2,3,4", 3, v) && !numbers("1,2,nan", 3, v) && !numbers("", 1, v),
          "numbers: as many as there should be, and finite");
    check(same_value("3", "3.0") && same_value("0.1,2|a", "0.100000001,2.0|a") && !same_value("3", "4") && !same_value("Lamp", "lamp") && !same_value("1", "") && !same_value("1,2", "1"),
          "3 is 3.0, and Lamp is not lamp");
}

void group() {
    using namespace schizo::editor;
    std::printf("3. Several changes as one step\n");
    std::string s;
    const auto add = [&](UndoRedoManager& m, char c) {
        m.ExecuteCommand(std::make_unique<FunctionCommand>([&s, c] { s += c; }, [&s] { s.pop_back(); }, std::string("add ") + c));
    };
    const auto name = [](const std::vector<std::string>& all) { return all.front() + " and " + std::to_string(all.size() - 1) + " more"; };
    UndoRedoManager m;
    add(m, 'a');
    m.BeginGroup(); add(m, 'b'); add(m, 'c'); m.EndGroup(name);
    check(s == "abc" && m.GetUndoCount() == 2 && m.GetUndoDescription() == "Undo: add b and 1 more", "they are one step with one name");
    m.Undo();
    const bool one = s == "a";
    m.Redo();
    check(one && s == "abc", "undone and redone together, in their order");
    m.Undo();
    m.BeginGroup(); add(m, 'x'); add(m, 'y'); m.CancelGroup();
    check(s == "a" && m.GetUndoCount() == 1 && m.CanRedo(), "given up in the middle: nothing has happened, and what could be redone still can");
    m.BeginGroup(); m.EndGroup(name);
    check(m.GetUndoCount() == 1 && m.CanRedo(), "a group of nothing is no step");
}
}  // namespace

int main() {
    std::printf("=== assistant_check ===\n");
    link();
    text();
    group();
    std::printf("\n%d passed, %d failed\n%s assistant_check\n", g_pass, g_fail, g_fail ? "FAIL" : "OK");
    return g_fail ? 1 : 0;
}
