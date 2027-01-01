#include "account.h"

#if __has_include(<nlohmann/json.hpp>)
#include <nlohmann/json.hpp>
#else
#include "json.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <wincred.h>
#include <winhttp.h>
#endif

namespace worldshaper {
namespace {

using json  = nlohmann::json;
using Clock = std::chrono::steady_clock;

// The project at Supabase. The key is made to be public: it only says which project is meant.
// What somebody may see or do is decided by who they are signed in as.
constexpr const char* kServer = "https://uthutqgrlqbacfzdmwcy.supabase.co";
constexpr const char* kKey    = "sb_publishable_lm5Z_XWlBqSPjjjsysuCKQ_zlDICrBB";

std::string setting(const char* name, const char* otherwise) {
    const char* v = std::getenv(name);
    return v && *v ? v : otherwise;
}

std::string text(const json& j, const char* key) {
    const auto it = j.is_object() ? j.find(key) : j.end();
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string url_part(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr("-._~", c)) out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

std::string from_url_part(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') out += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) { out += static_cast<char>(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
        else out += s[i];
    }
    return out;
}

/// What a page or the server said went wrong, in its own words when it has some.
std::string reason(const WebAnswer& a) {
    if (a.status == 0) return "No connection to the server.";
    const json j = json::parse(a.body, nullptr, false);
    for (const char* k : {"message", "msg", "error_description", "error"})
        if (auto t = text(j, k); !t.empty()) return t;
    return "The server answered with error " + std::to_string(a.status) + ".";
}

}  // namespace

// ---- One thread ---------------------------------------------------------------

struct Worker::Shared {
    std::mutex                        m;
    std::condition_variable           more;
    std::deque<std::function<void()>> work;
    bool                              started = false, end = false, working = false;
};

Worker::Worker() : s_(std::make_shared<Shared>()) {}

Worker::~Worker() {
    std::lock_guard lock(s_->m);
    s_->end = true;
    s_->work.clear();
    s_->more.notify_all();
}

void Worker::add(std::function<void()> work) {
    std::lock_guard lock(s_->m);
    s_->work.push_back(std::move(work));
    s_->more.notify_all();
    if (std::exchange(s_->started, true)) return;
    std::thread([s = s_] {
        std::unique_lock lock(s->m);
        for (;;) {
            s->more.wait(lock, [&] { return s->end || !s->work.empty(); });
            if (s->end) return;
            auto next  = std::move(s->work.front());
            s->work.pop_front();
            s->working = true;
            lock.unlock();
            try { next(); } catch (...) {}      // (each piece of work says itself what went wrong)
            next = nullptr;
            lock.lock();
            s->working = false;
        }
    }).detach();
}

bool Worker::busy() const {
    std::lock_guard lock(s_->m);
    return s_->working || !s_->work.empty();
}

// ---- What belongs to the system --------------------------------------------------

#ifdef _WIN32
namespace {

std::wstring wide(const std::string& s) {
    std::wstring w(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    return w;
}

struct Web {      // closes its handle
    HINTERNET h = nullptr;
    ~Web() { if (h) WinHttpCloseHandle(h); }
    operator HINTERNET() const { return h; }
};

std::string random_text(std::size_t letters) {
    static const char* from = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::vector<unsigned char> raw(letters);
    if (BCryptGenRandom(nullptr, raw.data(), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    std::string out;
    for (const auto b : raw) out += from[b & 63];
    return out;
}

/// SHA-256 of `of`, written in the letters of an address.
std::string hash_text(const std::string& of) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    unsigned char h[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    BCRYPT_HASH_HANDLE one = nullptr;
    const bool bad = BCryptCreateHash(alg, &one, nullptr, 0, nullptr, 0, 0) != 0 ||
                     BCryptHashData(one, reinterpret_cast<PUCHAR>(const_cast<char*>(of.data())), static_cast<ULONG>(of.size()), 0) != 0 ||
                     BCryptFinishHash(one, h, sizeof h, 0) != 0;
    if (one) BCryptDestroyHash(one);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (bad) return {};
    static const char* to = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    for (int i = 0; i < 32; i += 3) {
        const unsigned v = h[i] << 16 | (i + 1 < 32 ? h[i + 1] << 8 : 0) | (i + 2 < 32 ? h[i + 2] : 0);
        const int letters = i + 2 < 32 ? 4 : i + 1 < 32 ? 3 : 2;
        for (int k = 0; k < letters; ++k) out += to[v >> (18 - 6 * k) & 63];
    }
    return out;
}

// The sign-in that is kept: whose it is, and the key that gets a new pass. In the Credential
// Manager of whoever uses this computer; never in a file.
struct Kept { std::string user, key; };

std::wstring keep_name() { return wide(setting("GWS_ACCOUNT_STORE", "WorldShaper/account")); }

Kept kept() {
    Kept k;
    PCREDENTIALW c = nullptr;
    if (!CredReadW(keep_name().c_str(), CRED_TYPE_GENERIC, 0, &c)) return k;
    const std::string both(reinterpret_cast<const char*>(c->CredentialBlob), c->CredentialBlobSize);
    CredFree(c);
    if (const auto cut = both.find('\n'); cut != std::string::npos) k = {both.substr(0, cut), both.substr(cut + 1)};
    return k;
}

bool keep(const Kept& k) {
    std::string  both = k.user + "\n" + k.key;
    std::wstring name = keep_name(), who = L"WorldShaper";
    CREDENTIALW  c{};
    c.Type               = CRED_TYPE_GENERIC;
    c.TargetName         = name.data();
    c.UserName           = who.data();
    c.CredentialBlob     = reinterpret_cast<LPBYTE>(both.data());
    c.CredentialBlobSize = static_cast<DWORD>(both.size());
    c.Persist            = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&c, 0) != 0;
}

void forget() { CredDeleteW(keep_name().c_str(), CRED_TYPE_GENERIC, 0); }

/// A key for a new pass works once. The Hub and the editor have the same one: only one of them uses it at a time.
struct OneAtATime {
    HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\WorldShaperAccount");
    bool   mine = m && (WaitForSingleObject(m, 30000) | WAIT_ABANDONED) == WAIT_ABANDONED;
    ~OneAtATime() { if (mine) ReleaseMutex(m); if (m) CloseHandle(m); }
};

// The page that comes after signing in sends the browser to this computer, to an address that only
// exists as long as somebody waits here. It has a random name, so that no other page can guess it.
class Callback {
public:
    Callback() {
        WSADATA d;
        up_ = WSAStartup(MAKEWORD(2, 2), &d) == 0;
        name_ = random_text(32);
        if (!up_ || name_.empty()) return;
        listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family      = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);      // from this computer only
        int len = sizeof a;
        if (listen_ == INVALID_SOCKET || bind(listen_, reinterpret_cast<sockaddr*>(&a), len) != 0 || listen(listen_, 8) != 0 ||
            getsockname(listen_, reinterpret_cast<sockaddr*>(&a), &len) != 0) return;
        address = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/" + name_;
    }
    ~Callback() {
        if (listen_ != INVALID_SOCKET) closesocket(listen_);
        if (up_) WSACleanup();
    }
    std::string address;      // empty: it did not work

    /// The code the page brought. Empty with what went wrong in `bad` (empty too when `stop` ended it).
    std::string wait(const std::atomic<bool>& stop, std::string& bad) {
        const auto until = Clock::now() + std::chrono::minutes(10);
        while (!stop && Clock::now() < until) {
            if (!ready(listen_, 250)) continue;
            const SOCKET s = accept(listen_, nullptr, nullptr);
            if (s == INVALID_SOCKET) continue;
            std::string asked;
            char part[2048];
            while (asked.size() < 16384 && asked.find("\r\n\r\n") == std::string::npos && ready(s, 2000)) {
                const int n = recv(s, part, sizeof part, 0);
                if (n <= 0) break;
                asked.append(part, static_cast<std::size_t>(n));
            }
            const std::string start = "GET /" + name_ + "?";
            const bool ours = asked.compare(0, start.size(), start) == 0;
            std::string code;
            if (ours) {
                const std::string q = asked.substr(start.size(), asked.find(' ', start.size()) - start.size());
                code = value_of(q, "code");
                bad  = value_of(q, "error_description");
                if (code.empty() && bad.empty()) bad = "The sign-in was not finished.";
            }
            answer(s, ours, !code.empty());
            shutdown(s, SD_SEND);
            closesocket(s);
            if (ours) return code;
        }
        if (!stop) bad = "Nobody signed in within ten minutes.";
        return {};
    }

private:
    static bool ready(SOCKET s, int ms) {
        fd_set f;
        FD_ZERO(&f);
        FD_SET(s, &f);
        timeval t{ms / 1000, ms % 1000 * 1000};
        return select(0, &f, nullptr, nullptr, &t) > 0;
    }
    static std::string value_of(const std::string& q, const std::string& key) {
        for (std::size_t at = 0; at < q.size();) {
            const auto end = std::min(q.find('&', at), q.size());
            if (q.compare(at, key.size() + 1, key + "=") == 0) return from_url_part(q.substr(at + key.size() + 1, end - at - key.size() - 1));
            at = end + 1;
        }
        return {};
    }
    static void answer(SOCKET s, bool ours, bool good) {
        const std::string page = !ours ? std::string("Not here.") :
            "<!doctype html><meta charset=utf-8><title>WorldShaper</title><body style=\"margin:0;height:100vh;display:grid;place-content:center;text-align:center;"
            "font:18px 'Segoe UI',sans-serif;background:#10151c;color:#dfe7ef\"><h1 style=\"font-weight:600\">" +
            std::string(good ? "You are signed in" : "That did not work") + "</h1><p>" +
            (good ? "You can close this page and go back to WorldShaper." : "WorldShaper says why. You can close this page.") + "</p></body>";
        const std::string all = std::string("HTTP/1.1 ") + (ours ? "200 OK" : "404 Not Found") +
            "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\nContent-Length: " +
            std::to_string(page.size()) + "\r\n\r\n" + page;
        send(s, all.data(), static_cast<int>(all.size()), 0);
    }
    bool        up_ = false;
    SOCKET      listen_ = INVALID_SOCKET;
    std::string name_;
};

}  // namespace

WebAnswer web_request(const std::string& method, const std::string& url, const std::vector<std::string>& headers, const std::string& body) {
    WebAnswer out;
    const std::wstring address = wide(url);
    URL_COMPONENTS u{};
    u.dwStructSize     = sizeof u;
    u.dwHostNameLength = u.dwUrlPathLength = u.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &u)) return out;
    const std::wstring host(u.lpszHostName, u.dwHostNameLength), path(u.lpszUrlPath, u.dwUrlPathLength + u.dwExtraInfoLength);

    Web session{WinHttpOpen(L"WorldShaper/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session) return out;
    WinHttpSetTimeouts(session, 8000, 8000, 15000, 20000);
    Web connection{WinHttpConnect(session, host.c_str(), u.nPort, 0)};
    if (!connection) return out;
    Web request{WinHttpOpenRequest(connection, wide(method).c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                   u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
    if (!request) return out;
    DWORD off = WINHTTP_DISABLE_REDIRECTS;      // a pass is never sent on to somewhere else
    WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    std::wstring with;
    for (const auto& h : headers) with += wide(h) + L"\r\n";
    if (!WinHttpSendRequest(request, with.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : with.c_str(), static_cast<DWORD>(with.size()),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(request, nullptr)) return out;
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    char part[16384];
    for (DWORD n = 0; out.body.size() < 16u << 20;) {
        if (!WinHttpReadData(request, part, sizeof part, &n)) return {};      // cut off in the middle: as if there were none
        if (!n) break;
        out.body.append(part, n);
    }
    out.status = static_cast<int>(status);
    return out;
}

#else   // Not Windows: there is no place to keep a sign-in yet, so nobody can sign in.
namespace {
struct Kept { std::string user, key; };
Kept        kept() { return {}; }
bool        keep(const Kept&) { return false; }
void        forget() {}
std::string random_text(std::size_t) { return {}; }
std::string hash_text(const std::string&) { return {}; }
struct OneAtATime { bool mine = true; };
struct Callback {
    std::string address;
    std::string wait(const std::atomic<bool>&, std::string&) { return {}; }
};
}  // namespace
WebAnswer web_request(const std::string&, const std::string&, const std::vector<std::string>&, const std::string&) { return {}; }
#endif

std::function<void(const std::string& url)>& Account::open_page() {
    static std::function<void(const std::string&)> f = [](const std::string& url) {
#ifdef _WIN32
        if (url.rfind("https://", 0) == 0) ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
        (void)url;
#endif
    };
    return f;
}

// ---- The account ----------------------------------------------------------------

struct Account::Core {
    std::mutex        m;
    AccountView       view;
    uint64_t          number = 0;
    std::atomic<bool> stop{false};

    // Only the worker's:
    const std::string server = setting("GWS_ACCOUNT_SERVER", kServer), key = setting("GWS_ACCOUNT_KEY", kKey);
    std::string       pass, pass_of;      // what each request shows, for an hour; never written anywhere
    Clock::time_point pass_until{};

    template <class F> void set(F&& f) {
        std::lock_guard lock(m);
        f(view);
        ++number;
    }
    void failed(const std::string& why) { set([&](AccountView& v) { v.error = why; v.note.clear(); }); }

    WebAnswer ask(const std::string& method, const std::string& path, const json& body = nullptr, bool signed_in = true) const {
        std::vector<std::string> h{"apikey: " + key, "Content-Type: application/json", "Accept: application/json"};
        if (signed_in) h.push_back("Authorization: Bearer " + pass);
        return web_request(method, server + path, h, body.is_null() ? std::string() : body.dump());
    }

    void out(const std::string& why) {
        pass.clear();
        pass_of.clear();
        set([&](AccountView& v) {
            v = {};
            v.state = AccountView::State::Out;
            v.error = why;
        });
    }

    /// The answer to a sign-in or to a renewal.
    bool take(const WebAnswer& a) {
        const json j = json::parse(a.body, nullptr, false);
        const std::string p = text(j, "access_token"), next = text(j, "refresh_token");
        const json user = j.is_object() && j.contains("user") ? j["user"] : json();
        const std::string id = text(user, "id");
        if (!a.ok() || p.empty() || next.empty() || id.empty()) return false;
        if (!keep({id, next})) { failed("Windows could not keep the sign-in (Credential Manager)."); return false; }
        pass       = p;
        pass_of    = id;
        pass_until = Clock::now() + std::chrono::seconds(std::max(60, j.value("expires_in", 3600)) - 60);
        set([&](AccountView& v) {
            v.state   = AccountView::State::In;
            v.offline = false;
            v.id      = id;
            v.email   = text(user, "email");
        });
        return true;
    }

    /// Signed in, with a pass that is good. Also sees when the other program signed in or out.
    bool ready() {
        Kept k = kept();
        if (k.key.empty()) { if (!pass_of.empty() || starting()) out(""); return false; }
        if (k.user != pass_of) pass.clear();
        if (!pass.empty() && Clock::now() < pass_until) return true;
        const OneAtATime turn;
        k = kept();      // the other program may have renewed it just now
        if (k.key.empty()) { out(""); return false; }
        const WebAnswer a = ask("POST", "/auth/v1/token?grant_type=refresh_token", {{"refresh_token", k.key}}, false);
        if (take(a)) return true;
        if (a.status >= 400 && a.status < 500 && a.status != 429 && a.status != 408) {
            forget();
            out("This sign-in is not good any more. Sign in again.");
            return false;
        }
        set([&](AccountView& v) { v.state = AccountView::State::In; v.offline = true; v.id = k.user; });
        return false;
    }
    bool starting() { std::lock_guard lock(m); return view.state == AccountView::State::Starting; }

    WebAnswer asked(const std::string& method, const std::string& path, const json& body = nullptr) {
        WebAnswer a = ask(method, path, body);
        if (a.status == 401) { pass.clear(); if (ready()) a = ask(method, path, body); }
        return a;
    }

    void load() {
        if (!ready()) return;
        const WebAnswer who    = asked("GET", "/rest/v1/profiles?select=name,github_login&id=eq." + url_part(pass_of));
        const WebAnswer all    = asked("GET", "/rest/v1/groups?order=name&select=id,name,group_members(role,user_id,profiles(name,github_login)),"
                                              "projects(id,name,about,repo_owner,repo_name,engine_version,added_by),group_invites(id,whom,role)&group_invites.expires_at=gt.now");
        const WebAnswer invite = asked("POST", "/rest/v1/rpc/invites_for_me", json::object());
        if (!who.ok() || !all.ok() || !invite.ok()) {
            const WebAnswer& bad = !who.ok() ? who : !all.ok() ? all : invite;
            if (bad.status == 0) set([](AccountView& v) { v.offline = true; });
            else failed(reason(bad));
            return;
        }
        const json w = json::parse(who.body, nullptr, false), g = json::parse(all.body, nullptr, false), i = json::parse(invite.body, nullptr, false);
        if (w.is_array() && w.empty()) { forget(); out("This account is not there any more."); return; }
        if (!w.is_array() || !g.is_array() || !i.is_array()) { failed("The server's answer could not be read."); return; }

        std::vector<Group> groups;
        for (const auto& x : g) {
            Group one{text(x, "id"), text(x, "name"), {}, {}, {}, {}};
            for (const auto& m : x.value("group_members", json::array())) {
                const json p = m.is_object() && m.contains("profiles") ? m["profiles"] : json();
                one.members.push_back({text(m, "user_id"), text(p, "name"), text(p, "github_login"), text(m, "role")});
                if (one.members.back().id == pass_of) one.role = one.members.back().role;
            }
            const auto rank = [](const Member& m) { return m.role == "owner" ? 0 : m.role == "admin" ? 1 : 2; };
            std::sort(one.members.begin(), one.members.end(), [&](const Member& a, const Member& b) { return rank(a) != rank(b) ? rank(a) < rank(b) : a.name < b.name; });
            for (const auto& o : x.value("group_invites", json::array())) one.invites.push_back({text(o, "id"), text(o, "whom"), text(o, "role")});
            for (const auto& p : x.value("projects", json::array()))
                one.projects.push_back({text(p, "id"), text(p, "name"), text(p, "about"), text(p, "repo_owner") + "/" + text(p, "repo_name"), text(p, "engine_version"), text(p, "added_by")});
            std::sort(one.projects.begin(), one.projects.end(), [](const SharedProject& a, const SharedProject& b) { return a.name < b.name; });
            groups.push_back(std::move(one));
        }
        std::vector<Invite> invites;
        for (const auto& x : i) invites.push_back({text(x, "id"), text(x, "group_name"), text(x, "role"), text(x, "invited_by")});
        set([&](AccountView& v) {
            v.offline = false;
            v.loaded  = true;
            v.name    = text(w[0], "name");
            v.github  = text(w[0], "github_login");
            v.groups  = std::move(groups);
            v.invites = std::move(invites);
        });
    }

    /// Through the browser to GitHub and back: a new sign-in, or GitHub for the account that is signed in.
    void github(bool connect) {
        if (connect && !ready()) return;
        stop = false;
        Callback here;
        const std::string secret = random_text(64), proof = hash_text(secret);
        if (here.address.empty() || secret.empty() || proof.empty()) { failed("This computer does not let WorldShaper wait for the sign-in."); return; }
        const std::string with = "provider=github&redirect_to=" + url_part(here.address) + "&code_challenge=" + proof + "&code_challenge_method=s256";
        std::string page = server + "/auth/v1/authorize?" + with;
        if (connect) {
            const WebAnswer a = asked("GET", "/auth/v1/user/identities/authorize?skip_http_redirect=true&" + with);
            page = text(json::parse(a.body, nullptr, false), "url");
            if (!a.ok() || page.empty()) { failed(reason(a)); return; }
        }
        set([](AccountView& v) { v.state = AccountView::State::Waiting; v.error.clear(); v.note.clear(); });
        open_page()(page);
        std::string why;
        const std::string code = here.wait(stop, why);
        WebAnswer a;
        if (!code.empty()) {
            const OneAtATime turn;
            a = ask("POST", "/auth/v1/token?grant_type=pkce", {{"auth_code", code}, {"code_verifier", secret}}, false);
            if (!take(a)) why = reason(a);
        }
        if (code.empty() || !why.empty()) {
            set([&](AccountView& v) { v.state = connect ? AccountView::State::In : AccountView::State::Out; v.error = why; });
            return;
        }
        asked("POST", "/rest/v1/rpc/refresh_github", json::object());      // the server looks up itself which GitHub account it was
        load();
    }

    void call(const std::string& function, const json& with, const std::string& note) {
        if (!ready()) { failed(kept().key.empty() ? "Sign in first." : "No connection to the server."); return; }
        const WebAnswer a = asked("POST", "/rest/v1/rpc/" + function, with);
        if (!a.ok()) { failed(reason(a)); return; }
        set([&](AccountView& v) { v.error.clear(); v.note = note; });
        load();
    }
};

Account::Account() : core_(std::make_shared<Core>()) { refresh(); }
Account::~Account() { core_->stop = true; }

const AccountView& Account::seen() {
    std::lock_guard lock(core_->m);
    if (view_number_ != core_->number) { view_ = core_->view; view_number_ = core_->number; }
    return view_;
}
bool Account::busy() const { return worker_.busy(); }
void Account::clear_message() { core_->set([](AccountView& v) { v.error.clear(); v.note.clear(); }); }

void Account::sign_in_with_github() { worker_.add([c = core_] { c->github(false); }); }
void Account::connect_github()      { worker_.add([c = core_] { c->github(true); }); }
void Account::stop_waiting()        { core_->stop = true; }

void Account::send_code(const std::string& email) {
    worker_.add([c = core_, email] {
        const WebAnswer a = c->ask("POST", "/auth/v1/otp", {{"email", email}, {"create_user", true}}, false);
        if (!a.ok()) { c->failed(reason(a)); return; }
        c->set([&](AccountView& v) { v.code_sent_to = email; v.error.clear(); });
    });
}

void Account::sign_in_with_code(const std::string& email, const std::string& code) {
    worker_.add([c = core_, email, code] {
        {
            const OneAtATime turn;
            const WebAnswer a = c->ask("POST", "/auth/v1/verify", {{"type", "email"}, {"email", email}, {"token", code}}, false);
            if (!c->take(a)) { c->failed(reason(a)); return; }
        }
        c->set([](AccountView& v) { v.code_sent_to.clear(); v.error.clear(); });
        c->load();
    });
}

void Account::sign_out() {
    worker_.add([c = core_] {
        if (c->ready()) c->ask("POST", "/auth/v1/logout?scope=local", json::object());      // (this computer's only)
        forget();
        c->out("");
    });
}

void Account::delete_account() {
    worker_.add([c = core_] {
        if (!c->ready()) { c->failed("No connection to the server."); return; }
        const WebAnswer a = c->asked("POST", "/rest/v1/rpc/delete_my_account", json::object());
        if (!a.ok()) { c->failed(reason(a)); return; }
        forget();
        c->out("");
        c->set([](AccountView& v) { v.note = "The account is deleted."; });
    });
}

void Account::refresh() { worker_.add([c = core_] { c->load(); }); }
void Account::call(std::string function, std::string with, std::string note) {
    worker_.add([c = core_, function = std::move(function), with = std::move(with), note = std::move(note)] { c->call(function, json::parse(with), note); });
}

void Account::set_name(const std::string& name) { call("set_my_name", json{{"new_name", name}}.dump(), "Name changed."); }
void Account::create_group(const std::string& name) { call("create_group", json{{"group_name", name}}.dump(), "Group made."); }
void Account::rename_group(const std::string& group, const std::string& name) { call("rename_group", json{{"group_id", group}, {"group_name", name}}.dump(), "Name changed."); }
void Account::delete_group(const std::string& group) { call("delete_group", json{{"group_id", group}}.dump(), "Group deleted. Its repositories are still on GitHub."); }
void Account::leave_group(const std::string& group) { call("leave_group", json{{"group_id", group}}.dump(), "You left the group."); }
void Account::invite(const std::string& group, const std::string& whom, const std::string& role) {
    call("invite", json{{"group_id", group}, {"who", whom}, {"as_role", role}}.dump(), "Invited. They see it in their WorldShaper under Groups.");
}
void Account::cancel_invite(const std::string& invite) { call("cancel_invite", json{{"invite_id", invite}}.dump(), "Invitation taken back."); }
void Account::answer_invite(const std::string& invite, bool accept) { call("answer_invite", json{{"invite_id", invite}, {"accept", accept}}.dump(), accept ? "You are in the group now." : ""); }
void Account::remove_member(const std::string& group, const std::string& member) { call("remove_member", json{{"group_id", group}, {"member", member}}.dump(), "Taken out of the group."); }
void Account::set_role(const std::string& group, const std::string& member, const std::string& role) {
    call("set_role", json{{"group_id", group}, {"member", member}, {"new_role", role}}.dump(), "Role changed.");
}
void Account::share_project(const std::string& group, const std::string& name, const std::string& repo, const std::string& engine) {
    call("share_project", json{{"group_id", group}, {"project_name", name}, {"repo", repo}, {"engine", engine}}.dump(), "Shared with the group.");
}
void Account::set_engine(const std::string& project, const std::string& engine) { call("change_project", json{{"project_id", project}, {"engine", engine}}.dump(), ""); }
void Account::unshare_project(const std::string& project) { call("unshare_project", json{{"project_id", project}}.dump(), "Out of the list. The repository is still on GitHub."); }

}  // namespace worldshaper
