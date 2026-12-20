/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */
#pragma once

// Definition of STATS class

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/dirty_field_bits.h>
#include <cstdint>
#include <list>
#include <string>

class walker;
class command;

inline constexpr int NUM_SPECIALS = 6;

//
// Include file for the stats object
//

// These are for the bit-flags
inline constexpr std::int32_t BIT_FLYING     =     1;  // fly over water, trees
inline constexpr std::int32_t BIT_SWIMMING   =     2;  // move over water
inline constexpr std::int32_t BIT_ANIMATE    =     4;  // animate even when not moving
inline constexpr std::int32_t BIT_INVINCIBLE =     8;  // can't be harmed
inline constexpr std::int32_t BIT_NO_RANGED  =    16;  // no ranged attack
inline constexpr std::int32_t BIT_IMMORTAL   =    32;  // for weapons that don't die when
                                                        //   they hit
inline constexpr std::int32_t BIT_NO_COLLIDE =    64;  // fly through walkers
inline constexpr std::int32_t BIT_PHANTOM    =   128;  // use phantomputbuffer instead of
                                                        //   walkerputbuffer
inline constexpr std::int32_t BIT_NAMED      =   256;  // has a name (will have outline)
inline constexpr std::int32_t BIT_FORESTWALK =   512;  // can walk through forests
inline constexpr std::int32_t BIT_MAGICAL    =  1024;  // generally for magical weapons
inline constexpr std::int32_t BIT_FIRE       =  2048;  // for any flame weapons
inline constexpr std::int32_t BIT_ETHEREAL   =  4096;  // fly "through" walls
inline constexpr std::int32_t BIT_LAST       =  8192;
// Other special effects, etc.
inline constexpr int FAERIE_FREEZE_TIME = 40;


// Class statistics,
// for (guess what?) controlling stats, etc ..
//
class statistics
{
	public:
#define OG_STATS_DIRTY_FIELD(type, name, bit)                             \
        [[nodiscard]] type name() const noexcept { return name##_; }      \
        void set_##name(type value)                                       \
        {                                                                 \
            name##_ = value;                                              \
            mark_dirty(bit);                                              \
        }

		statistics(walker  *);
		~statistics();
		void set_controller(walker* value);
		walker* controller() const { return controller_; }
		short  try_command(std::int32_t whatcommand, std::int32_t iterations, std::int32_t info1, std::int32_t info2);
		short  try_random_walk(std::int32_t iterations);
		void set_command(std::int32_t whatcommand, std::int32_t iterations);
		void set_command(std::int32_t whatcommand, std::int32_t iterations, std::int32_t info1, std::int32_t info2);
		void add_command(std::int32_t whatcommand, std::int32_t iterations, std::int32_t info1, std::int32_t info2);
		void force_command(std::int32_t whatcommand, std::int32_t iterations, std::int32_t info1, std::int32_t info2);
		// Ghost-scare fright injection: merges into an existing forced walk
		// at the queue front instead of prepending (runaway-specials §3.2);
		// falls through to force_command(COMMAND_WALK, ...) otherwise.
		void force_fright(std::int32_t iterations, std::int32_t info1, std::int32_t info2);
		bool has_commands() const;
		void clear_command();
		// Character-switch / control-claim variant: preserves the leading run
		// of forced walk entries (fright/knockback) and does NOT un-charm
		// (runaway-specials §4); keeps the weapon reset and leader clear.
		void clear_command_for_control_switch();
		// Player-side frozen_delay drain step: decrements like the AI drains,
		// but the 1 -> 0 transition writes -kFreezeThawImmunityTicks
		// (runaway-specials §3.3 thaw immunity).
		void player_thaw_tick();
		short do_command();
		void hit_response(walker * who);
		void yell_for_help(walker *foe);  // yell and run away
		short query_bit_flags(std::int32_t myvalue) const;
        [[nodiscard]] std::int32_t bit_flags() const noexcept { return bit_flags_; }
        void set_bit_flags(std::int32_t value)
        {
            bit_flags_ = value;
            mark_dirty(og::dirty::BIT_BIT_FLAGS);
        }
        void clear_bit_flags();
		void set_bit_flags(std::int32_t someflag, short newvalue); // sets a single flag
		bool right_blocked(); // is our right blocked?
		bool right_forward_blocked();
		bool right_back_blocked();
		bool forward_blocked(); // are we blocked in front?
		// The same step asked through GameWorld::query_passable's quiet probe
		// when quiet is true (no side effect); false is the call above.
		bool forward_blocked(bool quiet);
		// The right-hand walk's three probes in the same shape (Gameplay
		// Fixes Y): quiet asks without a side effect; false is the call above.
		bool right_blocked(bool quiet);
		bool right_forward_blocked(bool quiet);
		bool right_back_blocked(bool quiet);
		// The right-hand walk's four probes, counted from the facing.
		enum class Side : short { Front = 0, RightFront = 1, Right = 2, RightBack = 3 };
		// Gameplay Fixes Y: one of the four probes asked with `quiet`, then
		// the bump the classic loud probe gave: with the setting on, a
		// melee-only bot (BIT_NO_RANGED) whose own live foe stands where the
		// probe looked runs into it (living::collide: collide_ob, a swing
		// along its heading). Everything else the probe met stays untouched.
		// Off, the probe alone. See right_walk.
		bool path_probe(Side side, bool quiet);
		// Gameplay Fixes BB (#497) and BE (#513): the turn toward a foe, and the
		// swing of walk_to_foe's near branch (a foe within 100 px on a tick the
		// bot re-plans). Both are defined at the end of stats.cpp.
		// turn_to_foe: one notch toward `aim`; answers whether the bot already
		// faced it. It serves the near branch and living::act_random's refused
		// shot (a foe anywhere in the sight box). With the setting on a bot that
		// did not face `aim` keeps it as the facing it is turning to (enddir),
		// so its next acts finish the turn, and a tower (a stationary living) is
		// snap-faced at once, its heading included.
		bool turn_to_foe(short aim);
		// near_swing: classic, init_fire() along the heading, unasked. With
		// the setting on only a bot that already faced its foe swings or
		// shoots, along that facing, and only when the blow can land: a
		// shooter asks fire_check, a melee-only bot (which fire_check always
		// refuses) asks whether a foe's body stands on its weapon's pad.
		void near_swing(bool faced, short xdelta, short ydelta);
		// A foe's body stands on this bot's weapon pad: the one place a melee-only bot's swing
		// can land (walker::fire_pad_answer: quiet, no draw, nothing built). With the setting on
		// an enemy door on the pad that is not the bot's foe is no foe's body (walker::door_on_pad;
		// Gameplay Fixes BM and BF): the bot steps at it. walk_to_foe's near branch (fix BB) and
		// the ATTACK order (fix BC) ask it. Defined at the end of stats.cpp.
		[[nodiscard]] bool foe_on_pad() const;
		// The ATTACK order's round when the shot is refused for the bot's facing, or because the
		// bot is melee-only with its foe inside its weapon's reach. Classic: it faces the foe (the
		// guard-standoff fix). With Gameplay Fixes on a bot that already faced its foe on its own
		// floor fights (fix BC); in this arm only a melee-only bot can already face its foe.
		// Defined at the end of stats.cpp.
		void attack_face_or_fight(short deltax, short deltay);
		// walk_to_foe's near branch: does the chaser take the foe find_near_foe
		// answered in place of the one it holds? A strictly nearer one (#320);
		// and, for a flyer whose held foe is on another floor, one on its own
		// floor (#447: a flyer never changes floors). Defined at the end of
		// stats.cpp.
		bool near_adopts(const walker* near_foe, std::uint32_t held_distance, bool flyer) const;
		// Gameplay Fixes BJ: a bot treats an enemy that only a locked door keeps it from as if it
		// were not there (og::reach::door_shut_exit). All defined at the end of stats.cpp.
		// keeps_foe: asked of a live held foe at the top of a SEARCH and an ATTACK round; a foe
		// only a door keeps the bot from is let go (no foe, orders and route cleared: LetGo); one
		// it holds only by its shot is ByShot; every other foe is Kept.
		enum class FoeKeep : std::uint8_t { Kept, ByShot, LetGo };
		FoeKeep keeps_foe();
		// search_round: the SEARCH order's round with a live foe: keeps_foe, then the hunt
		// (walk_to_foe), or for a foe held only by the shot a turn to it and the shot test, no step.
		void search_round();
		// end_order: the front order's count to 0 (the round's tail pops it), if one is left.
		void end_order();
		// attack_step: the ATTACK order's step toward its foe; none for a foe held only by the shot.
		void attack_step(short xdelta, short ydelta);
		// shot_attacks: direct_walk's shot test (fire_check; on a pass the orders wiped, a turn to
		// the foe and an ATTACK of 30+rng(25) rounds); true when it passed.
		bool shot_attacks(float xdelta, float ydelta);
		// idle_walk: the idle decision of `bot` (the living deciding, not the stats' owner) with no
		// foe: a bot shut out by a door is handed the door in its way (Gameplay Fixes BL), or stays.
		short idle_walk(walker& bot, std::int32_t rounds);
		// let_go: a held foe let go (no foe, orders, leader and route cleared).
		void let_go(walker& bot);
		// keeps_door: Gameplay Fixes BL's keep of a live door `bot` holds (LetGo after letting it
		// go, Kept otherwise, the door possibly replaced by the one breaks answers); Kept for a
		// bot these statistics do not name as their owner.
		FoeKeep keeps_door(walker& bot);
		// holds_door: Gameplay Fixes BL: is `bot` a bot og::reach::asks names whose foe `foe` is a
		// live door (a door holder)? Written once for its askers: keep_asked_of (which adds the
		// owner test) and walks_into_door (which adds the melee-only flag).
		static bool holds_door(const walker& bot, const walker* foe);
		// keep_asked_of: Gameplay Fixes BL: is the keep (keeps_door) asked of `bot`, a door holder
		// (holds_door, asked of `bot`'s own foe) that these statistics name as their owner? The one
		// owner test, asked by the keep and by living::act_random (a bot the keep is asked of keeps
		// its door through the one-in-80 retarget; every other walker retargets as before).
		bool keep_asked_of(const walker& bot) const;
		// walks_into_door: Gameplay Fixes BL: is `bot` a melee-only bot (BIT_NO_RANGED) that
		// og::reach::asks names, whose foe `foe` is a live door? Such a bot breaks its door by
		// walking into it: its route at any distance (never walk_to_foe's near branch), a re-plan
		// on its next chase after it is handed the door (hand_door), and its route's last hop into
		// the door (walker::follow_path_to_foe).
		static bool walks_into_door(const walker& bot, const walker* foe);
		// hand_door: Gameplay Fixes BL: the one hand-over of a door (idle_walk, keeps_door's swap
		// and the tick's hand-out): `door` set as the bot's foe, and its re-plan counter set to 0
		// when walks_into_door names it.
		static void hand_door(walker& bot, walker* door);
		// foes_not_door_shut: how many of `foes` are not door-shut for the bot (the near branch).
		std::int32_t foes_not_door_shut(const std::list<walker*>& foes);
		// Gameplay Fixes AQ: one half of a seat's slide along a wall (walker::walkstep's
		// user arm), the walker's box moved (dx, dy): with the setting on asked quietly
		// first, and only a free half takes the classic loud step. Off, the loud step.
		bool slide_half_clear(short dx, short dy);
		//short distance_to_foe(); //not in use???????
		bool right_walk();      // walk using right-hand rule
		bool direct_walk(); // walk in a line toward foe ..
		bool walk_to_foe(); // try to walk intelligently towards foe
		bool right_walk_to_point(short x, short y); // right-hand rule toward a point
		bool direct_walk_to_point(short x, short y); // walk in a line toward a point
		bool walk_to_point(short x, short y); // walk intelligently toward a point
		// walk_way: one round of the walk along the walker's way out of its level (og::mission,
		// walker::way): it stands once the centre of its box is on the way's tile.
		void walk_way();
		// Cross-floor fallback: when a foe on another floor has no A*-reachable
		// cell (common on sparse upper floors), route toward the nearest Z-stair
		// leading toward foe_floor instead of chasing the foe's x/y on our own
		// floor. Populates path_to_foe and returns true if a stair route exists.
		bool path_toward_stair(int foe_floor);

		std::string name; // for NPC's, normally ..
        OG_STATS_DIRTY_FIELD(Order, old_order, og::dirty::BIT_OLD_ORDER);
        OG_STATS_DIRTY_FIELD(std::uint8_t, old_family, og::dirty::BIT_OLD_FAMILY);
        OG_STATS_DIRTY_FIELD(std::uint32_t, last_distance, og::dirty::BIT_LAST_DISTANCE);
        OG_STATS_DIRTY_FIELD(std::int32_t, current_distance, og::dirty::BIT_CURRENT_DISTANCE);
        OG_STATS_DIRTY_FIELD(short, delete_me, og::dirty::BIT_DELETE_ME);

        OG_STATS_DIRTY_FIELD(float, hitpoints, og::dirty::BIT_HITPOINTS);
        OG_STATS_DIRTY_FIELD(float, max_hitpoints, og::dirty::BIT_MAX_HITPOINTS);
        OG_STATS_DIRTY_FIELD(float, magicpoints, og::dirty::BIT_MAGICPOINTS);
        OG_STATS_DIRTY_FIELD(float, max_magicpoints, og::dirty::BIT_MAX_MAGICPOINTS);

        OG_STATS_DIRTY_FIELD(std::int32_t, max_heal_delay, og::dirty::BIT_MAX_HEAL_DELAY);
        OG_STATS_DIRTY_FIELD(std::int32_t, current_heal_delay, og::dirty::BIT_CURRENT_HEAL_DELAY);
        OG_STATS_DIRTY_FIELD(std::int32_t, max_magic_delay, og::dirty::BIT_MAX_MAGIC_DELAY);
        OG_STATS_DIRTY_FIELD(std::int32_t, current_magic_delay, og::dirty::BIT_CURRENT_MAGIC_DELAY);
        OG_STATS_DIRTY_FIELD(float, magic_per_round, og::dirty::BIT_MAGIC_PER_ROUND);
        OG_STATS_DIRTY_FIELD(float, heal_per_round, og::dirty::BIT_HEAL_PER_ROUND);
        OG_STATS_DIRTY_FIELD(float, armor, og::dirty::BIT_ARMOR);

        // A door's level is the key it wants: og::reach's maps read it (level_written).
        [[nodiscard]] std::int32_t level() const noexcept { return level_; }
        void set_level(std::int32_t value)
        {
            level_ = value;
            mark_dirty(og::dirty::BIT_LEVEL);
            level_written();
        }
        // frozen_delay: freeze/paralysis timer. NEGATIVE = thaw-immunity phase
        // (runaway-specials §3.3), written ONLY by the player-side drain.
        // ALWAYS read via frozen_delay() (masked — never returns negatives, so
        // every legacy guard/drain/HUD/snapshot/replay reader sees
        // master-identical values) or frozen_delay_raw(). Manual unpick of
        // OG_STATS_DIRTY_FIELD preserving dirty-bit semantics byte-for-byte
        // on set; negatives never reach the wire (snapshot capture reads the
        // masked getter).
        [[nodiscard]] short frozen_delay() const noexcept
        {
            // rule: A walker in its post-thaw immunity window (negative raw freeze timer, written
            //   only by the player-side drain statistics::player_thaw_tick,
            //   src/gameplay/sim_input_handler.cpp) counts as NOT frozen for every reader: it
            //   can act and move, the HUD/snapshot/replay show 0, and every legacy freeze guard
            //   sees the classic value. The immunity itself is read through frozen_delay_raw
            //   (living.cpp climbs it +1/tick back to 0; transfer_stats copies the raw value so
            //   immunity follows the body, walker.cpp).
            // tests: StatsFright.frozen_delay_masked_getter_and_raw
            // tests: StatsFright.sim_player_thaw_immunity_window
            // tests: SemWalker1.a_thawing_walker_reads_as_unfrozen_in_the_snapshot
            return frozen_delay_ < 0 ? static_cast<short>(0) : frozen_delay_;
        }
        [[nodiscard]] short frozen_delay_raw() const noexcept { return frozen_delay_; }
        void set_frozen_delay(short value)
        {
            frozen_delay_ = value;
            mark_dirty(og::dirty::BIT_FROZEN_DELAY);
        }
        // Immunity climb: raw +1/tick toward 0. Called from living::act while
        // frozen_delay_raw() < 0, so a walker switched away mid-immunity
        // keeps climbing.
        void tick_freeze_immunity()
        {
            set_frozen_delay(static_cast<short>(frozen_delay_ + 1));
        }
        OG_STATS_DIRTY_FIELD(short, weapon_cost, og::dirty::BIT_WEAPON_COST);
        OG_STATS_DIRTY_FIELD(std::uint32_t, controller_id, og::dirty::BIT_CONTROLLER_ID);
        [[nodiscard]] unsigned short special_cost(int index) const noexcept
        {
            // plumbing: Bounds guards on special_cost[] index (getter returns 0, setter ignores)
            //   for out-of-range slot indices from Lua/snapshot; no game semantic.
            if (index < 0 || index >= NUM_SPECIALS)
                return 0;
            return special_cost_[index];
        }
        void set_special_cost(int index, unsigned short value)
        {
            // plumbing: Bounds guards on special_cost[] index (getter returns 0, setter ignores)
            //   for out-of-range slot indices from Lua/snapshot; no game semantic.
            if (index < 0 || index >= NUM_SPECIALS)
                return;
            special_cost_[index] = value;
            mark_dirty(og::dirty::BIT_SPECIAL_COST);
        }
        void adjust_hitpoints(float delta) { set_hitpoints(hitpoints_ + delta); }
        void adjust_max_hitpoints(float delta) { set_max_hitpoints(max_hitpoints_ + delta); }
        void adjust_magicpoints(float delta) { set_magicpoints(magicpoints_ + delta); }
        void adjust_max_magicpoints(float delta) { set_max_magicpoints(max_magicpoints_ + delta); }
        void adjust_magic_per_round(float delta) { set_magic_per_round(magic_per_round_ + delta); }
        void adjust_heal_per_round(float delta) { set_heal_per_round(heal_per_round_ + delta); }
        void adjust_armor(float delta) { set_armor(armor_ + delta); }
        void adjust_frozen_delay(short delta)
        {
            set_frozen_delay(static_cast<short>(frozen_delay_ + delta));
        }
		std::list<command> commands;

	private:
        void mark_dirty(std::uint8_t bit_index);
        // The level of a door's statistics is a door question's (SimEntity::door_state_written).
        void level_written() noexcept;
        // Gameplay Fixes BE: turn_to_foe's kept turn (setting on, foe not faced); end of stats.cpp.
        bool keep_turn(short aim);

        Order old_order_ = Order::Living;
        std::uint8_t old_family_ = FAMILY_SOLDIER;
        std::uint32_t last_distance_ = 0;
        std::int32_t current_distance_ = 0;  // Distances (to foe) are used for AI walking
        std::int32_t bit_flags_ = 0;         // holds (currently) 32 bit flags
        short delete_me_ = 0;

        float hitpoints_ = 0.0f;
        float max_hitpoints_ = 0.0f;
        float magicpoints_ = 0.0f;
        float max_magicpoints_ = 0.0f;

        std::int32_t max_heal_delay_ = 0;
        std::int32_t current_heal_delay_ = 0;
        std::int32_t max_magic_delay_ = 0;
        std::int32_t current_magic_delay_ = 0;
        float magic_per_round_ = 0.0f; // magic we regain each round
        float heal_per_round_ = 0.0f;  // hp we regain each round
        float armor_ = 0.0f; // reduces damage against us

        std::int32_t level_ = 0;
        short frozen_delay_ = 0;              // use for paralyzing..
        unsigned short special_cost_[NUM_SPECIALS] = {};  // cost of our special ability
        short weapon_cost_ = 0;                          // cost of our weapon
        std::uint32_t controller_id_ = 0;
		walker* controller_ = nullptr;
		walker* owner_ = nullptr;
};

// The classic front probe is the loud one.
inline bool statistics::forward_blocked() { return forward_blocked(false); }
inline bool statistics::right_blocked() { return right_blocked(false); }
inline bool statistics::right_forward_blocked() { return right_forward_blocked(false); }
inline bool statistics::right_back_blocked() { return right_back_blocked(false); }

#undef OG_STATS_DIRTY_FIELD

class command
{
	public:
		command();
		// command to execute
		std::int32_t commandtype;
		// # times to execute command
		std::int32_t commandcount;
		// parameters to command
		std::int32_t com1;
		std::int32_t com2;
		// True only for entries injected via statistics::force_command
		// (fright/knockback/flee/shove); add_command leaves it false.
		// Never serialized: snapshot apply clears the queue
		// (world_snapshot.cpp) and no save/replay path persists commands
		// (docs/runaway-effects-design.md §3.2), so the flag is
		// wire/dump-free.
		bool forced = false;
};
