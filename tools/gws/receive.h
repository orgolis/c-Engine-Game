#pragma once
// `gws crash receive`: takes the crash reports that a game's players send (editor/include/crash_send.h)
// over HTTP, and puts each into a folder that `gws crash list` reads. For your own network, or behind
// a web server that does the encryption.

#include <filesystem>

/// Until Ctrl+C, or until `at_most` have come (0: no limit). 0 when it could listen.
int receive_reports(const std::filesystem::path& dir, int port, int at_most);
