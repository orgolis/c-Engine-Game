#include "receive.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <winsock2.h>
using Socket = SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using Socket = int;
constexpr int INVALID_SOCKET = -1;
static int closesocket(int s) { return close(s); }
#endif

namespace fs = std::filesystem;
namespace {

constexpr size_t kMost = 4u << 20;      // a report is some 50 KB

void say(Socket s, const char* text) { send(s, text, static_cast<int>(std::string(text).size()), 0); }

/// What was posted; false: it is no report, and the sender has been told.
bool read_post(Socket s, std::string& body) {
    std::string got;
    char part[16384];
    size_t head = std::string::npos;
    while ((head = got.find("\r\n\r\n")) == std::string::npos) {
        const int n = static_cast<int>(recv(s, part, sizeof part, 0));
        if (n <= 0 || got.size() > 65536) return false;
        got.append(part, static_cast<size_t>(n));
    }
    std::string headers = got.substr(0, head);
    for (char& c : headers) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (headers.rfind("post ", 0) != 0) {
        say(s, "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }
    const size_t at = headers.find("\ncontent-length:");
    const size_t size = at == std::string::npos ? 0 : std::strtoull(headers.c_str() + at + 16, nullptr, 10);
    if (size == 0 || size > kMost) {
        say(s, "HTTP/1.1 413 Content Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }
    if (headers.find("100-continue") != std::string::npos) say(s, "HTTP/1.1 100 Continue\r\n\r\n");
    body = got.substr(head + 4);
    while (body.size() < size) {
        const int n = static_cast<int>(recv(s, part, sizeof part, 0));
        if (n <= 0) return false;
        body.append(part, static_cast<size_t>(n));
    }
    body.resize(size);
    return true;
}

}  // namespace

int receive_reports(const fs::path& dir, int port, int at_most) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
    std::error_code ec;
    fs::create_directories(dir, ec);
    const Socket door = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
    const int again = 1;
    setsockopt(door, SOL_SOCKET, SO_REUSEADDR, &again, sizeof again);
#endif
    if (door == INVALID_SOCKET || bind(door, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(door, 16) != 0) {
        std::fprintf(stderr, "gws crash receive: port %d is taken; choose another with --port\n", port);
        return 1;
    }
    std::printf("waiting for crash reports on port %d; they go into %s\n", port, dir.string().c_str());
    std::fflush(stdout);
    for (int n = 0; at_most == 0 || n < at_most;) {
        const Socket s = accept(door, nullptr, nullptr);
        if (s == INVALID_SOCKET) continue;
#ifdef _WIN32
        const DWORD wait = 10000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&wait), sizeof wait);
#else
        const timeval wait{10, 0};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
#endif
        std::string body;
        if (read_post(s, body)) {
            // A name of our own: what comes in decides nothing about where it goes.
            char when[32];
            const std::time_t now = std::time(nullptr);
            std::strftime(when, sizeof when, "%Y%m%d_%H%M%S", std::localtime(&now));
            const fs::path file = dir / ("crash_report_" + std::string(when) + "_r" + std::to_string(++n) + ".txt");
            std::ofstream f(file, std::ios::binary);
            f << body;
            f.close();
            say(s, f ? "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                     : "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            std::printf("%s  %s\n", file.filename().string().c_str(), body.substr(0, body.find('\n')).c_str());
            std::fflush(stdout);
        }
        closesocket(s);
    }
    closesocket(door);
    return 0;
}
