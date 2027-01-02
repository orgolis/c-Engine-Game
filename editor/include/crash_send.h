#pragma once
// ============================================================================
// A player's crash report goes to those who make the game -- when the player says yes
// ============================================================================
//
// A crash leaves a report on the player's computer (crash_handler.h). When the game's maker gave an
// address in the export settings, the next start asks: here is the report, word for word as it
// would be sent, and a line to say what you did. Yes, no, or never ask again. Nothing is sent before.
//
// What is sent has no names of the computer's owner in it: the home folder, the user's name and the
// computer's name are taken out first, and what the window shows is the text after that.
//
// The address takes an HTTP POST with the report as plain text (`gws crash receive` on your own
// computer does), or is a Discord webhook, where it arrives as a file in the channel.
//
// Tested by tools/crashsend_check.

#include <filesystem>
#include <string>
#include <vector>

namespace schizo::editor::crash_send {

/// The newest report of this project in `reports` that the player was not asked about; empty: none.
/// `state` keeps which that was ("asked <file name>", "never").
std::filesystem::path waiting(const std::filesystem::path& reports, const std::string& project, const std::filesystem::path& state);
void asked(const std::filesystem::path& state, const std::filesystem::path& report, bool never_again);

/// Who the report must not name.
struct Owner {
    std::string home, user, computer;
};
Owner this_owner();

/// The text that is sent: the game, the player's words, the report without its owner.
std::string text_to_send(const std::string& report, const std::string& title, const std::string& version, const std::string& words,
                         const Owner& owner);

/// An address that can be used: https, or http to this computer or one in the same house.
bool usable_address(const std::string& address);
/// What curl is told (run_curl). `file` holds the text.
std::string request(const std::string& address, const std::filesystem::path& file, const std::string& title, const std::string& version);
/// False: no answer, or not taken.
bool send(const std::string& address, const std::string& text, const std::string& title, const std::string& version);

/// An exported game at its start: asks if there is a report, and sends it. `quiet`: a test run, which never asks.
void ask_at_start(const std::filesystem::path& reports, const std::string& project, const std::filesystem::path& state,
                  const std::string& address, const std::string& title, const std::string& version, bool quiet);

}  // namespace schizo::editor::crash_send
