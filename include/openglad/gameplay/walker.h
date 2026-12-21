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

// Definition of WALKER class
//
// walker inherits from SimEntity (SDL-free) for position, size, identity,
// state, and animation frame tracking. Rendering data lives in an optional
// pixieN component (render_) created when graphics are available.

#include <openglad/gameplay/sim_entity.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/kit_state.h>
#include <openglad/gameplay/mission_routes.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Forward declarations
class PixieData;
class guy;
class statistics;
namespace og::gameplay {
class IRenderComponent;
}
namespace og::mission {
enum class TransferKind : std::uint8_t;
}

// Opaque state type for pathfinding nodes. States are encoded grid coordinates
// (not real pointers); the A* solver treats them as opaque handles and never
// dereferences them. See <openglad/gameplay/astar.h>.
using PathState = void*;

class walker : public og::sim::SimEntity
{
	public:
#define OG_WALKER_DIRTY_FIELD(type, name, bit)                           \
    [[nodiscard]] type name() const noexcept { return name##_; }         \
    void set_##name(type value)                                          \
    {                                                                    \
        name##_ = value;                                                 \
        mark_dirty(bit);                                                 \
    }

		walker(const PixieData& data);
		walker();  // Headless constructor (no rendering data)
		~walker() override;
		walker(const walker&) = delete;
		walker& operator=(const walker&) = delete;
		walker(walker&&) = delete;
		walker& operator=(walker&&) = delete;

		// Render component management
		void attach_render(const PixieData& data);
		void set_data(const PixieData& data);  // Update render graphics (for editor)
		bool has_render() const { return render_ != nullptr; }
		const unsigned char* bmp_data() const;
		og::gameplay::IRenderComponent* render_component() { return render_.get(); }
		const og::gameplay::IRenderComponent* render_component() const { return render_.get(); }

		// Animation frame management (sim state in SimEntity::frame/frames;
		// render bmp pointer updated via render component)
		short set_frame(short framenum);
		short next_frame();

		void set_myguy_view(guy* guy_view);
		void set_owned_myguy(std::unique_ptr<guy> owned_guy);
		void clear_myguy();
		void move_myguy_to(walker* target);
		void set_foe(walker* target);
		walker* foe() const { return foe_; }
		void set_leader(walker* target);
		walker* leader() const { return leader_; }
		void set_owner(walker* target);
		walker* owner() const { return owner_; }
		void set_collide_ob(walker* target);
		walker* collide_ob() const { return collide_ob_; }
		void sync_ids_from_pointers();
		bool reset(void);
			short move(short x, short y);
			void worldmove(float x, float y);
			// A level of a mission with a stack link (og::mission, mission_exits.cpp): the exit
			// tile under the walker's centre queues its move to the level above or below, and
			// finish_exit_move finishes a stair's or a fall's move once the mission applied it.
			void take_exit_tile();
			void finish_exit_move(og::mission::TransferKind kind, bool moved);
#ifdef TESTING
			// Test-only oracle for the fall-damage accumulator (fall_stories_
			// below); compiled out of production builds.
			int fall_stories_for_test() const;
#endif
			virtual bool setxy(short x, short y);
			// Overloads to avoid implicit narrowing at call sites. These forward to the virtual short-based API.
			bool setxy(std::int32_t x, std::int32_t y) { return setxy(static_cast<short>(x), static_cast<short>(y)); }
			bool setxy(std::uint32_t x, std::uint32_t y) { return setxy(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)); }
			bool setxy(float x, float y) { return setxy(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)); }
			void setworldxy(float x, float y);
			float worldx() const { return SimEntity::worldx(); }
			float worldy() const { return SimEntity::worldy(); }
			bool walk();
			bool walkstep(float x, float y);
			// Convenience overloads to avoid implicit int->float conversions at call sites.
			bool walkstep(std::int32_t x, std::int32_t y) { return walkstep(static_cast<float>(x), static_cast<float>(y)); }
			bool walkstep(short x, short y) { return walkstep(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)); }
			virtual bool walk(float x, float y);
		void find_path_to_foe();
		void find_path_to_point(short x, short y);
		void follow_path_to_foe();
		bool init_fire();
		bool init_fire(short xdir, short ydir);
		// fire_check's test weapon, placed and headed for the way this walker faces, its waver
		// drawn as fire() draws a shot's; the heading table itself takes the facing `dir` and the
		// waver (og::reach's shot term asks it with the facing toward its body and no waver).
		void set_weapon_heading(walker *weapon);
		void set_weapon_heading(walker *weapon, short dir, signed char waver);
		walker  * fire();
		// Where fire() puts the weapon it creates: the top-left corner of
		// `weapon`'s box one pixel outside this walker, on the side
		// facing(lastx(), lasty()) names (or `dir`). The one table fire(),
		// set_weapon_heading() and og::reach's shot term read.
		void weapon_pad(const walker& weapon, short& px, short& py);
		void weapon_pad(const walker& weapon, short& px, short& py, short dir);
		// What the pad fire() would place the weapon on holds, probed quietly
		// with a detached weapon: Clear (the weapon would fly); Terrain (the
		// grid refuses it: a wall, the map edge, a tree's crown or trunk for a
		// weapon that neither flies nor walks the forest; every weapon crosses
		// water); Body (a body a weapon probe meets and fire()
		// would strike in melee: an enemy living or a generator); NoProbe (a
		// non-living caster, or a weapon the loader cannot make). Own-team
		// bodies pass, as the weapon passes them; an enemy tree or weapon in
		// flight (with the setting off a door too) is passed by a weapon probe
		// (obmap.cpp's weapon-vs-weapon arm) and answers Clear, though fire()
		// blocks on it 4 times in 10. weapon_family -1 probes current_weapon(); a cast
		// that swaps a weapon in for its fire() (the archer's EXPLODING BOLT)
		// passes its family. The soldier's, cleric's and archmage's weapon
		// hooks leave the box alone, so the pad is fire()'s for them too; the
		// soldier's out-of-blades veto (its on_fire_weapon) is the one refusal
		// the probe cannot see, and no gate asks the soldier's pad.
		// No entity made, no draw, nothing eaten or opened. A bot gate's question.
		// With weapons_block, an enemy weapon in flight or grown tree on the pad
		// (setting off, a door too), which the lenient probe passes and fire()
		// meets on 4 rolls in 10, answers Weapon: the strict question takes the
		// clash roll as lost, still drawing nothing (Gameplay Fixes AV). With the
		// setting on an enemy door on the pad stops both questions: Body (BM).
		enum class PadAnswer : std::uint8_t { Clear, Terrain, Body, NoProbe, Weapon };
		[[nodiscard]] PadAnswer fire_pad_answer(std::int32_t weapon_family = -1,
		                                        bool weapons_block = false);
		// fire_pad_answer(weapon_family, weapons_block) == PadAnswer::Clear.
		[[nodiscard]] bool fire_pad_clear(std::int32_t weapon_family = -1,
		                                  bool weapons_block = false);
		// With the Gameplay Fixes setting on: does a live enemy door that is not
		// this walker's foe stand on fire()'s pad (for the current weapon)? Since
		// Gameplay Fixes BM such a door stops the quiet pad question as it stops
		// the swing, so statistics::foe_on_pad asks this too: a bot leaves a door
		// alone (Gameplay Fixes BF). Asked with the detached weapon of
		// fire_pad_answer, which holds no key, through the doors-only question
		// (GameWorld::door_bars_at): a door the walker holds the key to counts.
		// False with the setting off and for a walker that cannot ask its pad.
		// No entity, no draw, nothing eaten or opened.
		[[nodiscard]] bool door_on_pad();
		// Room on fire()'s pad (for the current weapon, or weapon_family) for a
		// summon of this walker's own of (body_order, body_family), standing
		// where the weapon stands (the druid's SUMMON FAERIE): the cast's own
		// passability question, asked quietly with a detached body owned by this
		// walker (og::sim::summon_room_at), never this walker's own body (#423).
		// False for a non-living, or a weapon or body the loader cannot make. No
		// entity, no draw, nothing eaten or opened. A bot gate's question.
		[[nodiscard]] bool pad_room(Order body_order, std::int32_t body_family,
		                            std::int32_t weapon_family = -1);
		virtual bool act();
		short set_act_type(short num);
		short restore_act_type();
		virtual bool collide(walker  *ob);
		bool attack(walker  *target);
		virtual bool animate();
		bool set_frame_from_current_walk_animation();
		bool set_order_family(Order order, std::uint8_t family);
		virtual Order query_order() const
		{
			return order();
		}
		walker  *create_weapon();
		// Read-only recovery-objective feasibility. A profile with an arbitrary
		// family customize/on-fire hook cannot be dry-run safely and is
		// conservatively ineligible, as is a missing loader profile. Otherwise
		// the detached prospective weapon follows the real loader/stat path
		// without an id, list insertion, or RNG. A valid zero reach stays valid.
		[[nodiscard]] std::int32_t prospective_weapon_reach(short xdelta,
		                                                    short ydelta);
		[[nodiscard]] bool can_approach_weapon_range(const walker* objective);
		// A detached profile walker: the ordinary walker fields and statistics
		// without the construction-time path cadence draw, never in a list or
		// the obmap, no entity id. Its three readers are the prospective
		// weapon-reach query and the pad probe (walker.cpp) and the raised-body
		// probe (body_spot_clear, respawn.cpp), so the tag and its constructor
		// are public.
		struct WeaponProfileProbeTag {};
		explicit walker(WeaponProfileProbeTag);
		// Why a fire_check() attempt was denied. Callers that care (the
		// COMMAND_ATTACK melee loop) distinguish the orientation denials —
		// Facing, and NoRanged with the foe inside the weapon's reach ("the foe is in reach
		// but we are pointed the wrong way / can only hit by facing") —
		// from every other denial, because the classic response to ANY
		// denial (walk toward the foe, sliding perpendicular when blocked)
		// deadlocks two adjacent fighters forever. The reach gate runs
		// before the NoRanged/NoMagic gates so those two denials imply the
		// foe is within reach. See docs/GAMEPLAY_FIXES_FROM_CLASSIC.md
		// (guard-standoff melee deadlock, 2026-07-07).
		enum class FireCheckDenial : std::uint8_t
		{
			None,        // check passed
			NoFoe,       // nothing to fire at
			NoRanged,    // BIT_NO_RANGED family (melee-only)
			NoMagic,     // weapon costs more magic than we have
			OutOfRange,  // foe beyond weapon stepsize*lineofsight
			Facing,      // in reach, but curdir is not toward the foe
			WallBlocked, // the shot ray hits terrain first, or with Gameplay Fixes on
			             // an enemy door that is not the foe (fix BF)
			RayMiss,     // the shot ray ran full range without a hit
		};
		bool fire_check(short xdelta, short ydelta,
		                FireCheckDenial* denial = nullptr);
		// What one step of a flying weapon met (flight_step).
		enum class FlightStep : std::uint8_t { Flew, Struck, Stopped };
		// One step of a weapon in flight: walk() along its heading, and what that met.
		// act_fire takes it every act; with Gameplay Fixes on, fire_check's probe takes
		// the same step (fix BD). Defined at the end of walker_movement.cpp.
		[[nodiscard]] FlightStep flight_step();
		// Gameplay Fixes BD (#538): fire_check's ray, flown the way the shot flies. No
		// answer with the setting off (the classic loop asks). When it answers it sets
		// the probe dead and writes *denial. Gameplay Fixes BF: an enemy door that is not
		// the foe refuses it (WallBlocked). Defined at the end of walker_movement.cpp.
		// With every_door_stops (og::reach's shot term) every live enemy door refuses it, the
		// shooter's own foe included.
		[[nodiscard]] std::optional<bool> line_check_flight(walker* weapon, const walker* ignored_foe,
		                                                    FireCheckDenial* denial,
		                                                    bool every_door_stops = false);
		// fire_check's ray target besides the bodies it meets: `target` when it is a live, visible,
		// hostile ignored body (a mode ball), else none. Defined at the end
		// of walker.cpp.
		[[nodiscard]] static const walker* ignored_target(const walker& target, const walker& weapon);
		// The reach of a configured weapon: its step times its line of sight (the line check's
		// reach gate, the prospective reach and og::reach's shot term read it).
		[[nodiscard]] static std::int32_t weapon_reach(const walker& weapon);
		// The detached test weapon (`weapon`, built with WeaponProfileProbeTag) of this walker's
		// current weapon, profiled by configure_weapon_profile_base for the heading, without the
		// family's weapon hook; false with no world or a weapon the loader cannot make. Defined at
		// the end of walker.cpp.
		bool unhooked_weapon(walker& weapon, float heading_x, float heading_y);
		// The firing box: |xdelta| and |ydelta| both under lineofsight() * 16 (living::act_random
		// fires only inside it; og::reach's shot term judges only inside it). Defined at the end of
		// walker.cpp.
		[[nodiscard]] bool in_firing_box(short xdelta, short ydelta) const;
		// A bot: a living no player drives (user() == -1). Defined at the end of walker.cpp.
		[[nodiscard]] bool is_bot() const;
		// The 3:1 snap of a delta toward a target: a delta more than three times longer on one axis
		// than on the other is taken as straight along that axis (the other is zeroed). The chase's
		// straight walk and its shot test (statistics::direct_walk, statistics::shot_attacks) and the
		// planned approach (can_approach_weapon_range) ask it: one rule.
		template <class T>
		static void snap_three_to_one(T& dx, T& dy)
		{
			// rule: A delta more than three times longer on x than on y is taken as straight along x;
			//   then one more than three times longer on y than on x as straight along y.
			// tests: SemWalker2.a_planned_approach_goes_straight_past_three_to_one_and_diagonal_otherwise
			// tests: SemAi4.a_chaser_that_can_land_a_shot_stops_and_attacks
			// tests: SemBotReach.a_bot_kept_only_by_its_shot_faces_its_foe_and_shoots_without_a_step
			if (std::abs(dx) > std::abs(3 * dy))
				dy = 0;
			// rule: (the same rule, the y axis, asked after the x axis)
			// tests: SemWalker2.a_planned_approach_goes_straight_past_three_to_one_and_diagonal_otherwise
			// tests: SemAi4.a_chaser_that_can_land_a_shot_stops_and_attacks
			if (std::abs(dy) > std::abs(3 * dx))
				dx = 0;
		}
		// Snap-face a (foe) direction: sets curdir AND enddir (so the
		// act() pre-turn doesn't fight it) AND lastx/lasty (the thrown-
		// weapon heading that set_weapon_heading() reads).
		void face_delta(short xdelta, short ydelta);
		// A living of a family that never moves (a tower). Defined at the end
		// of walker.cpp.
		[[nodiscard]] bool stationary() const;
		// A walker flies while it has the FLYING flag or flight ticks left (a flight potion; the
		// one tick a walker stuck in a wall is given): the simulation's one test (the drawing code
		// and two pack scripts still write their own, #586). Defined at the end of walker.cpp.
		[[nodiscard]] bool flies() const;
		// A door: weapon order and the door's family (a golem's family number is a door's).
		// Gameplay Fixes BF asks it. Defined at the end of walker_movement.cpp.
		[[nodiscard]] bool is_door() const;
		// The same test of an order and a family, before a walker of them exists.
		[[nodiscard]] static bool is_door_kind(Order order, int family) noexcept;
		// The hit points, and the maximum, the loader gives a walker of `order` and `family` as
		// it creates it, `table_hp` being the family table's and `pack_declared` the loader's
		// record that a class pack declared them: the table's, but a door's 7,500 with the
		// Gameplay Fixes setting on (Gameplay Fixes BN, a door has 7,500 hit points) unless a
		// pack declared the door's. Defined at the end of walker_movement.cpp.
		[[nodiscard]] static float created_hitpoints(Order order, int family, float table_hp,
		                                             bool pack_declared) noexcept;
		bool query_next_to();
		// Why a special() attempt produced nothing. Only the player-input
		// path asks: a silent no-op there reads as a broken key, while the
		// AI and Lua callers poll special() constantly and must stay
		// cue-free. Dead/NoStats/NotLiving are engine-state failures nobody
		// can act on; the other four are worth voicing. The optional reason
		// receives the cast's HUD text without emitting any event itself.
		enum class SpecialFailure : std::uint8_t
		{
			None,           // the special fired
			Disabled,       // specials_disabled() placed-NPC flag
			Dead,           // corpse casting
			NoStats,        // no statistics object
			NoMP,           // magicpoints below special_cost
			NotLiving,      // weapons/FX/treasure have no specials
			ScriptDeclined, // the family hook ran and returned false
			Unavailable,    // the slot is not in play: cost kSpecialCostDisabled
		};
		bool special(SpecialFailure* why = nullptr, std::string* reason = nullptr);
		bool teleport();
		bool teleport_ranged(std::int32_t range);
		std::int32_t  turn_undead(std::int32_t range, std::int32_t power);
		// How many foes within `range` TURN UNDEAD could turn (undead, not
		// warded). The same question turn_undead's kill loop asks; draws
		// nothing.
		std::int32_t  undead_foes_in_range(std::int32_t range);
		virtual short shove(walker  *target, short x, short y);
		virtual bool eat_me(walker  *eater);
		// #160 exit-pad re-trigger latch (full contract on exit_latched_ in
		// the private section). latch_exit_contact is called by ob_pass_check
		// on the first movement probe that eats an exit pad; while latched,
		// further exit-pad eats are skipped. update_exit_latch runs every
		// living::act tick and clears the latch once this walker's bbox has
		// fully left the latched pad's rect.
		void latch_exit_contact(const walker* pad);
		[[nodiscard]] bool exit_latched() const noexcept { return exit_latched_; }
		void update_exit_latch();
		virtual void set_direct_frame(short whichframe);
		bool turn(short targetdir);
		short spaces_clear(); // how many (of 8) spaces around us are clear
		void transfer_stats(walker  *newob); // transfer values to new walker
		void transform_to(Order whatorder, std::int32_t whatfamily); // change picture, etc.
		virtual bool death(); // called when death/destruction occurs ..
		void generate_bloodspot(); // make a permanent stain ..
			virtual walker* do_summon(std::uint8_t whatfamily, std::int32_t summon_lifetime);
		virtual bool check_special();
		void center_on(walker  *target);  // center us on target
		virtual void set_difficulty(std::uint32_t whatlevel);
			std::int32_t distance_to_ob(const walker * target) const;
			std::int32_t distance_to_ob_center(const walker * target) const;
			virtual short facing(short x, short y);
			// Convenience overloads to avoid implicit float->short conversions at call sites.
			// These forward to the virtual short-based implementations.
			short facing(std::int32_t x, std::int32_t y) { return facing(static_cast<short>(x), static_cast<short>(y)); }
			short facing(float x, float y) { return facing(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)); }
			short shove(walker* target, std::int32_t x, std::int32_t y) { return shove(target, static_cast<short>(x), static_cast<short>(y)); }
			short shove(walker* target, float x, float y) { return shove(target, static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)); }
			unsigned char query_team_color() const;
		std::int32_t is_friendly(const walker *target) const;
		// is_friendly without its null and dead tests: the side question. A
		// thing that acts from its own death (a blast) asks it (the Lua
		// walker:sides_friendly). It compares the colours of the two
		// alliance heads: with Gameplay Fixes AZ each walker's own, a thing
		// marked KIT_RIDER its walker's. `target` must not be null. Defined
		// in walker.cpp.
		std::int32_t sides_friendly(const walker *target) const;
		std::int32_t is_friendly_to_team(unsigned char team) const;
		// Gameplay Fixes AD (#412): true while this walker's charm runs
		// (charm_left() > 0) with the setting on; New Specials (#430): true
		// while a ghost rides this walker (possess_link set, not hidden), on
		// both values. Every owner-chain climb stops here: a charmed or
		// possessed troop or summon heads its own chain and fights for the
		// colour it wears. Defined in walker_specials.cpp.
		bool charmed_head() const;
		// Gameplay Fixes AP (#429): the one owner-chain climb. chain_next is
		// the next link up, or nullptr where every climb stops (no owner, a
		// self-loop, a walker charmed_head names); a dead owner is
		// climbed through. chain_head is the top of the climb, the person
		// behind a blow (the score gate's hero, experience, credit);
		// alliance_head is the head is_friendly reads: with the setting on
		// the walker itself (fix AZ, every walker fights for the colour it
		// wears), except a walker marked KIT_RIDER (a weapon or an effect),
		// which answers the live walker it rides, its owner, one hop;
		// off the classic climb, which stops at a dead owner and at a
		// possessed body. Defined in walker_specials.cpp.
		walker* chain_next() const;
		walker* chain_head();
		const walker* chain_head() const;
		const walker* alliance_head() const;
		// Gameplay Fixes AZ (#502): the colour this walker fights for, the
		// one its alliance head wears: with the setting on its own colour,
		// or for a thing that rides a live walker that walker's colour now;
		// off, the colour of the classic friendliness head. With the setting
		// on walker::attack reads it as the side of a blow (the score gate's
		// colour half, the payments), kill_stamp_team as the kill's team, and
		// the modes (the Lua walker:fights_for_team) as the colour a striking
		// thing plays for. Defined in walker_specials.cpp.
		unsigned char fights_for_team() const;
		// #503: the one owner-chain walk. climb goes up from this walker
		// while `step` names a next link (chain_next, or the classic
		// friendliness step alliance_next_classic) and returns the walker it
		// stops at; with `top_living` it also stores the topmost living it
		// passed (credit_head). Past kOwnerLoopCheck links it asks
		// cut_owner_loop, which clears the link that closes an owner loop
		// (A owns B owns A) and logs it once. Defined in walker_specials.cpp.
		using ChainStep = walker* (walker::*)() const;
		static constexpr int kOwnerLoopCheck = 16;
		const walker* climb(ChainStep step, walker** top_living = nullptr) const;
		walker* alliance_next_classic() const;
		bool cut_owner_loop() const;


		// stats (unique_ptr ownership is protected; getter returns raw pointer)
		statistics* stats() const { return stats_.get(); }
		OG_WALKER_DIRTY_FIELD(float, lastx, og::dirty::BIT_LASTX);
		OG_WALKER_DIRTY_FIELD(float, lasty, og::dirty::BIT_LASTY);
		// Vertical velocity for projectile arcs/gravity (pixels/tick). Only
		// projectiles use it; 0 for everything else (legacy flat behavior).
		OG_WALKER_DIRTY_FIELD(float, vz, og::dirty::BIT_VZ);
		OG_WALKER_DIRTY_FIELD(float, stepsize, og::dirty::BIT_STEPSIZE);
		// used for elven forestwalk
		OG_WALKER_DIRTY_FIELD(float, normal_stepsize, og::dirty::BIT_NORMAL_STEPSIZE);
		// Current direction facing
		OG_WALKER_DIRTY_FIELD(signed char, curdir, og::dirty::BIT_CURDIR);
		// Proposed direction facing
		OG_WALKER_DIRTY_FIELD(char, enddir, og::dirty::BIT_ENDDIR);
		OG_WALKER_DIRTY_FIELD(float, damage, og::dirty::BIT_DAMAGE);
		OG_WALKER_DIRTY_FIELD(float, fire_frequency, og::dirty::BIT_FIRE_FREQUENCY);
		OG_WALKER_DIRTY_FIELD(float, busy, og::dirty::BIT_BUSY);
		OG_WALKER_DIRTY_FIELD(unsigned short, current_weapon, og::dirty::BIT_CURRENT_WEAPON);
		OG_WALKER_DIRTY_FIELD(unsigned short, default_weapon, og::dirty::BIT_DEFAULT_WEAPON);
		OG_WALKER_DIRTY_FIELD(float, attack_lunge, og::dirty::BIT_ATTACK_LUNGE);
		OG_WALKER_DIRTY_FIELD(float, attack_lunge_angle, og::dirty::BIT_ATTACK_LUNGE_ANGLE);
		OG_WALKER_DIRTY_FIELD(float, hit_recoil, og::dirty::BIT_HIT_RECOIL);
		OG_WALKER_DIRTY_FIELD(float, hit_recoil_angle, og::dirty::BIT_HIT_RECOIL_ANGLE);
		OG_WALKER_DIRTY_FIELD(float, last_hitpoints, og::dirty::BIT_LAST_HITPOINTS);
		OG_WALKER_DIRTY_FIELD(char, action, og::dirty::BIT_ACTION);
		[[nodiscard]] char act_type() const noexcept { return act_type_; }
		void set_act_type_state(char value)
		{
			act_type_ = value;
			mark_dirty(og::dirty::BIT_ACT_TYPE);
		}
		OG_WALKER_DIRTY_FIELD(char, old_act_type, og::dirty::BIT_OLD_ACT_TYPE);
		OG_WALKER_DIRTY_FIELD(char, ani_type, og::dirty::BIT_ANI_TYPE);
		OG_WALKER_DIRTY_FIELD(signed char, cycle, og::dirty::BIT_CYCLE);
		OG_WALKER_DIRTY_FIELD(unsigned char, drawcycle, og::dirty::BIT_DRAWCYCLE);
		OG_WALKER_DIRTY_FIELD(char, current_special, og::dirty::BIT_CURRENT_SPECIAL);
		// for non-colliding objects
		OG_WALKER_DIRTY_FIELD(char, ignore, og::dirty::BIT_IGNORE);
		// Zardus: ADD: in_act should be set while in an action
		OG_WALKER_DIRTY_FIELD(bool, in_act, og::dirty::BIT_IN_ACT);
		// is our shifter/alternate key pressed?
		OG_WALKER_DIRTY_FIELD(short, shifter_down, og::dirty::BIT_SHIFTER_DOWN);
		OG_WALKER_DIRTY_FIELD(short, yo_delay, og::dirty::BIT_YO_DELAY);
		// cycles after failed exit choice
		OG_WALKER_DIRTY_FIELD(short, skip_exit, og::dirty::BIT_SKIP_EXIT);
		OG_WALKER_DIRTY_FIELD(unsigned char, outline, og::dirty::BIT_OUTLINE);
		OG_WALKER_DIRTY_FIELD(bool, hurt_flash, og::dirty::BIT_HURT_FLASH);
		// how much life summoned guys have ..
		OG_WALKER_DIRTY_FIELD(std::int32_t, lifetime, og::dirty::BIT_LIFETIME);
		// These two are used for
		// speed potions, etc.
		OG_WALKER_DIRTY_FIELD(float, speed_bonus, og::dirty::BIT_SPEED_BONUS);
		OG_WALKER_DIRTY_FIELD(std::int32_t, speed_bonus_left, og::dirty::BIT_SPEED_BONUS_LEFT);
		// If we're still being charmed
		OG_WALKER_DIRTY_FIELD(short, charm_left, og::dirty::BIT_CHARM_LEFT);
		// for fighter's blades
		OG_WALKER_DIRTY_FIELD(short, weapons_left, og::dirty::BIT_WEAPONS_LEFT);
		// used to open doors
		OG_WALKER_DIRTY_FIELD(std::uint32_t, keys, og::dirty::BIT_KEYS);
		// used for seeing treasures, etc. on radar
		OG_WALKER_DIRTY_FIELD(short, view_all, og::dirty::BIT_VIEW_ALL);
		OG_WALKER_DIRTY_FIELD(std::int32_t, lineofsight, og::dirty::BIT_LINEOFSIGHT);
		OG_WALKER_DIRTY_FIELD(int, path_check_counter, og::dirty::BIT_PATH_CHECK_COUNTER);
		OG_WALKER_DIRTY_FIELD(std::uint32_t, foe_id, og::dirty::BIT_FOE_ID);
		OG_WALKER_DIRTY_FIELD(std::uint32_t, leader_id, og::dirty::BIT_LEADER_ID);
		OG_WALKER_DIRTY_FIELD(std::uint32_t, owner_id, og::dirty::BIT_OWNER_ID);
		OG_WALKER_DIRTY_FIELD(std::uint32_t, collide_ob_id, og::dirty::BIT_COLLIDE_OB_ID);
		// Level-entry spawn point: where this walker was deployed at level
		// start (marker, teleport scatter, or authored placement). Recorded
		// once at the deploy sites; the classic respawn engine revives
		// eligible walkers here. -1/-1 = never recorded (legacy default).
		// spawn_level is the index, in its mission, of the level the spawn
		// point lies in (0 in a lone level).
		OG_WALKER_DIRTY_FIELD(std::int16_t, spawn_x, og::dirty::BIT_SPAWN_X);
		OG_WALKER_DIRTY_FIELD(std::int16_t, spawn_y, og::dirty::BIT_SPAWN_Y);
		OG_WALKER_DIRTY_FIELD(std::uint8_t, spawn_level, og::dirty::BIT_SPAWN_LEVEL);
		void set_spawn_point(short x, short y, std::uint8_t level)
		{
			set_spawn_x(static_cast<std::int16_t>(x));
			set_spawn_y(static_cast<std::int16_t>(y));
			set_spawn_level(level);
		}
		// New Specials entity state. kit_state is the KIT_* byte of
		// kit_state.h (HIDDEN, FEARLESS, WARD, CHANNEL). possess_link is the
		// id of the walker on the other side of a possession (the host on
		// the ghost, the ghost on the host; 0 = none); possess_ticks is the
		// countdown the HOST carries (0 = permanent while linked). All three
		// are 0 on every walker unless a New Specials kit wrote them, and
		// neither transform_to nor transfer_stats touches them.
		OG_WALKER_DIRTY_FIELD(std::uint8_t, kit_state, og::dirty::BIT_KIT_STATE);
		OG_WALKER_DIRTY_FIELD(std::uint32_t, possess_link, og::dirty::BIT_POSSESS_LINK);
		OG_WALKER_DIRTY_FIELD(std::int16_t, possess_ticks, og::dirty::BIT_POSSESS_TICKS);
		// A special's rest between casts: the ticks left (living::act counts
		// it down) and the 1-based slot that rests (0 = none). One clock per
		// walker; only that slot's special waits, attacks and the other
		// specials do not (packs/core/lib/living_common.lua, with_rest).
		OG_WALKER_DIRTY_FIELD(std::int32_t, special_rest_left, og::dirty::BIT_SPECIAL_REST_LEFT);
		OG_WALKER_DIRTY_FIELD(std::int32_t, special_rest_slot, og::dirty::BIT_SPECIAL_REST_SLOT);
		[[nodiscard]] bool hidden() const noexcept
		{
			return (kit_state() & KIT_HIDDEN) != 0;
		}
		[[nodiscard]] bool fearless_bit() const noexcept
		{
			return (kit_state() & KIT_FEARLESS) != 0;
		}
		// Sets or clears KIT_HIDDEN and keeps the collision table in step,
		// the way set_dormant does: hiding pulls the walker out of the obmap,
		// revealing re-registers it at its spot unless it is ignored or
		// dormant. Behaviour (who skips a hidden walker) lives elsewhere.
		void set_hidden(bool value);
		std::int32_t regen_delay() const { return regen_delay_; }
		void set_regen_delay(std::int32_t value)
		{
			regen_delay_ = value;
			mark_dirty(og::dirty::BIT_REGEN_DELAY);
		}
		// Per-placed-NPC scenario extras (level file v10, reserved[3..5]).
		// Authoritative-side sim state only: mirrors never simulate, so these
		// are never replicated (no dirty bit, not in EntitySnapshot).
		//
		// specials_disabled: the walker never uses its family special — both
		// the direct walker::special() execution path and the AI's
		// living::check_special() decision are gated on it.
		[[nodiscard]] bool specials_disabled() const noexcept
		{
			return specials_disabled_;
		}
		void set_specials_disabled(bool value) noexcept
		{
			specials_disabled_ = value;
		}
		// spawn_delay: sim ticks past level start before a placed walker
		// enters the world. While the delay has not elapsed the walker is
		// dormant (see dormant()).
		[[nodiscard]] std::uint16_t spawn_delay() const noexcept
		{
			return spawn_delay_;
		}
		void set_spawn_delay(std::uint16_t value) noexcept
		{
			spawn_delay_ = value;
		}
		// save_all_protected: npc_flags bit 2 ("protected") from the level
		// file. When ANY placed walker on the level carries it, the
		// SCEN_TYPE_SAVE_ALL death check watches ONLY flagged walkers (the
		// mission-critical cast); when none does, the legacy rule applies
		// (any named team-0 living). Authoritative-side sim state only, like
		// the other per-placed-NPC extras above.
		[[nodiscard]] bool save_all_protected() const noexcept
		{
			return save_all_protected_;
		}
		void set_save_all_protected(bool value) noexcept
		{
			save_all_protected_ = value;
		}
		// guard_hold_post: npc_flags bit 1 ("hold post") from the level file.
		// Selects the per-guard wake policy: an ACT_GUARD living normally
		// converts to ACT_RANDOM pursuit the first time a foe is inside its
		// sight range with a clear sight line (walker::act_guard); a
		// hold-post guard never converts — it keeps the classic stationary
		// sentry behavior. Meaningless for non-guards. Authoritative-side
		// sim state only, like the other per-placed-NPC extras above.
		[[nodiscard]] bool guard_hold_post() const noexcept
		{
			return guard_hold_post_;
		}
		void set_guard_hold_post(bool value) noexcept
		{
			guard_hold_post_ = value;
		}
		// summoned: a runtime-conjured living (archmage illusion/elemental,
		// cleric raise — living::do_summon and friends). Ammunition, not a
		// character: never a SCEN_TYPE_SAVE_ALL mission loss, no matter how
		// it is named or teamed. Sticky for the walker's whole life — the
		// owner() link is severed when the summoner dies, so the exemption
		// cannot ride on it.
		[[nodiscard]] bool summoned() const noexcept { return summoned_; }
		void set_summoned(bool value) noexcept { summoned_ = value; }
		// dormant: a delayed-spawn walker that has not activated yet. It does
		// not act, is not drawn, sits outside the obmap (uncollidable and
		// untargetable), and is excluded from snapshot capture — but its team
		// still counts as alive for level-completion checks. set_dormant
		// maintains obmap membership (see walker.cpp); GameWorld::tick wakes
		// it once the level tick counter passes spawn_delay().
		[[nodiscard]] bool dormant() const noexcept { return dormant_; }
		void set_dormant(bool value);
		// Server-only transient (like path_to_foe): the world tick on which
		// this walker last began a SELF-teleport — walker::teleport /
		// teleport_ranged, i.e. spell blinks and marker beacons; map
		// teleporter pads never set it. Stamped the moment the teleport
		// begins (before any destination probing) and consumed by the CTF
		// phase of the same tick; always stale at tick boundaries, so
		// snapshots and replays are unaffected. Never replicated: no dirty
		// bit, not in EntitySnapshot.
		[[nodiscard]] std::uint32_t last_self_teleport_tick() const noexcept
		{
			return last_self_teleport_tick_;
		}
		void set_last_self_teleport_tick(std::uint32_t tick) noexcept
		{
			last_self_teleport_tick_ = tick;
		}
		// Server-only transient (#535, like the teleport stamp above: no
		// dirty bit, not in EntitySnapshot): on a body whose ride ended with
		// its ghost dead while a player's seat drove the body, the ghost's
		// id, so that seat goes to the dead ghost at its next input tick and
		// the ordinary death hand-off gives the player the next hero. Every
		// end of a ride writes it (og::sim::end_ride: 0 unless the ghost is
		// dead and the body wore a seat's tag, which goes back to the ghost).
		// It is read only on an untagged body, by the seat whose tag the dead
		// ghost wears (og::sim::possession_seat_to_dead_rider, from the seat
		// redirect and for a seat parked by a dropped connection), and
		// cleared when that seat goes to the ghost. When the ghost dies
		// before its seat's input ever moved into the body (a script that
		// possesses and kills in one tick) the seat is still on the dead
		// ghost and hands off from there, and the id stays on the body until
		// the body's next ride ends and writes it again. That does no harm:
		// a seat sent to its own dead hero gets the hand-off that hero's
		// death gives it anyway, and a seat holds an untagged body at its
		// input only right after a ride ends (when the id is fresh) or when
		// the control policy refused a body supplied to it; every other claim
		// tags the body in the call that hands it to the seat. 0 = none.
		[[nodiscard]] std::uint32_t seat_dead_rider() const noexcept
		{
			return seat_dead_rider_;
		}
		void set_seat_dead_rider(std::uint32_t id) noexcept
		{
			seat_dead_rider_ = id;
		}

		// The leader and the owner this walker lost when one of the two took
		// an exit to another level of the mission (og::mission's move drops
		// every pointer between two levels): the id of that walker, 0 for
		// none. Server-only, never replicated, like seat_dead_rider above.
		[[nodiscard]] std::uint32_t remembered_leader_id() const noexcept
		{
			return remembered_leader_id_;
		}
		void set_remembered_leader_id(std::uint32_t id) noexcept
		{
			remembered_leader_id_ = id;
		}
		[[nodiscard]] std::uint32_t remembered_owner_id() const noexcept
		{
			return remembered_owner_id_;
		}
		void set_remembered_owner_id(std::uint32_t id) noexcept
		{
			remembered_owner_id_ = id;
		}
		// Whether this walker was on a FOLLOW order when the leader it
		// remembers left its level: og::mission::follow_memory gives it the
		// order again when it takes that leader up. Server-only, like the ids.
		[[nodiscard]] bool remembered_follow() const noexcept
		{
			return remembered_follow_;
		}
		void set_remembered_follow(bool following) noexcept
		{
			remembered_follow_ = following;
		}
		// The owner this walker remembers (above) while that owner lives in a
		// level of the mission and this walker owns nobody but itself: the
		// walker whose record its blows pay (walker::attack, design 6.4) and
		// whose values a thing it left standing reads (w:owner_elsewhere).
		// Null otherwise, and for a walker charmed_head names. A lone level
		// remembers nobody. Defined in walker_specials.cpp.
		[[nodiscard]] walker* owner_left_elsewhere() const;

		// The way out of this walker's level (og::mission, mission_routes.h):
		// chosen by the hand-out of a mission of several levels for a walker
		// with nobody to fight in its own level. Null unless it was chosen in
		// the level the walker stands in; a foe or a leader ends it.
		// Server-only, never replicated.
		[[nodiscard]] const og::mission::Way* way() const noexcept;
		void set_way(const og::mission::Way& way) noexcept { way_ = way; }
		void drop_way() noexcept { way_ = og::mission::Way{}; }
		// Does this walker's stair latch (exit_stair_latched_ below) still hold
		// the cell (cx, cy)? A way never starts on a stair it holds.
		[[nodiscard]] bool stair_latched_on(std::int32_t cx, std::int32_t cy) const noexcept
		{
			return exit_stair_latched_ && exit_stair_latch_cx_ == cx && exit_stair_latch_cy_ == cy;
		}
		// Arms the stair latch on the cell under this walker's centre (see
		// exit_stair_latched_ below): the arrival of a move by stair.
		void latch_stair_arrival();

		// Kill-attribution transients (server-only, like the teleport stamp
		// above: no dirty bit, not in EntitySnapshot). The combat path stamps
		// the OWNER-CHAIN-ROOT Living that last landed a positive-damage hit
		// on this walker, plus a team (kill_stamp_team: with Gameplay Fixes
		// AZ the colour the thing that struck fights for, stamped also with no
		// living behind it) and the world tick. on_entity_death
		// passes the killer to Lua only while the stamp is fresh
		// (og::sim::kKillAttributionTicks); non-combat deaths (drowning,
		// lifetime expiry, pit falls) never stamp, so they read as
		// environment deaths. The team is stamped separately so attribution
		// survives the killer dying first (mutual kills).
		[[nodiscard]] std::uint32_t last_attacker_id() const noexcept
		{
			return last_attacker_id_;
		}
		[[nodiscard]] std::int16_t last_attacker_team() const noexcept
		{
			return last_attacker_team_;
		}
		[[nodiscard]] std::uint32_t last_attacker_tick() const noexcept
		{
			return last_attacker_tick_;
		}
		void note_attacker(const walker* who, std::int16_t team, std::uint32_t tick) noexcept
		{
			// rule: A blow's kill-attribution stamp is the walker credited (the topmost LIVING on the
			//   attacker's owner chain, credit_head) and the team walker::kill_stamp_team names (the
			//   colour the hitter fights for with Gameplay Fixes AZ, the credited walker's classic). A blow
			//   with neither (classic: no living on the chain, an orphaned weapon whose thrower is
			//   gone, a scripted ball fx) writes nothing, so a death from it reads as an environment
			//   death; with Gameplay Fixes AZ a blow with no living on its chain stamps its colour
			//   and no walker (id 0). walker_combat.cpp passes credit_head() unchecked and relies on
			//   this guard; walker_specials.cpp (turn undead) checks credit itself on the
			//   partial-damage arm but not on the lethal arm.
			// tests: SemWalker1.a_hit_is_credited_to_the_living_at_the_top_of_the_owner_chain
			// tests: SemWalker3.a_blow_with_no_living_on_its_chain_credits_no_walker_and_with_the_setting_on_its_colour
			if (who == nullptr && team < 0)
				return;
			last_attacker_id_ = who != nullptr ? who->entity_id() : 0u;
			last_attacker_team_ = team;
			last_attacker_tick_ = tick;
		}
		// The walker a hit or a kill is credited to (#411): the topmost
		// LIVING on this walker's owner chain (a tent's troop is its own
		// credit: a generator is not a body), climbed by walker::climb with
		// chain_next (fix AP: through a dead owner, stopping at a charmed
		// head; #503: an owner loop is cut where it closes); nullptr when no
		// living is on the chain. The kill stamp and on_kill read it; score
		// and experience keep the chain's root.
		walker* credit_head();
		// Gameplay Fixes AZ (#502): the team a blow's kill stamp records (the
		// team a mode's kill ledger pays): with the setting on the colour this
		// hitter fights for (fights_for_team), also when no living is on its
		// chain; classic, the colour of `credit`, -1 with none. Defined in
		// walker_specials.cpp.
		std::int16_t kill_stamp_team(const walker* credit) const;

		// TODO: Move this to screen class so it doesn't get overlapped by other walkers drawing
		class DamageNumber
		{
        public:
            float x, y;
            float t;
            float value;
            std::uint32_t created_tick = 0u; // Simulation tick when this number was spawned.

            unsigned char color;

	            DamageNumber(float x_,
                         float y_,
                         float value_,
                         unsigned char color_,
                         std::uint32_t created_tick_ = 0u);
		};

		// mark_player_controls: when true, same-team OTHER player-controlled
		// characters get a team-color outline (a "this is a human-controlled
		// peer" marker). Only meaningful in genuine networked play; local
		// split-screen passes false so co-players aren't outlined (each already
		// has their own pane) — see walker_draw.cpp.
		void compute_outline(const walker* viewer_control,
		                     bool mark_player_controls = false);
		float get_current_angle();
        void do_heal_effects(walker* healer, walker* target, short amount);
        void do_hit_effects(walker* attacker, walker* target, short tempdamage);
        void do_combat_damage(walker* attacker, walker* target, short tempdamage);

		// Public data members (fields NOT in SimEntity base)
		guy  *myguy;                   // Non-owning view of character data; ownership, when present, lives in owned_myguy_
		const signed char * const * ani;
		// Number of (facing x ani_type) entries in `ani` for this family's table.
		// Animation tables vary in length per family; this bounds index math in
		// animate() so a snapshot/save-controlled ani_type/curdir cannot read past
		// the end of a short table. Set by loader::set_walker; 0 until then.
		int ani_count = 0;
		std::vector<PathState> path_to_foe;  // Result from pathfinding
		std::list<DamageNumber> damage_numbers;

	protected:
		void configure_weapon_profile_base(walker* weapon, float heading_x,
		                                   float heading_y);
		void finalize_weapon_profile(walker* weapon, float heading_x,
		                             float heading_y);
		[[nodiscard]] bool query_prospective_weapon_reach(
			short xdelta, short ydelta, std::int32_t& reach);
		bool act_generate();
		bool act_fire();
		bool act_guard();
		virtual bool act_random();
		std::int32_t regen_delay_ = 0;       // Delay after being hit
		walker * myself_ = nullptr;
		std::unique_ptr<statistics> stats_;
		std::unique_ptr<guy> owned_myguy_;
		std::unique_ptr<og::gameplay::IRenderComponent> render_;  // Optional render component (null for headless)

	private:
		// The detached weapon fire_pad_answer asks with: `probe` (a walker built
		// with WeaponProfileProbeTag) configured as weapon_family (-1: the
		// current weapon), owned by this walker, on its team, standing
		// on fire()'s pad (px, py). False for "no probe": a non-living, or a
		// weapon the loader cannot make.
		bool pad_probe(walker& probe, std::int32_t weapon_family, short& px, short& py);
		float lastx_ = 0.0f;
		float lasty_ = 0.0f;
		float vz_ = 0.0f;
		float stepsize_ = 0.0f;
		float normal_stepsize_ = 0.0f;
		signed char curdir_ = 0;
		char enddir_ = 0;
		float damage_ = 0.0f;
		float fire_frequency_ = 0.0f;
		float busy_ = 0.0f;
		unsigned short current_weapon_ = 0;
		unsigned short default_weapon_ = 0;
		float attack_lunge_ = 0.0f;
		float attack_lunge_angle_ = 0.0f;
		float hit_recoil_ = 0.0f;
		float hit_recoil_angle_ = 0.0f;
		float last_hitpoints_ = 0.0f;
		char action_ = 0;
		char act_type_ = 0;
		char old_act_type_ = 0;
		char ani_type_ = 0;
		signed char cycle_ = 0;
		unsigned char drawcycle_ = 0;
		char current_special_ = 0;
		char ignore_ = 0;
		bool in_act_ = false;
		short shifter_down_ = 0;
		short yo_delay_ = 0;
		short skip_exit_ = 0;
		unsigned char outline_ = 0;
		bool hurt_flash_ = false;
		std::int32_t lifetime_ = 0;
		float speed_bonus_ = 0.0f;
		std::int32_t speed_bonus_left_ = 0;
		short charm_left_ = 0;
		short weapons_left_ = 0;
		std::uint32_t keys_ = 0;
		short view_all_ = 0;
		std::int32_t lineofsight_ = 0;
		int path_check_counter_ = 0;
		std::uint32_t foe_id_ = 0;
		std::uint32_t leader_id_ = 0;
		std::uint32_t owner_id_ = 0;
		std::uint32_t collide_ob_id_ = 0;
		std::int16_t spawn_x_ = -1;
		std::int16_t spawn_y_ = -1;
		std::uint8_t spawn_level_ = 0;
		std::uint8_t kit_state_ = 0;
		std::uint32_t possess_link_ = 0;
		std::int16_t possess_ticks_ = 0;
		std::int32_t special_rest_left_ = 0;
		std::int32_t special_rest_slot_ = 0;
		std::uint32_t last_self_teleport_tick_ = 0;
		// #535 (see seat_dead_rider above): server-only, never replicated.
		std::uint32_t seat_dead_rider_ = 0;
		// See remembered_leader_id above: server-only, never replicated.
		std::uint32_t remembered_leader_id_ = 0;
		std::uint32_t remembered_owner_id_ = 0;
		bool remembered_follow_ = false;
		// See way above: server-only, never replicated.
		og::mission::Way way_;
		// Kill-attribution stamp (see the accessors above): server-only,
		// never replicated.
		std::uint32_t last_attacker_id_ = 0;
		std::int16_t last_attacker_team_ = -1;
		std::uint32_t last_attacker_tick_ = 0;
		// Server-only transient (not replicated, like path_to_foe): ticks until
		// the next exit tile may move this walker, throttling fall and refusal
		// re-probes (og::mission, take_exit_tile). Always 0 in a level with no
		// stack link, so parity-neutral.
		int exit_cooldown_ = 0;
		// Stair re-trigger LATCH (B1). Ships with the same non-replicated
		// server-transient precedent as exit_cooldown_/path_to_foe (and the
		// ani_count rule): snapshots never carry it, so a mirror/late joiner
		// re-arms cleared — worst case the walker can take the stair again one
		// deliberate step early, never a wedge. Armed with the ARRIVAL centre
		// cell on every move by stair; while the walker's centre stays in
		// that cell, stair tiles do not trigger (the paired stair you arrive on
		// used to bounce you straight back once exit_cooldown_ expired — even
		// standing still). Cleared on the first exit-probe tick (cooldown
		// expired) that finds the centre outside the cell — the same centre-cell
		// criterion the trigger itself uses, with the cooldown adding a few
		// ticks of hysteresis against cell-boundary jitter. Never armed in a
		// level with no stack link, so parity-neutral.
		// (latch_stair_arrival, public above, arms it.)
		bool exit_stair_latched_ = false;
		std::int32_t exit_stair_latch_cx_ = -1;
		std::int32_t exit_stair_latch_cy_ = -1;
		// Exit-pad re-trigger LATCH (#160). Same non-replicated
		// server-transient contract as exit_stair_latched_ above (no dirty bit,
		// absent from EntitySnapshot/saves/wire): a mirror or late joiner
		// re-arms cleared — worst case one extra exit prompt after a resync,
		// never a wedge. Exit pads are eaten from ob_pass_check on EVERY
		// movement probe, so held-direction walking on the pad used to re-run
		// the exit prompt / "Foes remain!" toast each time the skip_exit
		// cooldown expired (~10 ticks), and in MP each re-prompt froze the
		// sim for everyone. Armed with the PAD's bbox on the first eaten
		// contact; while this walker's own bbox still overlaps the stored
		// rect, exit-pad eats are skipped entirely (rect-based: one exit per
		// spot by construction; declining the prompt leaves you latched).
		// Cleared by update_exit_latch() (living::act, every tick) once the
		// walker has fully left the rect — stepping back on is a deliberate
		// act and prompts again. skip_exit stays untouched as a secondary
		// bound (teleporter/door toasts, and the game_server skip_exit==10
		// prompt-routing sniff).
		bool exit_latched_ = false;
		std::int16_t exit_latch_x_ = 0;
		std::int16_t exit_latch_y_ = 0;
		std::int16_t exit_latch_w_ = 0;
		std::int16_t exit_latch_h_ = 0;
		// Fall-damage accumulator: levels fallen in one uninterrupted air
		// cascade, resolved ONCE at settle by resolve_fall_landing(). Same
		// non-replicated server-transient acceptance as exit_cooldown_ /
		// exit_stair_latched_: snapshots never carry it, so a mirror or late
		// joiner mid-cascade resolves a shorter fall; hp self-corrects on the
		// next snapshot — no wire bump. Always 0 in a level with no stack link
		// (take_exit_tile returns at once), so parity-neutral.
		int fall_stories_ = 0;
		void resolve_fall_landing();
		// Per-placed-NPC scenario extras (see the public accessors above).
		// Defaults reproduce legacy behavior exactly; every consumer branch is
		// gated on a non-default value, keeping parity goldens byte-identical.
		bool specials_disabled_ = false;
		std::uint16_t spawn_delay_ = 0;
		bool save_all_protected_ = false;
		bool guard_hold_post_ = false;
		bool summoned_ = false;
		bool dormant_ = false;
		walker* foe_ = nullptr;
		walker* leader_ = nullptr;
		walker* owner_ = nullptr;
		walker* collide_ob_ = nullptr;
};

#undef OG_WALKER_DIRTY_FIELD

// Returns the best display name for an entity: myguy name if available,
// then stats name, then the provided fallback.
std::string_view entity_display_name(const walker* w, std::string_view fallback = "");
