#pragma once

// Players among themselves, on the screen: who is there (ui/players.ui, key O), chat
// (ui/chat.ui, ui/chat_input.ui, key Enter), trade (ui/trade.ui), the party (ui/party_hud.ui)
// and leaderboards (ui/boards.ui, key L). A project's file of that name takes the engine's place.
// The rules are ecs/gameplay_social.h.

#include "ecs/gameplay_social.h"
#include "play_goods.h"
#include "play_ui.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

class SocialScreens {
public:
    struct Keys { bool players = false, chat = false, boards = false; };
    /// Who plays. `guest`: another computer decides, and what `state` says came from there.
    struct Who {
        bool networked = false, guest = false;
        ecs::PlayerId me = 1;
        std::vector<ecs::PlayerBody> here;
    };
    /// A Play frame. `scores`: the file this player's leaderboards are kept in.
    void frame(PlayUi& ui, ecs::World& w, ecs::SocialState& state, const std::string& root, const std::string& scores,
               float dt, const Keys& keys, Who who, ecs::GameplayEventBus& events, const GoodsDo& ask);

    /// What a button asks for. False: it is about something else.
    bool deed(const std::string& what, const std::string& id);
    /// chat.lines, social.*, trade.*: false for anything else.
    bool value(const ecs::SocialState& state, const std::string& source, ui::UiValue& out) const;
    bool rows(ecs::World& w, ecs::Entity player, const ecs::SocialState& state, const std::string& source, std::vector<ui::UiSlot>& out) const;
    void reset() { *this = SocialScreens{}; }

private:
    void write_scores(const ecs::SocialState& state, const std::string& file);

    std::vector<std::pair<std::string, std::string>> asked_;     // what buttons asked for, done in frame()
    bool     begun_ = false, trading_ = false, typing_ = false;
    uint32_t line_ = 0, written_ = 0;
    double   now_ = 0.0, spoken_ = -100.0, closed_ = -100.0;     // when the last line came, when the field closed
};

}  // namespace schizo::editor
