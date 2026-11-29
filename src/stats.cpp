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
//
// Stats.cpp
//

#include "graph.h"
#include "stats.h"      // for bit flags, etc.
#include "bot_gates.h"
#include <math.h>

#define CHECK_STEP_SIZE 1 // (controller->stepsize) // was 1

// COMMAND declarations defined at bottom

statistics::statistics(walker  * someguy)
{
	short i;

	if (someguy)
		controller = someguy;
	else
	{
		controller = NULL;
		Log("made a stats with no controller!\n");
	}
	hitpoints = max_hitpoints = 10;
	magicpoints = max_magicpoints = 50;
	level = 1;
	armor = 0; // no default armor
	max_heal_delay = current_heal_delay = 1000;  // default of 50 cycles / hitpoint
	max_magic_delay = current_magic_delay = 1000;
	magic_per_round = 0; //default to not regenerating magic
	heal_per_round = 0; //default to not regenerating hitpoints

	bit_flags = 0;           // clear all the bit flags
	frozen_delay = 0;     // start out able to move :)
	for (i=0; i < 5; i++)
		special_cost[i] = 0; // low default special ability cost in magicpoints
	weapon_cost = 0;

	delete_me = 0;

	// AI finding routine values ..
	last_distance = current_distance = 15000;

    if(controller != NULL)
    {
        old_order = controller->order;
        old_family= controller->family;
    }
    else
    {
        old_order = ORDER_LIVING;
        old_family = FAMILY_SOLDIER;
    }

	name[0] = 0; // set to null string
}

statistics::~statistics()
{
	controller = NULL;
	delete_me = 1;
}

void statistics::clear_command()
{
	commands.clear();
	// Make sure our weapon type is restored to normal ..
	controller->current_weapon = controller->default_weapon;
	controller->leader = NULL;
}

void statistics::clear_command_for_control_switch()
{
	// Keep the leading run of externally forced walk commands (fright,
	// knockback, flee); erase everything queued behind it.
	auto keep_end = commands.begin();
	while (keep_end != commands.end() && keep_end->forced
	       && keep_end->commandtype == COMMAND_WALK)
		++keep_end;
	commands.erase(keep_end, commands.end());
	// Make sure our weapon type is restored to normal ..
	controller->current_weapon = controller->default_weapon;
	controller->leader = NULL;
}

void statistics::add_command(short whatcommand, short iterations,
                             short info1, short info2)
{

	if (whatcommand == COMMAND_DIE)
	{
		delete_me = 1;
		return;
	}

	if (whatcommand == COMMAND_FOLLOW)
	{
		Log("following\n");
	}

	// Add command to end of list
	commands.emplace_back();

	if (whatcommand == COMMAND_WALK)
	{
		if (info1 > 1)
			info1 = 1;
		if (info1 < -1)
			info1 = -1;
		if (info2 > 1)
			info2 = 1;
		if (info2 < -1)
			info2 = -1;
		if (!info1 && !info2)
			info1 = info2 = 1;
	}
	commands.back().com1 = info1;
	commands.back().com2 = info2;
	commands.back().commandtype = whatcommand;
	commands.back().commandcount = iterations;
}

void statistics::force_command(short whatcommand, short iterations,
                               short info1, short info2)
{
	commands.emplace_front();

	if (whatcommand == COMMAND_WALK)
	{
		if (info1 > 1)
			info1 = 1;
		if (info1 < -1)
			info1 = -1;
		if (info2 > 1)
			info2 = 1;
		if (info2 < -1)
			info2 = -1;
		if (!info1 && !info2)
			info1 = info2 = 1;
	}
	commands.front().com1 = info1;
	commands.front().com2 = info2;
	commands.front().commandtype = whatcommand;
	commands.front().commandcount = iterations;
	commands.front().forced = true;
}

bool statistics::has_commands()
{
	return !commands.empty();
}


// try_command will only set a command if there is
// none in the queue

short statistics::try_command(short whatcommand, short iterations)
{
	if (whatcommand == COMMAND_RANDOM_WALK)
		return try_command(COMMAND_WALK, iterations, (short) (random(3)-1), (short) (random(3)-1));
	else
		return try_command(whatcommand, iterations, 0, 0);
}

short statistics::try_command(short whatcommand, short iterations,
                              short info1, short info2)
{
	add_command(whatcommand, iterations, info1, info2);
	return 0;
}

void statistics::set_command(short whatcommand, short iterations)
{
	if (whatcommand == COMMAND_RANDOM_WALK)
		set_command(COMMAND_WALK, iterations, (short) (random(3)-1), (short) (random(3)-1));
	else
		set_command(whatcommand, iterations, 0, 0);
}

void statistics::set_command(short whatcommand, short iterations,
                             short info1, short info2)
{
	if (whatcommand == COMMAND_DIE)
		Log("BLLLLLLLLLLLLLAAAAAAAAAAHHHHHHH!\n");

	force_command(whatcommand, iterations, info1, info2);

}

// Maps a facing direction to a unit step delta (the same table right_walk
// builds inline with its turn switches). COMMAND_ATTACK's coincident-foe
// clinch breaker uses it (port of the current game's facing_step_delta,
// c409e7c8).
static void facing_step_delta(char dir, short& xdelta, short& ydelta)
{
	switch (dir)
	{
		case FACE_UP:
			xdelta = 0;
			ydelta = -1;
			break;
		case FACE_UP_RIGHT:
			xdelta = 1;
			ydelta = -1;
			break;
		case FACE_RIGHT:
			xdelta = 1;
			ydelta = 0;
			break;
		case FACE_DOWN_RIGHT:
			xdelta = 1;
			ydelta = 1;
			break;
		case FACE_DOWN:
			xdelta = 0;
			ydelta = 1;
			break;
		case FACE_DOWN_LEFT:
			xdelta = -1;
			ydelta = 1;
			break;
		case FACE_LEFT:
			xdelta = -1;
			ydelta = 0;
			break;
		case FACE_UP_LEFT:
			xdelta = -1;
			ydelta = -1;
			break;
		default:
			xdelta = 0;
			ydelta = 0;
			break;
	}
}

// Do the current command
short statistics::do_command()
{
	command *here;
	short commandtype, com1, com2;
	short i;
	
	walker * target;
	short deltax, deltay;
	Sint32 distance;

	short newx = 0;
	short newy = 0;
#ifdef PROFILING

	profiler docommprofiler("stats::do_command");
#endif

	if (!controller) // allow dead controllers for now
	{
		Log("STATS:DO_COM: No controller!\n");
		wait_for_key(KEYSTATE_z);
		return 0;
	}

	// Get next command;
	if (commands.empty())
        return 0;
    
	commandtype = commands.front().commandtype;
	com1 = commands.front().com1;
	com2 = commands.front().com2;
    
    short result = 1;

	switch (commandtype)
	{
		case COMMAND_WALK:
			controller->walkstep(com1, com2);
			break;
		case COMMAND_FIRE:
			if (!(controller->query_order() == ORDER_LIVING))
			{
				Log("commanding a non-living to fire?");
				break;
			}
			if (!controller->fire_check(com1,com2))
			{
				commands.front().commandcount = 0;
				result = 0;
				break;
			}
			controller->init_fire(com1, com2);
			break;
		case COMMAND_DIE:  // debugging, not currently used
			if (!controller->dead)
				Log("Trying to make a living ob die!\n");
			if (commands.front().commandcount < 2)  // then delete us ..
				delete_me = 1;
			break;
		case COMMAND_FOLLOW:   // follow the leader
			if (controller->foe) // if we have foe, don't follow this round
			{
				commands.front().commandcount = 0;
				controller->leader = NULL;
				result = 0;
				break;
			}
			if (!controller->leader)
			{
				if (myscreen->numviews == 1)
					controller->leader = myscreen->viewob[0]->control;
				else
				{
					if (myscreen->viewob[0]->control->yo_delay)
						controller->leader = myscreen->viewob[0]->control;
					else if (myscreen->viewob[1]->control->yo_delay)
						controller->leader = myscreen->viewob[1]->control;
					else
					{
						commands.front().commandcount = 0;
						controller->leader = NULL;
						result = 0;
						break;
					}
				}
			}
			
			// Do we have a leader now?
			if(controller->leader)
			{
				distance = controller->distance_to_ob(controller->leader);
				if (distance < 60)
				{
					controller->leader = NULL;
					result = 1;  // don't get too close
					break;
				}
				newx = (short) (controller->leader->xpos - controller->xpos); // total horizontal distance..
				newy = (short) (controller->leader->ypos - controller->ypos);
				if (abs(newx) > abs(3*newy))
					newy = 0;
				if (abs(newy) > abs(3*newx))
					newx = 0;
				if (newx)                      // If it's not 0, then get
					newx = (short) (newx / abs(newx));     // the normal of it..
				if (newy)
					newy = (short) (newy / abs(newy));
			}  // end of if we had a foe ..
			
			controller->walkstep(newx, newy);
			if (commands.front().commandcount < 2)
            {
				controller->leader = NULL;
            }
			break;
		case COMMAND_QUICK_FIRE:
			controller->walkstep(com1, com2);
			controller->fire();
			break;
		case COMMAND_MULTIDO: // Lets you do <com1> commands in one round
			for(i=0;i<com1; i++)
				do_command();
			break;
		case COMMAND_RUSH:    // Fighter's special
			if (controller->query_order() == ORDER_LIVING)
			{
				controller->walkstep(com1, com2);
				controller->walkstep(com1, com2);
				controller->walkstep(com1, com2);
				// port of the current game's 8e644cfb (Gameplay Fixes Z): the rush
				// strikes the body its last step ran into: not an ally (attack
				// refuses one, but only after its damage draw, and the queue theft
				// and the forced walk below hit an ally all the same), and not a
				// body collide_ob still names from an earlier step this act (a
				// wall stopped the rush; fix X). Off, the classic strike stands.
				if (controller->collide_ob // We hit someone
				        && (!myscreen->gameplay_fixes
				            || (!controller->is_friendly(controller->collide_ob)
				                && step_meets(controller, com1 * controller->stepsize,
				                              com2 * controller->stepsize, controller->collide_ob))))
				{
					target = controller->collide_ob;
					controller->attack(target);
					// port of the current game's 77d0afaa (Gameplay Fixes AO): a body
					// that is already dead (a door this rush's own step opened) keeps its
					// orders and is not walked; attack still draws its damage roll.
					if (!myscreen->gameplay_fixes || !target->dead)
					{
						target->stats->clear_command();
						// A violent shove... we can't call shove since we
						//  made shove unable to shove enemies.
						target->stats->force_command(COMMAND_WALK,
						                             4,com1,com2 );
					}
				}
			}
			break;
		case COMMAND_SET_WEAPON: // set weapon to specified type
			controller->current_weapon = com1;
			break;
		case COMMAND_RESET_WEAPON: // reset weapon to default type
			controller->current_weapon = controller->default_weapon;
			break;
		case COMMAND_SEARCH: // use right-hand rule to find foe
			// Gameplay Fixes BJ (port of the current game's f97bc3ec7): the
			// round asks keeps_foe first (search_round)
			if (controller->foe && !controller->foe->dead)
				search_round();
			else // stop trying to walk to this foe
            {
				commands.front().commandcount = 0;
            }
			break;
		case COMMAND_RIGHT_WALK: // right-hand-walk ONLY
			if (controller->foe)
			{
				distance = controller->distance_to_ob(controller->foe);
				if (distance > 120 && distance < 240)
					right_walk();
				else
					if (!direct_walk())
						right_walk();
			}
			break;
		case COMMAND_ATTACK: // attack a nearby, set foe
			// Gameplay Fixes BJ (port of the current game's f97bc3ec7): the
			// order also ends when its bot lets go a foe only a locked door
			// keeps it from (keeps_foe, which cleared the orders: end_order)
			if (!controller->foe || controller->foe->dead || keeps_foe() == FoeKeep::LetGo)
			{
				end_order();
				result = 1;
				break;
			}
			// Try to walk toward foe, and/or attack ..
			deltax = (short) (controller->foe->xpos - controller->xpos);
			deltay = (short) (controller->foe->ypos - controller->ypos);
			if (abs(deltax) > abs(3*deltay))
				deltay = 0;
			if (abs(deltay) > abs(3*deltax))
				deltax = 0;
			if (deltax)
				deltax /= abs(deltax);
			if (deltay)
				deltay /= abs(deltay);
			{
				walker::FireCheckDenial denial = walker::FireCheckDenial::None;
				if (!controller->fire_check(deltax,deltay,&denial))
				{
					// Guard-standoff melee deadlock fix (2026-07-07; port of
					// the current game's c409e7c8): when the shot at an
					// IN-REACH foe is denied only by our orientation, turn
					// to face the foe and swing next tick. Two denials mean
					// exactly that:
					//  - Facing: a thrown-weapon family pointed off the foe;
					//  - NoRanged: a melee-only family (orc, ghost, slime) at
					//    bump range — its hit lands through fire()'s blocked
					//    weapon-spawn cell, which also requires facing.
					// The classic fallback walked instead; with the foe's own
					// body blocking that step, walkstep's blocked-NPC branch
					// set curdir PERPENDICULAR (the wall-slide), the orbit
					// re-collapsed the approach delta every tick, and two
					// adjacent fighters could face-dance forever without one
					// landed swing. OutOfRange/WallBlocked keep the classic
					// walk-toward-the-foe response (they need repositioning),
					// as does NoMagic (regen while closing).
					if (deltax == 0 && deltay == 0)
					{
						// Exactly coincident with the foe (a transient
						// pass-through left us inside its body). The classic
						// walkstep(0,0) is a no-op, freezing the clinch
						// forever; and no swing can land — a weapon always
						// spawns just OUTSIDE the merged box. Step along our
						// facing instead: any direction separates (see the
						// interpenetration escape rule in obmap.cpp), and
						// curdir keeps the choice deterministic. No RNG.
						short stepx = 0, stepy = 0;
						facing_step_delta((char) controller->curdir,
						                  stepx, stepy);
						attack_step(stepx, stepy);  // Gameplay Fixes BJ: no step for a foe kept only by the shot
					}
					else if (denial == walker::FireCheckDenial::Facing ||
					         denial == walker::FireCheckDenial::NoRanged)
						// Note for NoRanged (melee-only) families: classic, this
						// arm only FACES a foe inside the weapon's reach. Their
						// swings are bumps: a step of their own that runs into a
						// body (living::walk's probe); with Gameplay Fixes on, the
						// right-hand walk's probe that finds their own foe
						// (statistics::path_probe; off, every loud probe bumps)
						// and walk_to_foe's near branch when a foe's body stands
						// on their weapon's pad (Gameplay Fixes BB; off, that
						// branch's init_fire() only turns the bot back: measured
						// 2026-11-01, walker::turn moves a notch even when the
						// bot already faces the foe). Wiring init_fire()
						// here as well was tried and rejected: it roughly
						// doubles melee swing rate over classic and swung
						// campaign balance hard. Gameplay Fixes BC (#447) does
						// it behind the setting: a swing at a body on the pad,
						// else a step (port of the current game's 618370c5d,
						// the ATTACK order). Off, nothing changed.
					{
						// A bot refused for its facing does not face its foe, so "already
						// faced" is true here only for a melee-only bot in reach of its foe.
						bool fights = myscreen->gameplay_fixes
						        && controller->curdir == controller->facing(deltax, deltay);
						controller->face_delta(deltax, deltay);
						if (fights)
						{
							// one rule with the near branch's swing (foe_on_pad() there
							// too): a foe's body on the pad, and no door (Gameplay Fixes BM)
							if (controller->foe_on_pad())
								controller->init_fire();
							else
								controller->walkstep(deltax, deltay);
						}
					}
					else
						attack_step(deltax, deltay);  // Gameplay Fixes BJ: no step for a foe kept only by the shot
				}
				else // (controller->fire_check(deltax, deltay))
				{
					force_command(COMMAND_FIRE,(short) random(5),deltax,deltay);
					controller->init_fire(deltax,deltay);
				}
			}
			break;
		case COMMAND_UNCHARM:
			/*
			  if (commandcount > 1)
			  {
			    add_command(COMMAND_UNCHARM, commandcount-1, 0, 0);
			    commandcount = 1;
			  }
			  else if (controller->real_team_num != 255)
			  {
			    controller->team_num = controller->real_team_num;
			    controller->real_team_num = 255;
			  }
			*/
			break;  // end of uncharm case
		default:
			break;
	}
	
	// NOTE: The first command might be a different command than it was before the switch statement.
	// That would make this code decrement the wrong command.
	if(!commands.empty())
	{
        commands.front().commandcount--;       // reduce # of times left
        
        if(commands.front().commandcount < 1) // Last iteration!
        {
            commands.front().commandcount = 0;
            
			commands.pop_front();
        }
	}
	
	return result;
}

// Determines what to do when we're hit by 'who'
// 'controller' is our parent walker object
void statistics::hit_response(walker  *who)
{
	Sint32 distance, i;
	short myfamily;
	Sint32 deltax, deltay;
	walker *foe; // who is attacking us?
	Sint32 possible_specials[NUM_SPECIALS];
	float threshold; // for hitpoint 'running away'
	short howmany;

	if (!who || !controller)
		return;
	if (who->dead || controller->dead)
		return;

	if (controller->query_act_type() == ACT_CONTROL)
		return;

	if (controller->query_order() != ORDER_LIVING)
		return;

	// Set quick-reference values ..
	myfamily = controller->query_family();
	if (who->query_order() == ORDER_WEAPON && who->owner)
		foe = who->owner;
	else
		foe = who;

	// Determine which specials we can do (by level and sp) ..
	for (i=0; i < NUM_SPECIALS; i++) // first initialize to CAN'T
		possible_specials[i] = 0;
	for (i=0; i <= (level+2)/3; i++) // for all our 'possibles' by level
		if ( (i < NUM_SPECIALS) &&
		        (magicpoints >= special_cost[i]) )
			possible_specials[i] = 1;    // then we can do it.

	switch (myfamily)
	{
		case FAMILY_MAGE:
			if (controller->myguy) // are we a player's character?
				threshold = (3 * max_hitpoints)/5; // then flee at 60%
			else                   // we're an enemy, so be braver :>
				threshold = (3 * max_hitpoints)/8; // flee at 3/8
			if ( (hitpoints < threshold) && possible_specials[1] )
			{
				// Clear old command ..
				// clear_command();
				// teleport
				controller->current_special = 1; // teleport to safety
				controller->shifter_down = 0;    // TELEPORT, not other
				controller->busy = 0; // force-allow us to special
				controller->special();
			}
			else
			{
				if (controller->foe != foe) // we're hit by a new enemy
				{
					controller->foe = foe;
					foe->foe = controller;
					last_distance = current_distance = 15000;
				}
			}
			break;
		case FAMILY_ARCHMAGE:
			controller->busy = 0; // yes, this is a cheat..
			if (controller->myguy) // are we a player's character?
				threshold = (3 * max_hitpoints)/5; // then flee at 60%
			else                   // we're an enemy, so be braver :>
				threshold = (3 * max_hitpoints)/8; // flee at 3/8
			if ( (hitpoints < threshold) && possible_specials[1] && random(3) )
			{
				// teleport
				controller->current_special = 1; // teleport to safety
				controller->shifter_down = 0;
				controller->busy = 0; // force-allow us to special
				controller->special();
			}
			else  // find out how many foes are around us, etc...
			{
				if (controller->foe != foe) // we're hit by a new enemy
				{
					controller->foe = foe;
					foe->foe = controller;
					last_distance = current_distance = 15000;
				}
				if (myscreen->gameplay_fixes && controller->user == -1 &&
				        controller->query_act_type() != ACT_CONTROL)
				{
					// port of the current game's a5ee6f18: a struck bot answers with
					// HEARTBURST or CHAIN LIGHTNING by the slot-2 gate, once; SUMMON
					// IMAGE only by its own gate on an act tick; never a second cast
					// on a stale slot. The coin is the classic slot-2 coin, drawn
					// here as the classic order drew it. A player keeps the order
					// below.
					if (possible_specials[2])
					{
						controller->shifter_down = random(2);
						controller->current_special = 2;
						if (bg_archmage_burst_or_chain(controller))
							controller->special();
					}
					break;
				}
				myscreen->find_foes_in_range(myscreen->level_data.oblist,
				                                       200, &howmany, controller);
                
				if (howmany) // foes within range?
				{
					if (possible_specials[3]) // can we summon illusion?
					{
						controller->current_special = 3;
						if (controller->special())
							return;
					} // end of do 3rd special
					if (possible_specials[2]) // heartburst, chain lightning, etc.
					{
						//if (howmany < 3) // 2 or fewer enemies, so lightning..
						if (random(2)) // 50/50 now
						{
							controller->shifter_down = 1; // lightning
							controller->current_special = 2;
							if (controller->special())
							{
								controller->shifter_down = 0;
								if (magicpoints >= special_cost[1])  // then leave! :)
								{
									controller->busy = 0;
									controller->special();
								}
								return;
							}
						} // end of lightning
						controller->shifter_down = 0;
						controller->current_special = 2;
						if (controller->special())
						{
							if (magicpoints >= special_cost[1])  // then leave! :)
							{
								controller->busy = 0;
								controller->special();
							}
							return;
						}
					} // end of burst or lightning
				} // end of some foes in range for special attack
			}
			break;
		case FAMILY_ARCHER: // stay at range ..
			{
				if (!controller->foe || controller->foe != foe)
				{
					controller->foe = foe;
					clear_command();
					last_distance = current_distance = 15000;
				}
				distance = controller->distance_to_ob(foe);
				if (distance < 64) // too close!
				{
					deltax = (short) (controller->xpos - foe->xpos);
					if (deltax)
						deltax = (short) (deltax / abs(deltax));
					deltay = (short) (controller->ypos - foe->ypos);
					if (deltay)
						deltay = (short) (deltay / abs(deltay));
					// Run away
					force_command(COMMAND_WALK, 8, deltax, deltay);
				}  // end of too-close check
			} // end of archer case
			break;
		default:  // attack our attacker
			// Chance of doing special ..
			// port of the current game's f82a49db (Gameplay Fixes AB): a yes the
			// bot cannot pay for is a no. check_special folds an unaffordable slot
			// onto slot 1 without asking slot 1's own price, and this path has no
			// "full of magic?" guard like the act's, so the random(3) below bought
			// a cast refused for want of magic. Off, the classic order stands.
			if (controller->check_special()
			        && (!myscreen->gameplay_fixes
			            || magicpoints >= special_cost[(int)controller->current_special])
			        && !random(3) )
				controller->special();
			if (controller->myguy) // are we a player's character?
				threshold = (5 * max_hitpoints)/10; // then flee at 50%
			else                   // we're an enemy, so be braver :>
				threshold = (5 * max_hitpoints)/16; // flee at 5/16%
			// Retarget before yelling: clearing the old commands afterward would
			// discard the escape walk that yell_for_help just queued.
			if (controller->foe != foe) // we're attacked by a new enemy
			{
				// Clear old commands ..
				clear_command();
				// Attack our attacker
				controller->foe = foe;
				foe->foe = controller;
				last_distance = current_distance = 32000;
			}
			if ( (hitpoints < threshold)
			        && !controller->yo_delay) // then yell for help & run ..
			{
				yell_for_help(foe);
			} // end of yell for help
			break;
	}

}

void statistics::yell_for_help(walker *foe)
{
	short howmany;
	Sint32 deltax, deltay;
	char message[80];

	controller->yo_delay += 80;
	
	// Get AI-controlled allies to target my foe
	std::list<walker*> helplist = myscreen->find_friends_in_range(
	               myscreen->level_data.oblist, 160, &howmany, controller);
	for(auto e = helplist.begin(); e != helplist.end(); e++)
	{
	    walker* w = *e;
		w->leader = controller;
		if (foe != w->foe)
			w->stats->last_distance = w->stats->current_distance = 32000;
		w->foe = foe;
		//if (w->query_act_type() != ACT_CONTROL)
		//  w->stats->force_command(COMMAND_FOLLOW, 80, 0, 0);
	}
	
	// Force run in the opposite direction
	deltax = -(foe->xpos - controller->xpos);
	if (deltax)
		deltax = (deltax / abs(deltax));
	deltay =  -(foe->ypos - controller->ypos);
	if (deltay)
		deltay =  (deltay / abs(deltay));
	// Run away
	force_command(COMMAND_WALK, 16, deltax, deltay);
	// Notify friends of need ...
	if (controller->myguy && (controller->team_num == 0) )
	{
		sprintf(message, "%s yells for help!", controller->myguy->name);
		myscreen->do_notify(message, controller);
	}

}

short statistics::query_bit_flags(Sint32 myvalue)
{
	return (short) (myvalue & bit_flags);
}

void statistics::clear_bit_flags()
{
    bit_flags = 0;
}

void statistics::set_bit_flags(Sint32 someflag, short newvalue)
{
	if (newvalue)
	{
		bit_flags |= someflag;
	}
	else
	{
		bit_flags &= ~someflag;
	}
}

// Returns whether our right is blocked
bool statistics::right_blocked(bool quiet)
{
	float xdelta, ydelta;
	float controlx = controller->xpos, controly = controller->ypos;
	float mystep = controller->stepsize;

	mystep = CHECK_STEP_SIZE;
	switch (controller->curdir)
	{
		case FACE_UP:
			xdelta = mystep;
			ydelta = 0;
			break;
		case FACE_UP_RIGHT:
			xdelta = mystep;
			ydelta = mystep;
			break;
		case FACE_RIGHT:
			xdelta = 0;
			ydelta = mystep;
			break;
		case FACE_DOWN_RIGHT:
			xdelta = -mystep;
			ydelta = mystep;
			break;
		case FACE_DOWN:
			xdelta = -mystep;
			ydelta = 0;
			break;
		case FACE_DOWN_LEFT:
			xdelta = -mystep;
			ydelta = -mystep;
			break;
		case FACE_LEFT:
			xdelta = 0;
			ydelta = -mystep;
			break;
		case FACE_UP_LEFT:
			xdelta = mystep;
			ydelta = -mystep;
			break;
		default:
			xdelta = 0;
			ydelta = 0;
			break;
	}

	return !myscreen->query_passable(controlx + xdelta, controly + ydelta, controller, quiet);
}

// Returns whether our right-forward is blocked
bool statistics::right_forward_blocked(bool quiet)
{
	float controlx = controller->xpos, controly = controller->ypos;
	float mystep = controller->stepsize;

	mystep = CHECK_STEP_SIZE;
	switch (controller->curdir)
	{
		case FACE_UP:
			return !myscreen->query_passable(controlx+mystep, controly-mystep, controller, quiet);
		case FACE_UP_RIGHT:
			return !myscreen->query_passable(controlx+mystep, controly, controller, quiet);

		case FACE_RIGHT:
			return !myscreen->query_passable(controlx+mystep, controly+mystep, controller, quiet);
		case FACE_DOWN_RIGHT:
			return !myscreen->query_passable(controlx, controly+mystep, controller, quiet);
		case FACE_DOWN:
			return !myscreen->query_passable(controlx-mystep, controly+mystep, controller, quiet);
		case FACE_DOWN_LEFT:
			return !myscreen->query_passable(controlx-mystep, controly, controller, quiet);
		case FACE_LEFT:
			return !myscreen->query_passable(controlx-mystep, controly-mystep, controller, quiet);
		case FACE_UP_LEFT:
			return !myscreen->query_passable(controlx, controly-mystep, controller, quiet);
		default:
			break;

	}
	return false;
}

// Returns whether our right-back is blocked
bool statistics::right_back_blocked(bool quiet)
{
	float controlx = controller->xpos, controly = controller->ypos;
	float mystep = controller->stepsize;

	mystep = CHECK_STEP_SIZE;
	switch (controller->curdir)
	{
		case FACE_UP:
			return !myscreen->query_passable(controlx+mystep, controly+mystep, controller, quiet);
		case FACE_UP_RIGHT:
			return !myscreen->query_passable(controlx, controly+mystep, controller, quiet);

		case FACE_RIGHT:
			return !myscreen->query_passable(controlx-mystep, controly+mystep, controller, quiet);
		case FACE_DOWN_RIGHT:
			return !myscreen->query_passable(controlx-mystep, controly, controller, quiet);
		case FACE_DOWN:
			return !myscreen->query_passable(controlx-mystep, controly-mystep, controller, quiet);
		case FACE_DOWN_LEFT:
			return !myscreen->query_passable(controlx, controly-mystep,
			                                controller, quiet);
		case FACE_LEFT:
			return !myscreen->query_passable(controlx+mystep, controly-mystep, controller, quiet);
		case FACE_UP_LEFT:
			return !myscreen->query_passable(controlx+mystep, controly, controller, quiet);
		default:
			break;
	}

	return false;
}

// Returns whether our front is blocked
bool statistics::forward_blocked(bool quiet)
{
	float xdelta, ydelta;
	float controlx = controller->xpos, controly = controller->ypos;
	float mystep = CHECK_STEP_SIZE;

	switch (controller->curdir)
	{
		case FACE_UP:
			xdelta = 0;
			ydelta = -mystep;
			break;
		case FACE_UP_RIGHT:
			xdelta = mystep;
			ydelta = -mystep;
			break;
		case FACE_RIGHT:
			xdelta = mystep;
			ydelta = 0;
			break;
		case FACE_DOWN_RIGHT:
			xdelta = mystep;
			ydelta = mystep;
			break;
		case FACE_DOWN:
			xdelta = 0;
			ydelta = mystep;
			break;
		case FACE_DOWN_LEFT:
			xdelta = -mystep;
			ydelta = mystep;
			break;
		case FACE_LEFT:
			xdelta = -mystep;
			ydelta = 0;
			break;
		case FACE_UP_LEFT:
			xdelta = -mystep;
			ydelta = -mystep;
			break;
		default:
			xdelta = 0;
			ydelta = 0;
			break;
	}

	return !myscreen->query_passable(controlx + xdelta, controly + ydelta, controller, quiet);
}

// port of the current game's af9ff6cd (Gameplay Fixes Y): the right-hand
// walk's four probes ask quietly. The classic probes were the walker's own
// step moved one pixel to a side: they ate a potion the bot never stood on,
// opened a door, and a body a side probe grazed took a bump swing (busy, a
// knife along the heading two acts later) or turned the bot, and was left in
// collide_ob for the stale shove of fix X. Off, the loud probes stand.
// A melee-only bot's own foe in a probe's way is still the classic bump
// (path_probe): that is how such a bot fights. Everything else stays quiet.
bool statistics::right_walk()
{
	float xdelta, ydelta;
	const bool quiet = myscreen->gameplay_fixes != 0;   // Gameplay Fixes Y: a pathing probe changes nothing

	//  if (walkrounds > 60)
	//    if (direct_walk()) return -1;
	//  walkrounds++;

	if (path_probe(Side::Right, quiet) || path_probe(Side::RightFront, quiet) )
	{
		if (!path_probe(Side::Front, quiet))  // walk forward
		{
			xdelta = controller->lastx;
			ydelta = controller->lasty;
			if (abs(xdelta) > abs(3*ydelta))
				ydelta = 0;
			if (abs(ydelta) > abs(3*xdelta))
				xdelta = 0;
			if (xdelta)
				xdelta /= abs(xdelta);
			if (ydelta)
				ydelta /= abs(ydelta);
			//              return controller->walk();
			return controller->walkstep(xdelta, ydelta);
		}
		else  // turn left
		{
			controller->enddir = (char) ((controller->enddir+6) %8);  // turn left
			return controller->turn(controller->enddir);
		}
	}
	else if (path_probe(Side::Front, quiet))
	{
		controller->enddir = (char) ((controller->enddir+6) %8);  // turn left
		return controller->turn(controller->enddir);
	}
	else if (path_probe(Side::RightBack, quiet))
	{
		controller->enddir = (char) ((controller->enddir+2) %8);  // turn right
		switch (controller->enddir)
		{
			case FACE_UP:
				xdelta = 0;
				ydelta = -1;
				break;
			case FACE_UP_RIGHT:
				xdelta = 1;
				ydelta = -1;
				break;
			case FACE_RIGHT:
				xdelta = 1;
				ydelta = 0;
				break;
			case FACE_DOWN_RIGHT:
				xdelta = 1;
				ydelta = 1;
				break;
			case FACE_DOWN:
				xdelta = 0;
				ydelta = 1;
				break;
			case FACE_DOWN_LEFT:
				xdelta = -1;
				ydelta = 1;
				break;
			case FACE_LEFT:
				xdelta = -1;
				ydelta = 0;
				break;
			case FACE_UP_LEFT:
				xdelta = -1;
				ydelta = -1;
				break;
			default:
				xdelta = 0;
				ydelta = 0;
				break;
		}
		add_command(COMMAND_WALK, 1, xdelta, ydelta);
	}
	else
	{
		if (!direct_walk()) //we can't even walk straight to our foe
		{
			switch (controller->curdir)
			{
				case FACE_UP:
					xdelta = 0;
					ydelta = -1;
					break;
				case FACE_UP_RIGHT:
					xdelta = 1;
					ydelta = -1;
					break;
				case FACE_RIGHT:
					xdelta = 1;
					ydelta = 0;
					break;
				case FACE_DOWN_RIGHT:
					xdelta = 1;
					ydelta = 1;
					break;
				case FACE_DOWN:
					xdelta = 0;
					ydelta = 1;
					break;
				case FACE_DOWN_LEFT:
					xdelta = -1;
					ydelta = 1;
					break;
				case FACE_LEFT:
					xdelta = -1;
					ydelta = 0;
					break;
				case FACE_UP_LEFT:
					xdelta = -1;
					ydelta = -1;
					break;
				default:
					xdelta = 0;
					ydelta = 0;
					break;
			}
			//if (controller->spaces_clear() > 6)
			return controller->walkstep(xdelta, ydelta);
		}
	}
	return true;
}

// Gameplay Fixes Y, the bump (port of the current game's 5f946150). The
// probe's box is the bot's own moved one pixel (CHECK_STEP_SIZE) toward
// `side`, counted round from its facing: the same box facing_step_delta
// names, and the same collide() rule the classic probe met the body with
// (step_meets). A melee-only bot has no aimed shot (fire_check refuses it,
// the ATTACK arm only faces): its blows are the bumps, its own step's and,
// with the setting on, this one at its own foe. Measured 2026-11-01: the
// quiet probes alone took a third of the orc, ghost and slime swings and a
// fifth of their damage, and left an orc stopped exactly against a standing
// foe swinging never. Off, the probe alone. One floor here, so no floor test.
bool statistics::path_probe(Side side, bool quiet)
{
	bool blocked;
	switch (side)
	{
		case Side::RightFront: blocked = right_forward_blocked(quiet); break;
		case Side::Right:      blocked = right_blocked(quiet); break;
		case Side::RightBack:  blocked = right_back_blocked(quiet); break;
		default:               blocked = forward_blocked(quiet); break;
	}
	if (!quiet || !blocked)
		return blocked;
	walker *foe = controller->foe;
	if (!foe || foe->dead || !query_bit_flags(BIT_NO_RANGED) || controller->is_friendly(foe))
		return blocked;
	short dx = 0, dy = 0;
	facing_step_delta((char) ((controller->curdir + (short) side) % 8), dx, dy);
	if (step_meets(controller, (float) (dx * CHECK_STEP_SIZE), (float) (dy * CHECK_STEP_SIZE), foe))
		controller->collide(foe);
	return blocked;
}

// The 3:1 snap of a delta toward a foe: a delta more than three times longer
// on x than on y is taken as straight along x; then one more than three times
// longer on y than on x as straight along y. direct_walk and a bot that keeps
// its foe only by its shot (search_round, Gameplay Fixes BJ) ask it. (port of
// the current game's f97bc3ec7, walker::snap_three_to_one)
static void snap_three_to_one(float& xdelta, float& ydelta)
{
	if (abs(xdelta) > abs(3*ydelta))
		ydelta = 0;
	if (abs(ydelta) > abs(3*xdelta))
		xdelta = 0;
}

bool statistics::direct_walk()
{
	walker * foe = controller->foe;
	float xdest, ydest;
	float xdelta, ydelta;
	float xdeltastep, ydeltastep;
	float controlx = controller->xpos, controly = controller->ypos;
	//  short xdistance, ydistance;
	//  Uint32 tempdistance;
	//  char olddir = controller->curdir;
	//  short oldlastx = controller->lastx;
	//  short oldlasty = controller->lasty;

	if (!foe)
		return 0;


	xdest = foe->xpos;
	ydest = foe->ypos;

	xdelta = xdest - controller->xpos;
	ydelta = ydest - controller->ypos;
	// The 3:1 snap and the shot test are each written once now (port of the
	// current game's f97bc3ec7): snap_three_to_one, and shot_attacks, which a
	// bot that keeps its foe only by its shot asks too (search_round,
	// Gameplay Fixes BJ). Both moved unchanged, their draws as they were.
	snap_three_to_one(xdelta, ydelta);

	if (shot_attacks(xdelta, ydelta))
	{
		return 1;
	}

	if (xdelta)
		xdelta = xdelta / fabs(xdelta);
	if (ydelta)
		ydelta = ydelta / fabs(ydelta);

	xdeltastep = xdelta*controller->stepsize;
	ydeltastep = ydelta*controller->stepsize;

	// Tom's note on 8/3/97: I think these would work better if
	// replaced by some sort of single "if forward_blocked()"
	// check, otherwise I'm not sure if this works regardless of
	// current facing ...
	// Gameplay Fixes BI (port of the current game's 708b27b91): each of the
	// three steps is refused by the terrain, or for a bot with the setting on
	// by a door it cannot open (screen::step_refused); of bodies, no other.
	if (myscreen->step_refused(controlx+xdeltastep, controly+ydeltastep, controller) )
	{
		if (myscreen->step_refused(controlx+xdeltastep,controly+0,controller) )
		{
			if (myscreen->step_refused(controlx+0,controly+ydeltastep,controller) )
			{
				walkrounds = 0;
				return 0;

				//we cannot get there by ANY of the straight line moves which
				//take us directy toward out foe
			}
			else //y ok
			{
				if (!ydelta)
				{
					walkrounds = 0;
					return 0;
				}
				controller->walkstep(0,ydelta);
				return 1;
				//walk in the y direction
			}
		} //end if(xd,0)
		else //x ok
		{
			if (!xdelta)
			{
				walkrounds = 0;
				return 0;
			}
			controller->walkstep(xdelta,0);
			return 1;
			//walk in the x direction
		}

	}
	else //x and y ok
	{
		if (!xdelta && !ydelta)
		{
			walkrounds = 0;
			return 0;
		}
		controller->walkstep(xdelta, ydelta);
		return 1;
	} //walk in the x and y direction

}

#define PATHING_MIN_DISTANCE 100

// Note that obmap::size() counts dead things too, which don't do pathfinding
#define PATHING_SHORT_CIRCUIT_OBJECT_LIMIT 200

bool statistics::walk_to_foe()
{
    walker* foe = controller->foe;
	float xdest, ydest;
	float xdelta, ydelta;
	Uint32 tempdistance = 9999999L;
	short howmany;

	if (!foe || !random(300) ) //random just to be sure this gets reset sometime
	{
		last_distance = current_distance = 15000L;
		return 0;
	}

	controller->path_check_counter--;
	// This makes us only check every few rounds, to save
	// processing time
	if(controller->path_check_counter <= 0)
	{
	    controller->path_check_counter = 5 + rand()%10;
	    controller->path_to_foe.clear();
	    
		xdest = foe->xpos;
		ydest = foe->ypos;

		xdelta = xdest - controller->xpos;
		ydelta = ydest - controller->ypos;
        
		tempdistance = (Uint32) controller->distance_to_ob(foe);
		// Do simpler pathing if the distance is short or if there are too many walkers (pathfinding is expensive)
		// Gameplay Fixes BK (port of the current game's 0b5647c36): not a
		// bot whose way to its foe only a key it holds opens (opens_way): it
		// plans its route by the far arm below and walks into the door.
		// Gameplay Fixes BL (port of the current game's 4b1ad8ef9): nor a
		// melee-only bot holding a door (walks_into_door): it plans its
		// route into the door the same way, at any distance.
		if ((tempdistance < PATHING_MIN_DISTANCE || myscreen->level_data.myobmap->size() > PATHING_SHORT_CIRCUIT_OBJECT_LIMIT) &&
		    !opens_way(controller, foe) && !walks_into_door(controller, foe))
		{
			std::list<walker*> foelist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
			          PATHING_MIN_DISTANCE, &howmany, controller);
			// Gameplay Fixes BJ (port of the current game's f97bc3ec7): a foe
			// only a locked door keeps a bot from is not counted near
			// (foes_not_door_shut; classic, and for a walker asks does not
			// name, every foe found, howmany)
			if (foes_not_door_shut(foelist) > 0)
			{
				clear_command();
				// #320, port of the current game's fix: adopt the strictly
				// nearer foe find_near_foe returns, ahead of the turn and the
				// ATTACK draw, and aim this tick at it. A null result keeps
				// the held foe.
				walker* near_foe = myscreen->find_near_foe(controller);
				if (near_foe && (Uint32) controller->distance_to_ob(near_foe) < tempdistance)
				{
					controller->foe = near_foe;
					xdelta = near_foe->xpos - controller->xpos;
					ydelta = near_foe->ypos - controller->ypos;
				}
				// port of the current game's 4d15070b (Gameplay Fixes BB, #497): the
				// turn and the swing agree. walker::turn never writes enddir, and
				// init_fire() turns a walker toward enddir before anything else, so
				// the classic notch toward the foe of a bot not yet facing it is
				// undone at once, and a bot that already faces it is stepped off it
				// by the classic turn (the turn fix AT removes) and turned back: no
				// swing ever starts here. With the setting on a bot not yet facing
				// its foe keeps the foe's direction as the facing it is turning to
				// (enddir), so its next acts finish the turn; the turn is its act and
				// it starts nothing in the same call. A bot that faced its foe swings
				// or shoots along that facing (its heading set to it first, never a
				// stale one), and only when the blow can land: a shooter asks its
				// line check (fire_check: the foe in the weapon's reach, the magic,
				// the facing, the ray to a body); a melee-only bot (BIT_NO_RANGED),
				// which that check always refuses, asks whether a foe's body stands
				// on its weapon's pad (foe_on_pad: quiet, no draw, no walker made,
				// and an enemy door not its foe is none), the one place its swing can land. Off, the classic
				// turn and the unasked init_fire, in the classic order.
				{
					short aim = controller->facing(xdelta, ydelta);
					// the turn, kept with the setting on: turn_to_foe, which
					// act_random asks too and which faces a tower at once
					// (port of the current game's 404ae76d8, Gameplay Fixes BE)
					bool faced = turn_to_foe(aim);
					controller->stats->try_command(COMMAND_ATTACK,(short) (30+ random(25)), 1, 1);
					if (!myscreen->gameplay_fixes)
						controller->init_fire();
					else if (faced)
					{
						short ux = 0, uy = 0;
						facing_step_delta((char) controller->curdir, ux, uy);
						controller->face_delta(ux, uy);
						// a foe's body on the pad (foe_on_pad()): one rule
						// with COMMAND_ATTACK's fight (Gameplay Fixes BC)
						if (query_bit_flags(BIT_NO_RANGED)
						        ? controller->foe_on_pad()
						        : controller->fire_check((short) xdelta, (short) ydelta))
							controller->init_fire();
					}
				}
				return 1;
			}
			else // our foe has moved; we need a new one
			{
				if (!commands.empty())
					commands.front().commandcount = 0;
			}
		}
		else
        {
            controller->find_path_to_foe();
        }
	} //end if do_check

    if(controller->path_to_foe.size() > 0)
    {
        controller->follow_path_to_foe();
        last_distance = (Uint32) controller->distance_to_ob(foe);
    }
    else if(tempdistance < last_distance)// are we closer than we've ever been?
	{
		last_distance = tempdistance;   // then set our checking distance ..

		if (!direct_walk())               // Can we walk in a direct line to foe?
		{
			right_walk();                   //   If not, use right-hand walking
		}
	}
	else
		right_walk();

	// Are we really really close? Stop searching, then :)
	if (tempdistance < 30 && !commands.empty())
	{
		commands.front().commandcount = 0;
	}

	return 1;
}

// Stuff for command?
command::command()
{
	commandtype = 0;
	commandcount = 0;
	com1 = com2 = 0;
	forced = false;
}

// Gameplay Fixes BB (#497) and BE (#513): the turn toward a foe that
// walk_to_foe's near branch and living::act_random take; answers whether the
// bot already faced its foe. walker::turn never writes enddir, so classic
// (the setting off) the act after a turn turns the bot back. With the setting
// on a bot not yet facing its foe keeps the turn: a tower, which has no walk
// to carry its aim and whose heading walker::turn leaves on the old line while
// its line check and its shot fly along it, faces its foe at once, heading
// included (face_delta); any other bot keeps the aim as the facing it is
// turning to (enddir) and turns one notch, and its next acts finish the turn.
// A bot that already faces its foe takes the classic turn (fix AT makes it
// nothing). (Port of the current game's 404ae76d8, where the kept turn is
// statistics::keep_turn and a tower is walker::stationary(); the stationary
// living here is a TOWER1, as everywhere in this game.)
bool statistics::turn_to_foe(short aim)
{
	bool faced = (controller->curdir == aim);
	if (myscreen->gameplay_fixes && !faced)
	{
		if (controller->order == ORDER_LIVING && controller->family == FAMILY_TOWER1)
		{
			short ux = 0, uy = 0;
			facing_step_delta((char) aim, ux, uy);
			controller->face_delta(ux, uy);
			return false;
		}
		controller->enddir = (char) aim;
		controller->turn(aim);
		return false;
	}
	controller->turn(aim);
	return faced;
}

// Gameplay Fixes BJ, a bot treats an enemy that only a locked door keeps it
// from as if it were not there (stats.h; port of the current game's
// f97bc3ec7 and ec95086d1): the keep of a held foe, asked at the top of a
// SEARCH round (search_round) and of an ATTACK round. A foe handed to the bot
// without a search (a blow, its own shot landing, a yell) reaches the rule
// here. The door question draws nothing and answers "kept" for every walker
// asks does not name.
statistics::FoeKeep statistics::keeps_foe()
{
	walker *foe = controller->foe;
	// Gameplay Fixes BL (port of the current game's cfe528040): a held door
	// (a door is no fighter, so the question below would keep it) is asked
	// the last-resort rule's keep instead (keeps_door)
	if (foe->is_door())
		return keeps_door();
	const door_asker::Exit why = door_shut_exit(controller, foe);
	if (why == door_asker::Exit::DoorShut)
	{
		let_go();
		return FoeKeep::LetGo;
	}
	return why == door_asker::Exit::Shot ? FoeKeep::ByShot : FoeKeep::Kept;
}

// The SEARCH order's round with a live held foe (stats.h).
void statistics::search_round()
{
	const FoeKeep keep = keeps_foe();
	if (keep == FoeKeep::LetGo)
		return;
	if (keep == FoeKeep::ByShot)
	{
		walker *foe = controller->foe;
		float xdelta = foe->xpos - controller->xpos;
		float ydelta = foe->ypos - controller->ypos;
		snap_three_to_one(xdelta, ydelta);
		controller->face_delta((short) xdelta, (short) ydelta);
		shot_attacks(xdelta, ydelta);
		return;
	}
	walk_to_foe();
}

// The ATTACK order's end (stats.h).
void statistics::end_order()
{
	if (!commands.empty())
		commands.front().commandcount = 0;
}

// The ATTACK order's two steps (stats.h): the door question asked again here
// of the same world the top of the round asked, so the answer is keeps_foe's.
void statistics::attack_step(short xdelta, short ydelta)
{
	walker *foe = controller->foe;
	if (foe != NULL && door_shut_exit(controller, foe) == door_asker::Exit::Shot)
		return;
	controller->walkstep(xdelta, ydelta);
}

// direct_walk's shot test, written once (stats.h).
bool statistics::shot_attacks(float xdelta, float ydelta)
{
	if (controller->fire_check(xdelta,ydelta))
	{
		clear_command();
		controller->turn(controller->facing(xdelta, ydelta));
		add_command(COMMAND_ATTACK,(short) (30+random(25)),0,0);
		return 1;
	}
	return 0;
}

// The wander of a bot with no foe (stats.h). The two direction draws are made
// inside try_command(COMMAND_RANDOM_WALK, rounds) when it queues the walk, so
// a bot that stays makes neither.
short statistics::idle_walk(walker *bot, short rounds)
{
	// one question: whether the bot is shut out (shut_out's answer) and the
	// door breaks would hand it, read from one walk over its hostiles
	door_asker asker(bot);
	const door_asker::LastResort last = asker.last_resort(NULL);
	if (last.shut)
	{
		// Gameplay Fixes BL (port of the current game's cfe528040): the
		// shut-out bot is handed the locked door in its way (hand_door);
		// only when there is none does it stay where it is
		if (last.door)
			hand_door(bot, last.door);
		return 0;
	}
	return try_command(COMMAND_RANDOM_WALK, rounds);
}

// walk_to_foe's near branch count (stats.h).
short statistics::foes_not_door_shut(std::list<walker*>& foes)
{
	door_asker asker(controller);
	short count = 0;
	for (auto e = foes.begin(); e != foes.end(); e++)
	{
		if (!asker.door_shut(*e))
			count++;
	}
	return count;
}

// Gameplay Fixes BJ and BL: the let-go of a held foe (stats.h).
void statistics::let_go()
{
	controller->foe = NULL;
	clear_command();  // which clears the leader too
	controller->path_to_foe.clear();
}

// Gameplay Fixes BL: the keep of a held door (stats.h; port of the current
// game's cfe528040 and 8a8061876).
statistics::FoeKeep statistics::keeps_door()
{
	walker *door = controller->foe;
	if (!holds_door(controller, door))
		return FoeKeep::Kept;
	walker *kept = ::keeps_door(controller, door);
	if (kept == NULL)
	{
		let_go();
		return FoeKeep::LetGo;
	}
	if (kept != door)
		hand_door(controller, kept);
	return FoeKeep::Kept;
}

// Gameplay Fixes BL: a door holder (stats.h; port of the current game's
// e36c6ccf1 and 3f843abcc).
bool statistics::holds_door(walker *bot, walker *foe)
{
	return foe != NULL && !foe->dead && foe->is_door() && asks(bot);
}

// Gameplay Fixes BL: a melee-only door holder walks into its door (stats.h;
// port of the current game's 4b1ad8ef9).
bool statistics::walks_into_door(walker *bot, walker *foe)
{
	return holds_door(bot, foe) && bot->stats != NULL && bot->stats->query_bit_flags(BIT_NO_RANGED);
}

// Gameplay Fixes BL: the one hand-over of a door (stats.h; port of the
// current game's 4b1ad8ef9). Draws nothing; the next chase draws its re-plan
// cadence, as every re-plan does.
void statistics::hand_door(walker *bot, walker *door)
{
	bot->foe = door;
	if (walks_into_door(bot, door))
		bot->path_check_counter = 0;
}
