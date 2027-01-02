#pragma once

// What the engine itself says to the player: its own screens (shop, quests, map, ...), the prompts,
// "You died". English and German are here. A project says any of it differently, or in another
// language, with a line of the same name in its `texts/<language>.txt`:
//
//     engine.shop.buy = Purchase  {goods.name}
//
// {0} and {1} are filled in by the engine (a name, a number), other braces like in any text of a game.
// The engine hands such a text on as `{text.engine.pick_up:Torch}` and not in words, so that each player
// of a game with others reads it in their own language.

#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace schizo::ui {

struct EngineText { const char* id; const char* en; const char* de; };

inline constexpr EngineText kEngineTexts[] = {
    // While playing.
    {"engine.died", "You died", "Du bist gestorben"},
    {"engine.paused", "Paused", "Pause"},
    {"engine.resume", "Resume", "Weiter"},
    {"engine.quit", "Quit game", "Spiel beenden"},
    {"engine.click_to_play", "Click to resume input", "Klicken, um weiterzuspielen"},
    {"engine.record_games", "Record the next games for error reports", "Die nächsten Spiele für Fehlerberichte aufzeichnen"},
    {"engine.record_games_about", "What you press is written to a file on this computer. If the game crashes, a copy of it\nlies beside the error report. Nothing is sent by itself. Loading may stutter more.",
                                  "Was du drückst, wird in eine Datei auf diesem Computer geschrieben. Stürzt das Spiel ab, liegt\neine Kopie neben dem Fehlerbericht. Nichts wird von selbst verschickt. Das Laden kann mehr ruckeln."},
    {"engine.press_a_key", "press a key...", "Taste drücken..."},
    {"engine.no_key", "None", "Keine"},
    {"engine.pick_up", "Pick up {0}", "{0} aufheben"},
    {"engine.level", "Level {0}", "Stufe {0}"},
    {"engine.skip", "Hold {0} to skip", "{0} halten zum Überspringen"},
    {"engine.skip_no_key", "Skip", "Überspringen"},
    {"engine.down", "down", "am Boden"},
    // What can be done with a thing one looks at.
    {"engine.use.talk", "Talk", "Reden"},
    {"engine.use.trade", "Trade", "Handeln"},
    {"engine.use.craft", "Craft", "Herstellen"},
    {"engine.use.gather", "Gather", "Sammeln"},
    {"engine.use.drive", "Drive", "Fahren"},
    {"engine.use.open", "Open", "Öffnen"},
    {"engine.use.close", "Close", "Schließen"},
    {"engine.use.pull", "Pull", "Ziehen"},
    {"engine.use.push", "Push", "Drücken"},
    {"engine.use.use", "Use", "Benutzen"},
    {"engine.use.interact", "Interact", "Benutzen"},
    // The values of settings.
    {"engine.value.on", "On", "An"},
    {"engine.value.off", "Off", "Aus"},
    {"engine.value.low", "Low", "Niedrig"},
    {"engine.value.medium", "Medium", "Mittel"},
    {"engine.value.high", "High", "Hoch"},
    {"engine.value.ultra", "Ultra", "Ultra"},
    {"engine.value.camera", "Camera", "Kamera"},
    {"engine.value.weak_red", "Weak red", "Rotschwäche"},
    {"engine.value.weak_green", "Weak green", "Grünschwäche"},
    {"engine.value.weak_blue", "Weak blue", "Blauschwäche"},
    // Said by the voice that reads the menus.
    {"engine.read.empty", "empty", "leer"},
    {"engine.read.not_now", "not possible now", "jetzt nicht möglich"},
    // Trading, crafting, storing.
    {"engine.bag", "Your bag", "Deine Tasche"},
    {"engine.gold", "Gold", "Gold"},
    {"engine.shop.title", "Shop", "Laden"},
    {"engine.shop.goods", "For sale", "Im Angebot"},
    {"engine.shop.price", "Price", "Preis"},
    {"engine.shop.pays", "Pays", "Zahlt"},
    {"engine.shop.buy", "Buy  {goods.name}", "Kaufen:  {goods.name}"},
    {"engine.shop.sell", "Sell  {bag.name}", "Verkaufen:  {bag.name}"},
    {"engine.shop.sold_out", "sold out", "ausverkauft"},
    {"engine.shop.left", "{0} left", "noch {0}"},
    {"engine.craft.by_hand", "By hand", "Von Hand"},
    {"engine.craft.recipe", "Recipe", "Rezept"},
    {"engine.craft.can_make", "Can make", "Möglich"},
    {"engine.craft.make", "Make it", "Herstellen"},
    {"engine.craft.uses", "Uses", "Braucht"},
    {"engine.craft.makes", "Makes", "Ergibt"},
    {"engine.store.store", "Store", "Lager"},
    {"engine.store.storage", "Storage", "Kiste"},
    {"engine.store.machine", "Machine", "Maschine"},
    {"engine.store.inside", "Inside", "Inhalt"},
    {"engine.store.take", "Take", "Nehmen"},
    {"engine.store.take_all", "Take all", "Alles nehmen"},
    {"engine.store.put", "Put in", "Hineinlegen"},
    {"engine.store.no_recipe", "It has no recipe", "Sie hat kein Rezept"},
    {"engine.store.no_power", "No power", "Kein Strom"},
    {"engine.store.full", "It is full", "Sie ist voll"},
    {"engine.store.at_work", "At work: {0} %", "Arbeitet: {0} %"},
    {"engine.store.needs", "Needs {0}", "Es fehlt: {0}"},
    // Quests.
    {"engine.quest.title", "Quests", "Aufgaben"},
    {"engine.quest.quest", "Quest", "Aufgabe"},
    {"engine.quest.step", "Step", "Schritt"},
    {"engine.quest.follow", "Follow", "Verfolgen"},
    {"engine.quest.drop", "Give up", "Aufgeben"},
    {"engine.quest.done", "done", "fertig"},
    {"engine.quest.new", "New quest: {0}", "Neue Aufgabe: {0}"},
    {"engine.quest.finished", "Quest done: {0}", "Aufgabe erledigt: {0}"},
    {"engine.quest.reward", "Reward", "Belohnung"},
    {"engine.quest.xp", "{0} XP", "{0} EP"},
    // Talking.
    {"engine.talk.goodbye", "Goodbye", "Auf Wiedersehen"},
    {"engine.talk.go_on", "Go on", "Weiter"},
    // Building.
    {"engine.build.title", "Build", "Bauen"},
    {"engine.build.building", "Building", "Gebäude"},
    {"engine.build.have_all", "Have it all", "Alles da"},
    {"engine.build.yes", "yes", "ja"},
    {"engine.build.choose", "Choose a place", "Platz wählen"},
    {"engine.build.costs", "Costs", "Kostet"},
    {"engine.build.turn", "Turn", "Drehen"},
    {"engine.build.take_down", "Take down", "Abreißen"},
    {"engine.build.stop", "Stop", "Aufhören"},
    {"engine.build.no_ground", "No ground here", "Hier ist kein Boden"},
    {"engine.build.too_far", "Too far away", "Zu weit weg"},
    {"engine.build.no_room", "No room", "Kein Platz"},
    {"engine.build.missing", "Missing: {0}", "Es fehlt: {0}"},
    {"engine.build.something_missing", "Something is missing", "Es fehlt etwas"},
    {"engine.build.unknown", "There is no such building", "Dieses Gebäude gibt es nicht"},
    {"engine.build.host_builds", "The host builds", "Nur der Gastgeber baut"},
    {"engine.build.no_prefab", "Its prefab is missing", "Sein Prefab fehlt"},
    // Driving and racing.
    {"engine.drive.unit", "km/h", "km/h"},
    {"engine.drive.brake", "Brake", "Bremsen"},
    {"engine.drive.boost", "Boost", "Schub"},
    {"engine.drive.get_out", "Get out", "Aussteigen"},
    {"engine.race.lap", "Lap {race.lap}     {race.lap_time}     Best {race.best}", "Runde {race.lap}     {race.lap_time}     Beste {race.best}"},
    {"engine.race.finished", "Finished in {0}", "Im Ziel nach {0}"},
    // Factions.
    {"engine.faction.title", "Factions", "Fraktionen"},
    {"engine.faction.faction", "Faction", "Fraktion"},
    {"engine.faction.reputation", "Reputation", "Ansehen"},
    {"engine.faction.enemy", "Enemy", "Feind"},
    {"engine.faction.friend", "Friend", "Freund"},
    {"engine.faction.neutral", "Neutral", "Neutral"},
    {"engine.faction.enemies", "Enemies", "Feinde"},
    {"engine.faction.friends", "Friends", "Freunde"},
    // Players, parties, guilds.
    {"engine.players.title", "Players", "Spieler"},
    {"engine.players.name", "Name", "Name"},
    {"engine.players.guild", "Guild", "Gilde"},
    {"engine.players.whisper", "Whisper", "Flüstern"},
    {"engine.players.party_invite", "Invite to party", "In die Gruppe einladen"},
    {"engine.players.party_kick", "Out of the party", "Aus der Gruppe"},
    {"engine.players.party_leave", "Leave party", "Gruppe verlassen"},
    {"engine.players.guild_invite", "Invite to guild", "In die Gilde einladen"},
    {"engine.players.guild_kick", "Out of the guild", "Aus der Gilde"},
    {"engine.players.guild_rank", "Officer or not", "Offizier oder nicht"},
    {"engine.players.guild_leave", "Leave guild", "Gilde verlassen"},
    {"engine.players.yes", "Yes", "Ja"},
    {"engine.players.no", "No", "Nein"},
    {"engine.players.your_name", "Your name", "Dein Name"},
    {"engine.players.type_name", "Type a name", "Namen eingeben"},
    {"engine.players.new_guild", "New guild", "Neue Gilde"},
    {"engine.players.its_name", "Its name", "Ihr Name"},
    {"engine.players.you", "you", "du"},
    {"engine.players.leads", "leads the party", "führt die Gruppe"},
    {"engine.players.party", "party", "Gruppe"},
    {"engine.players.leader", "{0}, leader", "{0}, Anführer"},
    {"engine.players.officer", "{0}, officer", "{0}, Offizier"},
    {"engine.players.member", "{0}, member", "{0}, Mitglied"},
    {"engine.players.asks_party", "{0} invites you to a party.", "{0} lädt dich in eine Gruppe ein."},
    {"engine.players.asks_guild", "{0} invites you to the guild {1}.", "{0} lädt dich in die Gilde {1} ein."},
    {"engine.players.asks_trade", "{0} wants to trade.", "{0} möchte handeln."},
    // Trading with another player.
    {"engine.trade.title", "Trade with {trade.with}", "Handel mit {trade.with}"},
    {"engine.trade.offer_all", "Offer all", "Alles anbieten"},
    {"engine.trade.offer_one", "Offer one", "Eins anbieten"},
    {"engine.trade.give", "You give", "Du gibst"},
    {"engine.trade.get", "You get", "Du bekommst"},
    {"engine.trade.my_money", "Money: {trade.mine_money}", "Geld: {trade.mine_money}"},
    {"engine.trade.their_money", "Money: {trade.their_money}", "Geld: {trade.their_money}"},
    {"engine.trade.how_much", "How much", "Wie viel"},
    {"engine.trade.back", "Take back", "Zurücknehmen"},
    {"engine.trade.agree", "Agree", "Einverstanden"},
    {"engine.trade.agrees", "{0} agrees", "{0} ist einverstanden"},
    {"engine.trade.waiting", "Waiting for {0}", "Warten auf {0}"},
    // Said in the chat by the game.
    {"engine.chat.hint", "Say something", "Sag etwas"},
    {"engine.chat.help", "/p party   /g guild   /n near   /w name", "/p Gruppe   /g Gilde   /n Nähe   /w Name"},
    {"engine.chat.no_name", "Nobody here has that name.", "Hier heißt niemand so."},
    {"engine.chat.no_party", "You are in no party.", "Du bist in keiner Gruppe."},
    {"engine.chat.no_guild", "You are in no guild.", "Du bist in keiner Gilde."},
    {"engine.chat.trade_done", "Trade done.", "Handel abgeschlossen."},
    {"engine.chat.no_trade", "No trade.", "Kein Handel."},
    {"engine.chat.trade_far", "Too far away to trade.", "Zu weit weg zum Handeln."},
    {"engine.chat.is_far", "is too far away.", "ist zu weit weg."},
    {"engine.chat.says_no", "says no.", "lehnt ab."},
    {"engine.chat.guild_taken", "There is a guild of that name.", "Eine Gilde mit diesem Namen gibt es schon."},
    // Leaderboards.
    {"engine.boards.title", "Leaderboards", "Bestenlisten"},
    {"engine.boards.board", "Leaderboard", "Bestenliste"},
    {"engine.boards.best", "Best", "Beste"},
    {"engine.boards.nobody", "Nobody yet.", "Noch niemand."},
    // The map.
    {"engine.map.title", "Map", "Karte"},
    {"engine.map.help", "Wheel: nearer    Pull: move    Click: mark a place", "Mausrad: näher    Ziehen: bewegen    Klick: Ort markieren"},
    // Skills.
    {"engine.skill.learned", "Learned", "Gelernt"},
    {"engine.skill.learn", "Learn ({0} pt)", "Lernen ({0} P.)"},
    {"engine.skill.locked", "Locked", "Gesperrt"},
    {"engine.skill.click", "Click to learn", "Klicken zum Lernen"},
    {"engine.skill.point_at", "Point at a skill", "Zeige auf eine Fähigkeit"},
    {"engine.skill.is_learned", "learned", "gelernt"},
    {"engine.skill.points", "{0} points", "{0} Punkte"},
    {"engine.skill.point", "1 point", "1 Punkt"},
    {"engine.skill.needs", "needs {0}", "braucht {0}"},
    // Taking a picture.
    {"engine.photo.keys", "Enter  Save the picture     W A S D  Space  Ctrl  Move     Wheel  Zoom     Q E  Tilt     {0}     H  Hide this     Esc  Back",
                          "Enter  Bild speichern     W A S D  Leertaste  Strg  Bewegen     Mausrad  Zoom     Q E  Neigen     {0}     H  Ausblenden     Esc  Zurück"},
    {"engine.photo.blur", "F  Blur the background", "F  Hintergrund unscharf"},
    {"engine.photo.sharp", "F  Sharp     X C  Blur {0} %", "F  Scharf     X C  Unschärfe {0} %"},
    {"engine.photo.saved", "Saved: {0}", "Gespeichert: {0}"},
    {"engine.photo.not_saved", "The picture could not be saved to {0}", "Das Bild konnte nicht gespeichert werden: {0}"},
    // With others.
    {"engine.online.starting", "Starting in {0}", "Start in {0}"},
    {"engine.online.down", "Down", "Am Boden"},
    {"engine.online.solo", "Solo", "Allein"},
    {"engine.online.host", "Host", "Gastgeber"},
    {"engine.online.guest", "Guest", "Gast"},
    {"engine.online.players", "{0} players", "{0} Spieler"},
    {"engine.online.code", "code {0}", "Code {0}"},
    {"engine.online.session", "F10 session", "F10 Sitzung"},
    {"engine.online.local", "Local game", "Lokales Spiel"},
    {"engine.online.hosting", "Hosting on UDP port {0}", "Gastgeber an UDP-Port {0}"},
    {"engine.online.loading", "Loading {0}...", "{0} wird geladen..."},
    {"engine.online.joining", "Joining game {0}...", "Trete Spiel {0} bei..."},
    {"engine.online.your_code", "Online. Your code: {0}  -- friends type it under Join with code.", "Online. Dein Code: {0}  -- Freunde geben ihn unter „Mit Code beitreten“ ein."},
};

/// The engine's own texts in a language ("de", "de-AT"); null for one it does not have. English has all.
inline const std::unordered_map<std::string, std::string>* engine_texts(std::string_view language) {
    using Texts = std::unordered_map<std::string, std::string>;
    const auto made = [](const char* EngineText::*in) {
        Texts out;
        out.reserve(std::size(kEngineTexts));
        for (const auto& t : kEngineTexts) out.emplace(t.id, t.*in);
        return out;
    };
    const std::string_view word = language.substr(0, language.find_first_of("-_"));
    if (word == "en") { static const Texts t = made(&EngineText::en); return &t; }
    if (word == "de") { static const Texts t = made(&EngineText::de); return &t; }
    return nullptr;
}

/// The name of an English word of the engine within one group ("engine.use.", "Open" -> "engine.use.open");
/// null for a word that is not one of them, which is then the project's own.
inline const char* engine_text_id(std::string_view group, std::string_view english) {
    for (const auto& t : kEngineTexts)
        if (english == t.en && std::string_view(t.id).starts_with(group)) return t.id;
    return nullptr;
}

/// How one of these is handed on: "{text.engine.pick_up:Torch}". The text table turns it into words.
inline std::string engine_says(std::string_view id, std::initializer_list<std::string_view> what = {}) {
    std::string out = "{text." + std::string(id);
    char before = ':';
    for (const auto w : what) { out += before; out += w; before = '|'; }
    return out + "}";
}

/// `text` with {0}, {1}, ... filled in. What is filled in is not looked at again.
inline std::string with(std::string_view text, const std::vector<std::string_view>& what) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '{' && i + 2 < text.size() && text[i + 2] == '}' && text[i + 1] >= '0' && text[i + 1] <= '9') {
            if (const auto n = static_cast<std::size_t>(text[i + 1] - '0'); n < what.size()) out += what[n];
            i += 2;
        } else out += text[i];
    }
    return out;
}

}  // namespace schizo::ui
