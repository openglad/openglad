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

// Definition of OBMAP class

#include <cstddef>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <list>

class walker;
class GameWorld;

class obmap
{
	public:
		obmap();
		~obmap();
		// cell_index_ holds pointers into pos_to_walker nodes; a copied obmap
		// would alias the source's piles.
		obmap(const obmap&) = delete;
		obmap& operator=(const obmap&) = delete;
		// The pile half of query_passable. quiet = true asks the same question
		// without changing anything: no draw (an enemy weapon in flight is
		// passed, where the loud probe passes it 6 times in 10), no treasure
		// eaten or exit latched (a treasure never blocks), no door opened and
		// no "Key N needed!" notice (the loud answer is kept: a door blocks
		// this round), and no collide() or collide_ob change. Loud by default.
		// weapons_block (with quiet): the weapon-vs-weapon miss is taken as
		// lost, so an enemy weapon in flight, door or grown tree on the box
		// blocks, as the loud probe's lost roll blocks (a bot gate's strict
		// pad question, Gameplay Fixes AV). Still no draw; loud ignores it.
		// The doors-only question of og::reach (GameWorld::door_bars_at): the box of `ob` at
		// (x, y) is asked through this loop's own skips (self, stale, dead, friendly) and its box
		// test, and only a door that bars `ob` (og::reach::door_bars) and is not its own foe
		// answers "blocked"; every other body is passed. Nothing is eaten, opened, collided or
		// drawn. Asked with quiet and weapons_block.
		struct DoorsOnly
		{
			int floor = 0;  // floor shim: delete with its last caller
		};
		short query_list(walker  *ob, short x, short y, bool quiet = false, bool weapons_block = false,
		                 const DoorsOnly* doors_only = nullptr);
		// The floor a body of floor `floor` is filed under: 0 to 120, a floor outside filed as floor
		// 0 or floor 120. The one rule for a walker's own registration, a pile lookup by floor, the
		// doors-only question and og::reach's maps, which close a door's cells on this floor.
		static int filed_floor(int floor);
		// How many times a door's body was filed in, moved in or taken out of this map (and once
		// more when an external clear dropped the doors it filed): og::reach's maps compare it at
		// every question, so a map built before such a change is not read after it.
		std::uint64_t door_writes();
		// Does this map file any door (walker::is_door)? A box question about doors asks nothing
		// more when it does not.
		bool files_a_door();
		// Takes `ob` out of every pile walker_to_pos files it under and out of
		// walker_to_pos: 1. A walker walker_to_pos does not know is a miss: 0,
		// and nothing changes (#504). `ob` is only a key and is never read, so a
		// freed pointer is safe. In play the piles and walker_to_pos agree; a
		// pile entry filed by hand (tests) stays until the level is torn down,
		// unless the world no longer holds its walker: then a foe search forgets
		// it (forget_untracked forgets only such entries).
		short remove(walker  *ob);  // This goes in walker's destructor
		short add(walker  *ob, short x, short y);  // This goes in walker's constructor
		short move(walker  *ob, short x, short y);  // This goes in walker's setxy
		std::list<walker*>& obmap_get_list(short x, short y, int floor = 0); //Returns the list at x,y for fnf
		// The pile at (x, y) on `floor`, or nullptr when no walker is filed
		// there: a read that makes no node (#417). Since #427 every game read
		// goes through it, GameWorld::find_near_foe's included; obmap_get_list,
		// which makes the node it answers, stays for the tests that read piles.
		const std::list<walker*>* find_list(short x, short y, int floor = 0);
		// #427: forget every walker in the pile at (x, y) on `floor` that
		// `world` no longer holds: out of every pile walker_to_pos files it
		// under and out of walker_to_pos (remove()), or, when
		// walker_to_pos does not know it, out of this pile alone; the pile,
		// left empty, goes with its index entry. A forgotten pointer is never
		// dereferenced (it may be freed).
		void forget_untracked(short x, short y, int floor, const GameWorld& world);
		short obmapres;
		size_t size() const;

		std::map<std::pair<short, short>, std::list<walker*> > pos_to_walker;
		std::unordered_map<walker*, std::list<std::pair<short, short> > > walker_to_pos;

		static short hash(short y);
		static short unhash(short y);

	private:
		// O(1) shadow index over pos_to_walker, keyed by packed (numx, numy).
		// std::map nodes are pointer-stable, so an entry stays valid until its
		// node is erased; every erase inside obmap.cpp forgets its key, and a
		// wholesale external pos_to_walker.clear() (level teardown) is caught
		// by sync_cell_index() before any cached pointer is dereferenced.
		// External code may insert piles into pos_to_walker directly (tests
		// do; the index tolerates unknown keys) but must never erase
		// individual piles behind obmap's back.
		std::unordered_map<std::uint32_t, std::list<walker*>*> cell_index_;
		void sync_cell_index();
		// The doors filed here (a door is walker::is_door): add() files one, remove() takes one
		// out by its pointer alone (a caller may hold a freed pointer, which is never read), so
		// that remove() knows a door left without reading the walker. Each change bumps
		// door_writes_.
		std::unordered_set<const walker*> filed_doors_;
		std::uint64_t door_writes_ = 0;
};

// The obmap's box test (obmap.cpp): two boxes meet when they overlap by more
// than the one-pixel shrink the passability probe applies.
short collide(short x, short y, short xsize, short ysize, short x2, short y2, short xsize2, short ysize2);

namespace og::sim {
// Does `mover`'s box, moved by (dx, dy) from where it stands NOW, meet
// `body`'s box, by the obmap's own collide() rule? The three boxes
// living::walk probes are tried (the exact step, its ceil and its floor),
// narrowed to short as obmap::query_list narrows them, so the box tested is
// the box the probe tested, by collide() alone (the probe's z skip and its
// separating-move pass are not asked: a body touching the mover may still
// be shoved). Pure integer arithmetic: no draw, nothing
// written. Gameplay Fixes X and Z: a walk shoves and a rush strikes only a
// body the step itself ran into, never the stale collide_ob a teleporter, a
// grid-stopped step or a side probe left behind.
bool step_meets(const walker& mover, float dx, float dy, const walker& body);
}
