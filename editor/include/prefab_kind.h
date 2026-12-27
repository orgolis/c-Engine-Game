#pragma once

// ============================================================================
// What a prefab is: a character, an enemy, a pickup, a door, a vehicle.
// ============================================================================
//
// Nobody has to say it: the components in the file do. The asset browser shows it. The
// files are read on a thread of their own, each once until it changes, so a folder with
// hundreds of them opens at once and its pictures follow.

#include "ecs/component_serialize.h"

#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <fstream>
#include <istream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace schizo::editor {

struct PrefabKind {
    const char* label;
    const char* icon;       // the two letters on its picture
    float       color[3];
};
inline constexpr PrefabKind kPrefabKinds[] = {
    {"Vehicle", "Ve", {0.55f, 0.75f, 0.95f}},
    {"Enemy", "En", {0.90f, 0.35f, 0.35f}},
    {"Pickup", "Pi", {0.95f, 0.80f, 0.40f}},
    {"Door", "Do", {0.75f, 0.60f, 0.45f}},
    {"Character", "Ch", {0.55f, 0.90f, 0.60f}},
};

/// Reads a prefab's text. Null: it is none of them, just an object. The first of the list
/// that it is counts: a car with a driver is a vehicle.
inline const PrefabKind* prefab_kind(std::istream& file) {
    const auto has_door = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s.find("door") != std::string::npos || s.find("gate") != std::string::npos;
    };
    bool is[5] = {};
    bool used = false, door = false;       // somebody can use it, or a script moves it; and something calls it a door
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "NPCAGENT.enabled") {
            is[1] = is[1] || value == "1";
        } else if (key == "SKINNED_PATH") {
            is[4] = is[4] || !value.empty();
        } else if (key == "NAME") {
            door = door || has_door(value);
        } else if (key == "SCRIPT_PATH") {
            used = used || !value.empty();
            door = door || has_door(value);
        } else if (key == "COMPONENT") {
            const std::size_t tab = value.find('\t');
            const std::string name = value.substr(0, tab);
            if (name == "Vehicle") is[0] = true;
            if (name == "Pickup") is[2] = true;
            if (name == "Movement") is[4] = true;
            if (name == "Interactable") {
                used = true;
                const auto bytes = ecs::from_hex(tab == std::string::npos ? std::string() : value.substr(tab + 1));
                door = door || has_door(std::string(bytes.begin(), bytes.end()));     // its prompt and its event
            }
        }
    }
    is[3] = used && door;
    for (int i = 0; i < 5; ++i) if (is[i]) return &kPrefabKinds[i];
    return nullptr;
}

/// The kinds of the prefab files asked for so far.
class PrefabKinds {
public:
    PrefabKinds() = default;
    PrefabKinds(const PrefabKinds&) = delete;
    PrefabKinds& operator=(const PrefabKinds&) = delete;
    ~PrefabKinds() {
        { const std::lock_guard lock(m_); stop_ = true; }
        wake_.notify_all();
        if (reader_.joinable()) reader_.join();
    }

    /// What is known of the file. One that is new or has changed is read soon: then news().
    const PrefabKind* of(const std::filesystem::path& path, std::filesystem::file_time_type time, std::uint64_t size) {
        const std::lock_guard lock(m_);
        const auto [at, fresh] = known_.try_emplace(path);
        Known& k = at->second;
        if (fresh || k.time != time || k.size != size) {
            k.time = time;
            k.size = size;
            asked_.push_back(path);
            if (!reader_.joinable()) reader_ = std::thread([this] { read(); });
            wake_.notify_one();
        }
        return k.kind;
    }
    const PrefabKind* known(const std::filesystem::path& path) {
        const std::lock_guard lock(m_);
        const auto at = known_.find(path);
        return at == known_.end() ? nullptr : at->second.kind;
    }
    /// Another answer than before for one of them, since the last call.
    bool news() {
        const std::lock_guard lock(m_);
        return std::exchange(news_, false);
    }

private:
    struct Known {
        std::filesystem::file_time_type time{};
        std::uint64_t     size = 0;
        const PrefabKind* kind = nullptr;
    };
    void read() {
        std::unique_lock lock(m_);
        for (;;) {
            wake_.wait(lock, [&] { return stop_ || !asked_.empty(); });
            if (stop_) return;
            const std::filesystem::path path = std::move(asked_.front());
            asked_.pop_front();
            lock.unlock();
            std::ifstream file(path, std::ios::binary);
            const PrefabKind* kind = prefab_kind(file);
            lock.lock();
            Known& k = known_[path];
            news_ = news_ || k.kind != kind;
            k.kind = kind;
        }
    }

    std::mutex              m_;
    std::condition_variable wake_;
    std::thread             reader_;
    std::deque<std::filesystem::path>      asked_;
    std::map<std::filesystem::path, Known> known_;
    bool                    news_ = false, stop_ = false;
};

}  // namespace schizo::editor
