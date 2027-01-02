#pragma once

// ============================================================================
// PlaySettings -- the player's controls and a game's settings in Play.
// ============================================================================
//
// Controls: the action map (input/action_map.h) -- the engine's defaults, the
// project's `input.cfg` over them, then the player's own choices, saved per
// user and project (<config>/games/<project>/controls.txt; GWS_SETTINGS_DIR
// moves that folder, for tests). Main reads the keys once a frame into
// `states`; movement, weapons, abilities, interacting and scripts ask it.
//
// Settings scripts can change by name (Set Setting / Next Setting Value):
//   quality            Low, Medium, High           (graphics, live)
//   ambient_occlusion  On, Off                      (graphics, live)
//   reflections        On, Off                      (graphics, live)
//   clouds             On, Off                      (graphics, live)
//   volumetric         On, Off                      (graphics, live)
//   shadow_quality     Low, Medium, High, Ultra     (graphics, live)
//   render_scale       50%, 67%, 75%, 100%          (graphics, live)
//   hold_fps           Off, 30 .. 144: drawn smaller while the card is too slow for it
//   vsync              On, Off                      (graphics, on restart)
//   fov                Camera, 70, 80, 90, 100, 110 (game; Camera = the camera's own)
//   mouse_sensitivity  0.25 .. 4                    (controls)
//   invert_y           On, Off                      (controls)
//   pad_sensitivity    0.25 .. 4                    (controls: the right stick)
//   language           the files in texts/, as they are named (game_texts.h)
//   fullscreen         On, Off                      (the game on the whole screen; F11 / Alt+Enter)
// Graphics settings are the machine's (the same as the editor's Render
// Settings, saved there) -- an exported game's are its own, per player (in
// user_game_dir); main applies requests and publishes what is set.

#include "ecs/gameplay_social.h"
#include "game_texts.h"
#include "input/action_map.h"
#include "ui/color_help.h"
#include "gws/platform/user_dirs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

class PlaySettings {
public:
    schizo::input::ActionMap    map;
    schizo::input::ActionStates states;
    std::string rebinding;           // the action waiting for its new key ("" none)
    int         swallowed_key = 0;   // the key that ended a rebinding: held back from the game until released
    bool        pad_used = false;    // the player's last input came from a gamepad: names on the screen are the pad's
    float       fov = 0.0f;          // degrees; 0 = the camera's own
    int         fullscreen = -1;     // the player's last choice: 1 / 0; -1 none yet (an exported game starts as game.ini says)

    // Graphics: what is set now (published by main as text) and changes asked
    // for (applied by main, which holds the renderer's settings).
    std::map<std::string, std::string>               graphics;
    std::vector<std::pair<std::string, std::string>> graphics_requests;

    /// An action's button as a prompt shows it: of the device used last. "" when it has none.
    std::string button_name(const std::string& action) const {
        const int pad = map.pad(action), key = map.key(action);
        if (pad && (pad_used || !key)) return schizo::input::pad_short_name(pad);
        return key ? schizo::input::key_name(key) : std::string();
    }

    std::string player_name;        // what others see; empty: "Player 1"
    // How loud, by the name of the setting: `volume` is everything, `volume_music` the mixer's bus
    // "Music", and so on for each bus. 0 to 1; one that is not here is at 1.
    std::map<std::string, float> volumes;
    static std::string volume_name(const std::string& bus) {
        std::string s = "volume_";
        for (const char c : bus) s += c == ' ' ? '_' : static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        return s;
    }
    static bool is_volume(const std::string& name) { return name == "volume" || (name.rfind("volume_", 0) == 0 && name.size() > 7); }
    float volume(const std::string& name) const { const auto it = volumes.find(name); return it == volumes.end() ? 1.0f : it->second; }

    // For who sees or hears less.
    float       text_size = 1.0f;   // of the menus and of what stands over the game: 1 to 2
    std::string colors = "Off";     // the colours of menus and marks told apart: Weak red, Weak green, Weak blue
    bool        subtitles = true, read_menus = false;
    /// A project opened: its controls, then this player's.
    void load_for_project(const std::string& project_dir, const std::string& project_name) {
        project_dir_ = project_dir;
        map.reset();
        fov = 0.0f;
        fullscreen = -1;
        player_name.clear();
        volumes.clear();
        text_size = 1.0f;
        colors = "Off";
        subtitles = true, read_menus = false;
        rebinding.clear();
        states.clear();
        game_texts().open(project_dir);
        std::string text;
        if (read_file((std::filesystem::path(project_dir) / "input.cfg").string(), text)) map.read(text);
        user_file_ = settings_dir(project_name) / "controls.txt";
        if (read_file(user_file_.string(), text)) read_user(text);
        ui::color_help() = ui::color_help_named(colors);
    }
    void save() const {
        if (user_file_.empty() || !aside().empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(user_file_.parent_path(), ec);
        std::ofstream f(user_file_, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << "# Controls and game settings (this player, this game)\n" << map.text();
        char buf[48];
        std::snprintf(buf, sizeof buf, "fov = %.0f\n", static_cast<double>(fov));
        f << buf;
        if (!game_texts().chosen().empty()) f << "language = " << game_texts().chosen() << "\n";
        if (!player_name.empty()) f << "player_name = " << player_name << "\n";
        if (fullscreen >= 0) f << "fullscreen = " << fullscreen << "\n";
        for (const char* name : {"text_size", "colors", "subtitles", "read_menus"}) f << name << " = " << get(name) << "\n";
        for (const auto& [name, v] : volumes) f << name << " = " << get(name) << "\n";
    }
    /// The project's controls again (its input.cfg over the engine's).
    void reset_controls() {
        map.reset();
        std::string text;
        if (read_file((std::filesystem::path(project_dir_) / "input.cfg").string(), text)) map.read(text);
        save();
    }

    /// A setting's choices, in order (empty: not a cycling setting).
    static std::vector<std::string> choices(const std::string& name) {
        if (name == "quality") return {"Low", "Medium", "High"};
        if (name == "shadow_quality") return {"Low", "Medium", "High", "Ultra"};
        if (name == "render_scale") return {"50%", "67%", "75%", "100%"};
        if (name == "hold_fps") return {"Off", "30", "60", "75", "90", "120", "144"};
        if (name == "language") return game_texts().languages();
        if (name == "fov") return {"Camera", "70", "80", "90", "100", "110"};
        if (is_volume(name)) return {"100%", "90%", "80%", "70%", "60%", "50%", "40%", "30%", "20%", "10%", "0%"};
        if (name == "text_size") return {"100%", "125%", "150%", "175%", "200%"};
        if (name == "colors") return {"Off", "Weak red", "Weak green", "Weak blue"};
        if (name == "subtitles" || name == "read_menus") return {"On", "Off"};
        if (name == "ambient_occlusion" || name == "reflections" || name == "clouds" || name == "volumetric" ||
            name == "vsync" || name == "invert_y" || name == "fullscreen" || name == "record_play")
            return {"On", "Off"};
        return {};
    }
    /// The value a setting has now, as text ("" for an unknown name).
    std::string get(const std::string& name) const {
        if (name == "fov") return fov <= 0.0f ? "Camera" : number(fov, 0);
        if (name == "language") return game_texts().language();
        if (name == "player_name") return player_name.empty() ? std::string(" ") : player_name;
        if (name == "mouse_sensitivity") return number(map.mouse_sensitivity, 2);
        if (name == "invert_y") return map.invert_y ? "On" : "Off";
        if (is_volume(name)) return number(volume(name) * 100.0f, 0) + "%";
        if (name == "text_size") return number(text_size * 100.0f, 0) + "%";
        if (name == "colors") return colors;
        if (name == "subtitles") return subtitles ? "On" : "Off";
        if (name == "read_menus") return read_menus ? "On" : "Off";
        if (name == "pad_sensitivity") return number(map.pad_sensitivity, 2);
        auto it = graphics.find(name);
        return it == graphics.end() ? std::string() : it->second;
    }
    /// Set a setting; false for an unknown name or value.
    bool set(const std::string& name, const std::string& value) {
        if (name == "fov") {
            fov = (value == "Camera" || value == "0") ? 0.0f : std::clamp(static_cast<float>(std::atof(value.c_str())), 40.0f, 130.0f);
            save();
            return true;
        }
        if (name == "player_name") {
            player_name = ecs::clean_words(value, 24);
            save();
            return true;
        }
        if (name == "language") {
            if (!game_texts().choose(value)) return false;
            save();
            return true;
        }
        if (is_volume(name)) {
            if (!take_volume(name, value)) return false;
            save();
            return true;
        }
        if (name == "text_size" || name == "colors" || name == "subtitles" || name == "read_menus") {
            if (!take_help(name, value)) return false;
            save();
            return true;
        }
        if (name == "pad_sensitivity") {
            map.pad_sensitivity = std::clamp(static_cast<float>(std::atof(value.c_str())), 0.05f, 10.0f);
            save();
            return true;
        }
        if (name == "mouse_sensitivity") {
            map.mouse_sensitivity = std::clamp(static_cast<float>(std::atof(value.c_str())), 0.05f, 10.0f);
            save();
            return true;
        }
        if (name == "invert_y") {
            map.invert_y = value == "On" || value == "on" || value == "true" || value == "1";
            save();
            return true;
        }
        const auto c = choices(name);
        if (c.empty() || std::find(c.begin(), c.end(), value) == c.end()) return false;
        graphics_requests.push_back({name, value});
        graphics[name] = value;   // shown at once; main applies it this frame
        return true;
    }
    /// The next choice after the current one (wrapping); the new value.
    std::string next(const std::string& name) {
        const auto c = choices(name);
        if (c.empty()) return get(name);
        const std::string now = get(name);
        size_t i = 0;
        while (i < c.size() && c[i] != now) ++i;
        // A value that is not one of the choices (quality "Custom", after
        // single effects were changed) steps to the first choice.
        const std::string v = i < c.size() ? c[(i + 1) % c.size()] : c.front();
        set(name, v);
        return v;
    }

private:
    /// "70%" or "70"; with a sign, "+10", so much more or less than now.
    bool take_volume(const std::string& name, const std::string& value) {
        char* end = nullptr;
        const float v = std::strtof(value.c_str(), &end);
        if (end == value.c_str()) return false;
        const bool by = value[0] == '+' || value[0] == '-';
        volumes[name] = std::clamp((by ? volume(name) * 100.0f + v : v) / 100.0f, 0.0f, 1.0f);
        return true;
    }
    /// One of the settings for who sees or hears less; false for a value that is none.
    bool take_help(const std::string& name, const std::string& value) {
        if (name == "text_size") {
            const float v = static_cast<float>(std::atof(value.c_str()));
            if (v <= 0.0f) return false;
            text_size = std::clamp(v > 4.0f ? v / 100.0f : v, 1.0f, 2.0f);
            return true;
        }
        const auto c = choices(name);
        if (std::find(c.begin(), c.end(), value) == c.end()) return false;
        if (name == "colors") { colors = value; ui::color_help() = ui::color_help_named(value); }
        else (name == "subtitles" ? subtitles : read_menus) = value == "On";
        return true;
    }
    static std::string number(float v, int decimals) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.*f", decimals, static_cast<double>(v));
        return buf;
    }
    static bool read_file(const std::string& path, std::string& out) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        std::stringstream ss;
        ss << f.rdbuf();
        out = ss.str();
        return true;
    }
public:
    /// A player's folder for one game: controls.txt; an exported game's
    /// saves/ and render_settings.txt too. GWS_SETTINGS_DIR moves it (tests).
    static std::filesystem::path user_game_dir(const std::string& project) { return aside().empty() ? settings_dir(project) : std::filesystem::path(aside()); }
    /// While a recording is played back: a folder of its own instead, and nothing is kept.
    static std::string& aside() { static std::string folder; return folder; }

private:
    static std::filesystem::path settings_dir(const std::string& project) {
        std::string safe;
        for (char c : project) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
        if (safe.empty()) safe = "game";
        if (const char* d = std::getenv("GWS_SETTINGS_DIR"); d && *d) return std::filesystem::path(d) / safe;
        const std::filesystem::path base = gws::platform::user_dir(gws::platform::UserDir::Config);
        return (base.empty() ? std::filesystem::path(".") : base) / "games" / safe;
    }
    void read_user(const std::string& text) {
        std::string rest;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("fov", 0) == 0 && line.find('=') != std::string::npos) {
                fov = static_cast<float>(std::atof(line.substr(line.find('=') + 1).c_str()));
                continue;
            }
            if (line.rfind("player_name", 0) == 0 && line.find('=') != std::string::npos) {
                player_name = ecs::clean_words(line.substr(line.find('=') + 1), 24);
                continue;
            }
            if (line.rfind("language", 0) == 0 && line.find('=') != std::string::npos) {
                const size_t from = line.find_first_not_of(" \t", line.find('=') + 1), to = line.find_last_not_of(" \t\r");
                if (from != std::string::npos && from <= to) game_texts().choose(line.substr(from, to - from + 1));
                continue;
            }
            if (const size_t eq = line.find('='); eq != std::string::npos && line.rfind("volume", 0) == 0) {
                const std::string name = line.substr(0, line.find_last_not_of(" \t", eq - 1) + 1);
                const size_t from = line.find_first_not_of(" \t", eq + 1);
                if (is_volume(name) && from != std::string::npos) (void)take_volume(name, line.substr(from));
                continue;
            }
            bool help = false;
            for (const char* name : {"text_size", "colors", "subtitles", "read_menus"})
                if (line.rfind(name, 0) == 0 && line.find('=') != std::string::npos) {
                    const size_t from = line.find_first_not_of(" \t", line.find('=') + 1), to = line.find_last_not_of(" \t\r");
                    if (from != std::string::npos && from <= to) (void)take_help(name, line.substr(from, to - from + 1));
                    help = true;
                }
            if (help) continue;
            if (line.rfind("fullscreen", 0) == 0 && line.find('=') != std::string::npos) {
                fullscreen = std::atoi(line.substr(line.find('=') + 1).c_str()) != 0 ? 1 : 0;
                continue;
            }
            rest += line + "\n";
        }
        map.read(rest);
    }
    std::filesystem::path user_file_;
    std::string           project_dir_;
};

inline PlaySettings& play_settings() { static PlaySettings s; return s; }

}  // namespace schizo::editor
