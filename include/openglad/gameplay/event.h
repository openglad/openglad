#pragma once

#include <cstdint>
#include <string>

namespace og::sim {

// Event kinds emitted by the simulation layer.
// Runtime/render layers consume these to produce audio, visual FX, and UI updates.
enum class EventKind : std::uint32_t {
    None = 0,
    PlaySound = 4,     // Request sound: a=sound_id, b=0, c=source box or 0
    Notification = 8,  // Text notification: message in text field
    SetPalette = 11,   // Request palette change: a=0 normal, a=1 blue/freeze
    RequestRedraw = 12,// Force full screen redraw
    EndGame = 13,      // End game: a=ending type, b=next_level (-1 if unset)
    DamageTile = 14,   // Damage tile at grid position: a=x_pixel, b=y_pixel
    SetEnd = 15,       // Signal level end: screen sets end=1
    RequestExitConfirmation = 16, // Request prompt: a=dest_level, b=1 for withdraw prompt
    WithdrawToLevel = 17, // Request withdraw transition: a=dest_level
    ScoreChange = 18, // Score delta: a=team, b=points
    // Floating hit/heal number lifted by GameServer (never emitted by the
    // sim): a=owner entity id, b=(x<<16)|y world px,
    // c=(colour<<24)|value_q8, tick=created_tick.
    DamageNumber = 19,
};

// Simulation event record, pushed into SimEventLog during a tick.
struct Event final {
    std::uint32_t tick = 0;
    EventKind kind = EventKind::None;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    // Third scalar. It rides the wire AFTER `text` so every existing event
    // byte offset (including the #230 target_player position) stays where it
    // was. DamageNumber: see above. PlaySound: the source's box
    // (sound_source.h), which each machine plays only while one of its views
    // shows it (#468); 0 = unplaced, a cue every machine plays.
    std::uint32_t c = 0;
    // Addressee of a per-seat event. -1 broadcasts to every view (the
    // historic behavior); 0..15 is a GLOBAL player index — the same number
    // walker::user() and viewscreen::global_player_index_ carry, never a
    // team and never a local split-screen view slot.
    std::int32_t target_player = -1;
    std::string text;  // Optional text payload for Notification events
    // The index of the mission level (og::mission) the event happened in, 0
    // for the entry level and for every level that is not part of a mission.
    // Stamped from SimEventLog::current_level_ when the event is pushed. Not
    // on the wire yet: every reader of the wire treats an event as level 0.
    std::uint8_t level = 0;

    bool operator==(const Event& o) const = default;
};

} // namespace og::sim
