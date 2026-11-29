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
//walker.cpp

/* ChangeLog
	buffers: 7/31/02: *deleted some redundant headers
*/

#include "graph.h"
#include "smooth.h"
#include <algorithm>

// ************************************************************
//  WALKER -- graphics routines
//
//  WALKER is a PIXIEN with automatic frame changing when
//  the direction it moves is changed.  This allows for
//  the concept of "facings", though currently no query-able
//  variable allows for external functions to learn the facing.
// ************************************************************

bool debug_draw_paths = false;

// From picker.cpp
extern Sint32 calculate_level(Uint32 temp_exp);
extern Sint32 difficulty_level[DIFFICULTY_SETTINGS];
extern Sint32 current_difficulty;

// from glad.cpp
short remaining_foes(screen *myscreen, walker* myguy);

walker::walker(const PixieData& data, bool detached_probe)
    : pixieN(data)
{
	// Set our stats ..
	stats = new statistics(this);

	curdir = FACE_DOWN;  // We are facing DOWN
	enddir = FACE_DOWN;  // We are trying to face DOWN
	lastx = 0;
	lasty = 0;
	act_type = ACT_RANDOM;
	collide_ob = NULL;
	cycle = 0;
	ani = NULL;
	team_num = 0;
	real_team_num = 255;  // to show nothing's changed
	ani_type = 0;
	busy = 0;
	foe = NULL;
	leader = NULL;
	owner = NULL;
	myguy = NULL;
	myself = this;
	dead = 0; // we're alive

	death_called = 0;
	rides_owner = 0; // Gameplay Fixes AZ: unmarked until a making site marks it


	bonus_rounds = 0;
	shifter_down = 0; // the player's shifter/alternate is NOT pressed
	view_all = 0;     // by default can't see treasures, etc. on radar
	keys = 0; // no keys

	action = 0; // no special action mode
	ignore = 0; // don't ignore us! Collide with us...
	default_weapon = current_weapon = FAMILY_KNIFE; // just in case ..
	user = -1; // default user status = no user
	// Set our stats ..
	set_frame(0);

	yo_delay = 0;

	flight_left = 0;
	invulnerable_left = 0;
	invisibility_left = 0;
	speed_bonus = 0;
	speed_bonus_left = 0;
	regen_delay = 0;
	charm_left = 0;
	special_rest_left = 0; // port of the current game's 54f5890f
	special_rest_slot = 0; // port of the current game's 54f5890f
	outline = 0;
	drawcycle = 0;

	skip_exit = 0;
	xpos = ypos = -1; //this to correct a problem with these not being alloced?
	worldx = worldy = -1;

	weapons_left = 1; // default, used for fighters
	special_charged = false; // port of the current game's a202cb8a

	myobmap = NULL;
	if(myscreen != NULL && !detached_probe)
        myobmap = myscreen->level_data.myobmap;  // default obmap (spatial partitioning optimization?) changed when added to a list
	detached = detached_probe;
    
	// a detached probe draws nothing (port of the current game's 15053f4a)
	path_check_counter = detached_probe ? 0 : 5 + rand()%10;
	hurt_flash = false;
	attack_lunge = 0.0f;
	hit_recoil = 0.0f;
	
	last_hitpoints = 0.0f;
}

short
walker::reset(void)
{

	// double comments we're needed to make it work, maybe they are
	// not needed??

	//  curdir = 0;  // We are facing UP
	//  enddir = 0;  // We are trying to face UP
	//  lastx = 0;
	//  lasty = 0;
	//  act_type = ACT_RANDOM;
	//  collide_ob = NULL;

	// // cycle = 0;

	//  ani = NULL;

	// //  team_num = 0;
	// //  ani_type = 0;
	// //  busy = 0;

	//  foe = NULL;
	//  leader = NULL;
	//  owner = NULL;
	//  myguy = NULL;
	//  myself = this;
	//  ani = NULL;
	dead = 0; // we're alive

	death_called = 0;
	rides_owner = 0; // Gameplay Fixes AZ: a walker taken from the pool starts unmarked


	//  bonus_rounds = 0;
	//  shifter_down = 0; // the player's shifter/alternate is NOT pressed
	//  view_all = 0;     // by default can't see treasures, etc. on radar
	//  keys = 0; // no keys

	//  action = 0; // no special action mode
	ignore = 0; // don't ignore us! Collide with us...
	//  default_weapon = current_weapon = FAMILY_KNIFE; // just in case ..
	//  user = -1; // default user status = no user
	// Set our stats ..
	//  set_frame(0);

	//  yo_delay = 0;

	flight_left = 0;
	//  invulnerable_left = 0;
	//  invisibility_left = 0;
	//  outline = 0;
	//  drawcycle = 0;

	//  skip_exit = 0;
	//  xpos = ypos = -1; //this to correct a problem with these not being alloced?

	//  weapons_left = 1; // default, used for fighters
	path_check_counter = 5 + rand()%10;
    regen_delay = 0;
    
	if (stats)
		stats->bit_flags = 0;
    
	hurt_flash = false;
	attack_lunge = 0.0f;
	hit_recoil = 0.0f;
	
	last_hitpoints = 0.0f;
	
	return 1;
}

walker::~walker()
{
	//  Log("(Death) Removed ORDER %d FAMILY %d, pos %dx%d\n", order, family,
	//    xpos, ypos); //debugging memory
	foe = NULL;
	leader = NULL;
	owner = NULL;
	collide_ob = NULL;
	dead = 1;
	
	if(myobmap != NULL)
        myobmap->remove(this); // remove ourselves from obmap lists
    
	delete stats;
	stats = NULL;
	bmp = NULL;
	if (myguy)
		delete myguy;
	myguy = NULL;
	myself = NULL;


}

short walker::move(short x, short y)
{
	return setxy((short) (xpos+x), (short) (ypos+y));
}

void walker::worldmove(float x, float y)
{
	return setworldxy(worldx+x, worldy+y);
}

short walker::setxy(short x, short y)
{
    worldx = x;
    worldy = y;
    
	// a detached probe has no obmap and is filed in none (port of the
	// current game's 3d9dcdcd8)
	if (detached)
		;
	else if (!ignore)
		myobmap->move(this, x, y);
	else // just remove us, in case :)
		myobmap->remove(this);

	return pixie::setxy(x, y);
}

void walker::setworldxy(float x, float y)
{
    worldx = x;
    worldy = y;
    
	// a detached probe has no obmap and is filed in none (port of the
	// current game's 3d9dcdcd8)
	if (detached)
		;
	else if (!ignore)
		myobmap->move(this, x, y);
	else // just remove us, in case :)
		myobmap->remove(this);

	pixie::setxy(x, y);
}

// WALK -- This function allows us to change facing when we walk.
// This includes an automatic frame change. It also redraws the background
// at the coords it used to occupy.
// It calls the lower level function MOVE.
bool walker::walk()
{
	return walker::walk(lastx, lasty);
}

short walker::facing(short x, short y)
{
	Sint32 bigy = y*1000;
	Sint32 slope;

	if (!x)
	{
		if (y>0)
			return FACE_DOWN;
		else
			return FACE_UP;
	}

	slope = bigy / x;

	if (x>0)
	{
		if (slope > 2414)
			return FACE_DOWN;
		if (slope > 414)
			return FACE_DOWN_RIGHT;
		if (slope > -414)
			return FACE_RIGHT;
		if (slope > -2414)
			return FACE_UP_RIGHT;
		return FACE_UP;
	}
	else
	{
		if (slope > 2414)
			return FACE_UP;
		if (slope > 414)
			return FACE_UP_LEFT;
		if (slope > -414)
			return FACE_LEFT;
		if (slope > -2414)
			return FACE_DOWN_LEFT;
		return FACE_DOWN;
	}
}

short walker::shove(walker  *target, short x, short y)
{

	// this code has been moved to living, we should only shove livings

	if (x || y || target)
		Log("Shoving a non-living. ORDER: %d FAMILY: %d\n",order,family);
	return -1;

}

bool walker::walkstep(float x, float y)
{
	short returnvalue;
	short ret1 = 0, ret2 = 0;
	short oldcurdir = curdir;
	float step = stepsize;
	float halfstep;
	Sint32 i;
	//walker *control1 = myscreen->viewob[0]->control;
	//walker *control2;
	short mycycle;

	// Repeat last walk.
	lastx = x*stepsize;
	lasty = y*stepsize;

	if (order==ORDER_LIVING && family==FAMILY_TOWER1)
	{
		curdir = facing(x, y);
		enddir = curdir;
		lastx = x;
		lasty = y;
		return 1;
	}
	returnvalue = walk(x*stepsize, y*stepsize);
	halfstep = 1;

	if (!returnvalue) // couldn't walk this direction ..
	{
		returnvalue = walk(x*halfstep, y*halfstep); // Now try a baby step
		if (!returnvalue) // if we still fail
		{
			if (user == -1) // means we are an npc
			{
				switch (facing(x, y))
				{
					case FACE_UP:    // For cardinal directions, fail if
						curdir = FACE_LEFT;
						ret1 = walk(-step, 0);
						break;
					case FACE_RIGHT: // we can't walk this direction
						curdir = FACE_UP;
						ret1 = walk(0, -step);
						break;
					case FACE_DOWN:
						curdir = FACE_RIGHT;
						ret1 = walk(step, 0);
						break;
					case FACE_LEFT:
						curdir = FACE_DOWN;
						ret1 = walk(0, step);
						break;
						//return returnvalue;
					case FACE_UP_RIGHT:
						curdir = FACE_UP;
						ret1 = walk(0, y*step);
						curdir = FACE_RIGHT;
						ret2 = walk(x*step, 0);
						break;
					case FACE_DOWN_RIGHT:
						curdir = FACE_DOWN;
						ret1 = walk(0, y*step);
						curdir = FACE_RIGHT;
						ret2 = walk(x*step, 0);
						break;
					case FACE_DOWN_LEFT:
						curdir = FACE_DOWN;
						ret1 = walk(0, y*step);
						curdir = FACE_LEFT;
						ret2 = walk(x*step, 0);
						break;
					case FACE_UP_LEFT:
						curdir = FACE_UP;
						ret1 = walk(0, y*step);
						curdir = FACE_LEFT;
						ret2 = walk(x*step, 0);
						break;
					default:
						ret1 = 0;
						ret2 = 0;
						break;
				}
			} // end of npc switch
			else // we're a user
			{
			    // We can't move where we want to.  Can we slide against the wall?
			    
				// Store our cycle
				mycycle = cycle;
				short myfacing = facing(x, y);
                bool gotup = false, gotover = false;
                short dx = 0, dy = 0;
                
				switch (myfacing)
				{
					case FACE_UP:    // For cardinal directions, fail if
					case FACE_RIGHT: // we can't walk this direction
					case FACE_DOWN:
					case FACE_LEFT:
						break;
					case FACE_UP_RIGHT:
					    dx = 1;
					    dy = -1;
						break;
					case FACE_DOWN_RIGHT:
					    dx = 1;
					    dy = 1;
						break;
					case FACE_DOWN_LEFT:
					    dx = -1;
					    dy = 1;
						break;
					case FACE_UP_LEFT:
					    dx = -1;
					    dy = -1;
						break;
					default:
						ret1 = 0;
						ret2 = 0;
						break;
				}
				
				if(dx != 0 || dy != 0)
                {
                    for (i = 0; i < step; i++)
                    {
                        // port of the current game's 3410b694 (Gameplay Fixes AQ): each half
                        // is asked quietly first; only a free half takes the loud step.
                        if ((!myscreen->gameplay_fixes || myscreen->query_passable(xpos, ypos + dy, this, true))
                                && myscreen->query_passable(xpos, ypos + dy, this))
                        {
                            worldmove(0, dy);  // walk without turning ..
                            gotup = true;
                        }
                        if ((!myscreen->gameplay_fixes || myscreen->query_passable(xpos + dx, ypos, this, true))
                                && myscreen->query_passable(xpos + dx, ypos, this))
                        {
                            worldmove(dx, 0);
                            gotover = true;
                        }
                        if (!gotup && gotover)  // moved horizontally
                        {
                            if(dx > 0)
                                curdir = FACE_RIGHT;
                            else
                                curdir = FACE_LEFT;
                        }
                        else if (gotup && !gotover) // moved vertically
                        {
                            if(dy < 0)
                                curdir = FACE_UP;
                            else
                                curdir = FACE_DOWN;
                        }
                        if (gotup || gotover) // we moved somewhere?
                        {
                            cycle = mycycle;
                            cycle++;
                            if (ani[curdir][cycle] == -1)
                                cycle = 0;
                            set_frame(ani[curdir][cycle]);
                        }  // end of cycled us a frame
                    }
                }
			}

			curdir = (char) oldcurdir;
			return ( ret1 || ret2 );
		}
	}
	return returnvalue;
}

bool walker::walk(float x, float y)
{
	short dir;

	dir = facing(x, y);

	if (order==ORDER_LIVING && family==FAMILY_TOWER1)
	{
		curdir = dir;
		return 1;
	}

	if ( !x && !y)
	{
		//Log("walker %d:%d walking 0,0\n",order, family);
		//this happens sometimes, and shouldn't, but it is non-fatal
		return 1;
	}
	if (curdir == dir)  // if continue direction
	{
		// check if off map
		if (x+xpos < 0 ||
		        x+xpos >= myscreen->level_data.grid.w*GRID_SIZE ||
		        y+ypos < 0 ||
		        y+ypos >= myscreen->level_data.grid.h*GRID_SIZE)
		{
			return 0;
		}

		// Here we check if the move is valid
		if (myscreen->query_passable(xpos+x, ypos+y, this))
		{
			// Control object does complete redraw anyway
			worldmove(x,y);
			cycle++;
			//if (!ani || (curdir*cycle > sizeof(ani)) )
			//  Log("WALKER::WALK: Bad ani!\n");
			if (ani[curdir][cycle] == -1)
				cycle = 0;
			set_frame(ani[curdir][cycle]);
			return 1;
		}
		else //Invalid move?
		{
			//we're not alive

			if (stats->query_bit_flags(BIT_ANIMATE) )  // animate regardless..
			{
				cycle++;
				if (ani[curdir][cycle] == -1)
					cycle = 0;
				set_frame(ani[curdir][cycle]);
			}
			return 0;
		}
	}
	else  // changed direction
	{
		curdir = (char) dir;
		cycle = 0;
		set_frame(ani[curdir][cycle]);
		worldmove(0,0);
	}
	return 1;
}

float walker::get_current_angle()
{
    switch (curdir)
    {
        case FACE_UP:
            return -M_PI_2;
        case FACE_UP_RIGHT:
            return -M_PI_4;
        case FACE_RIGHT:
            return 0.0f;
        case FACE_DOWN_RIGHT:
            return M_PI_4;
        case FACE_DOWN:
            return M_PI_2;
        case FACE_DOWN_LEFT:
            return 3*M_PI_4;
        case FACE_LEFT:
            return M_PI;
        case FACE_UP_LEFT:
            return 5*M_PI_4;
        default:
            return 0.0f;
    }
}

bool walker::turn(short targetdir)
{
	short distance;

	// Port of the current game's 341a23e2 (Gameplay Fixes AT, #446): with the
	// setting on, a walker asked to face the way it already faces stays put:
	// its facing, heading and walk frame stay as they are.
	if (myscreen->gameplay_fixes && curdir == targetdir)
		return true;

	//   We use a clock-ordered
	//   of directions to numbers) to a clock-ordered
	//   mapping of directions so we can calculate what
	//   our next facing should be based on our current one.

	// Find how  we have to turn.
	distance = (short) (curdir - targetdir);

	// Figure out if we should turn clockwise or counterclockwise
	if ( ( (distance >= -4) && (distance < 0) ) || (distance >= 4) )
		curdir = (char) ((curdir+1) %8);
	else
		curdir = (char) ((curdir+7) %8);

	// Now set our lastx and lasty (facing) variables correctly
	if ( (order!=ORDER_LIVING) || (family!=FAMILY_TOWER1) )
	{
		switch (curdir)
		{
			case FACE_UP:
				lastx = 0;
				lasty = -stepsize;
				break;
			case FACE_UP_RIGHT:
				lastx = stepsize;
				lasty = -stepsize;
				break;
			case FACE_RIGHT:
				lastx = stepsize;
				lasty = 0;
				break;
			case FACE_DOWN_RIGHT:
				lastx = stepsize;
				lasty = stepsize;
				break;
			case FACE_DOWN:
				lastx = 0;
				lasty = stepsize;
				break;
			case FACE_DOWN_LEFT:
				lastx = -stepsize;
				lasty = stepsize;
				break;
			case FACE_LEFT:
				lastx = -stepsize;
				lasty = 0;
				break;
			case FACE_UP_LEFT:
				lastx = -stepsize;
				lasty = -stepsize;
				break;
			default :
				lastx = 0;
				lasty = -stepsize;
		}
	}
	cycle = 0;
	set_frame(ani[curdir][cycle]);
	worldmove(0,0);
	return true;
}

// Guard-standoff melee deadlock fix (2026-07-07; port of the current
// game's walker::face_delta, c409e7c8): snap-face the direction of a
// (foe) delta in one act. Unlike turn() this doesn't rotate one 45-degree
// step per tick — the caller has already decided the walker must point at
// its adjacent foe NOW. Sets all three facing channels a swing depends on:
//   - curdir: the fire_check() facing gate compares against it,
//   - enddir: otherwise living::act()'s pre-command turn would rotate us
//     right back off the foe next tick,
//   - lastx/lasty: set_weapon_heading() derives the weapon spawn cell and
//     flight vector from these, not from curdir.
// Consumes no RNG and never moves the walker.
void walker::face_delta(short xdelta, short ydelta)
{
	const short dir = facing(xdelta, ydelta);
	curdir = (signed char) dir;
	enddir = (char) dir;
	// #350, port of the current game's fix: a stationary (stepsize 0)
	// shooter keeps a usable heading toward the foe, magnitude 1 instead of 0.
	const float scale = (stepsize == 0.0f) ? 1.0f : stepsize;
	lastx = (float) xdelta * scale;
	lasty = (float) ydelta * scale;
}

// This is the function you actually call when you want something
// to fire.  It initializes the animation if animation is valid
// and checks to see if the object is too busy.
short walker::init_fire()
{
	return init_fire(lastx, lasty);
}

short walker::init_fire(short xdir, short ydir)
{
	// Turn if we want to fire another direction

	// If a non-player fires in a set direction, turn!

	if (facing(xdir, ydir) != curdir)
	{
		enddir = (char) facing(xdir, ydir);
	}
	if (curdir != enddir && query_order() == ORDER_LIVING)
	{
		//if (family==FAMILY_TOWER1)
		//  enddir = curdir;
		if (query_act_type() == ACT_CONTROL)
			return 0;
		else
			return turn(enddir);
	}

	if (busy > 0)
		return 0;  // Too busy

	busy += fire_frequency; // This pauses a few rounds

	//  if (ani_type == ANI_WALK && query_order() == ORDER_LIVING)
	if (ani_type == ANI_WALK)  // This should allow generators to animate
	{
		ani_type = ANI_ATTACK;
		cycle = 0;
		animate();
		return 1;
	}
	else
	{
		if (fire())
			return 1;
		else
			return 0;
	}
}

walker  * walker::fire()
{
	walker  *weapon = NULL;
	signed char waver;
	//short xp, yp;

	// Do we have enough spellpoints for our weapon
	if (stats->magicpoints < stats->weapon_cost)
		return NULL;

	weapon = create_weapon();
	if (!weapon)
		return NULL;

	stats->magicpoints -= stats->weapon_cost;

	// Determine how much the thrown weapon can 'waver'
	waver = (signed char) ((weapon->stepsize)/2); // Absolute amount ..
	waver = (signed char) (random(waver+1) - waver/2);

	short pad_x = 0, pad_y = 0;
	weapon_pad(weapon, &pad_x, &pad_y);
	switch(facing(lastx, lasty))
	{
		case FACE_RIGHT:
			weapon->lastx = weapon->stepsize;
			weapon->lasty = waver;
			break;
		case FACE_LEFT:
			weapon->lastx = -weapon->stepsize;
			weapon->lasty = waver;
			break;
		case FACE_DOWN:
			weapon->lasty = weapon->stepsize;
			weapon->lastx = waver;
			break;
		case FACE_UP:
			weapon->lasty = - weapon->stepsize;
			weapon->lastx = waver;
			break;
		case FACE_UP_RIGHT:
			weapon->lastx = weapon->stepsize + waver;
			weapon->lasty = -weapon->stepsize + waver;
			break;
		case FACE_UP_LEFT:
			weapon->lastx = -weapon->stepsize - waver;
			weapon->lasty = -weapon->stepsize + waver;
			break;
		case FACE_DOWN_RIGHT:
			weapon->lasty = weapon->stepsize + waver;
			weapon->lastx = weapon->stepsize - waver;
			break;
		case FACE_DOWN_LEFT:
			weapon->lasty = weapon->stepsize + waver;
			weapon->lastx = -weapon->stepsize + waver;
			break;
	}
	weapon->setxy(pad_x, pad_y);

	weapon->set_frame(frame);
	// Make sure our current direction is wrong so first walk
	// will just be draw (grumble curse)
	weapon->curdir = (char) ((frame+1)%2);

	//xp = weapon->xpos;
	//yp = weapon->ypos;

	// Actual combat
	if (!myscreen->query_passable(weapon->xpos, weapon->ypos, weapon))
	{
		// *** Melee combat ***
		if (weapon->collide_ob && !weapon->collide_ob->dead)
		{
			if (attack(weapon->collide_ob) && on_screen() )
			{
				myscreen->soundp->play_sound(SOUND_CLANG);
				
                if(cfg.is_on("effects", "attack_lunge"))
                {
                    if(query_order() == ORDER_LIVING)
                    {
                        attack_lunge = 1.0f;
                        attack_lunge_angle = get_current_angle();
                    }
                }
			}
			if (myguy)
            {
				myguy->total_shots++; // record that we fired/attacked
				myguy->scen_shots++;
            }
		}
		weapon->dead = 1;
		return NULL;
	}
	else if (stats->query_bit_flags(BIT_NO_RANGED))
	{
		weapon->dead = 1;
		return NULL;
	}
	else
	{
		if (order==ORDER_LIVING && family==FAMILY_SOLDIER)
        {
            if(weapons_left <= 0)
            {
                // Give back the magic it cost, since we didn't throw it
                stats->magicpoints += stats->weapon_cost;
                weapon->dead = 1;
                return NULL;
            }
            else
                weapons_left--;
        }
        
		// Record our shot ..
		if (myguy)
        {
			myguy->total_shots++;
			myguy->scen_shots++;
        }

		// *** Ranged combat ***
		if (on_screen())
		{
			if (weapon->query_family() == FAMILY_FIREBALL)
				myscreen->soundp->play_sound(SOUND_BLAST);
			else if (weapon->query_family() == FAMILY_METEOR)
				//play_sound(SOUND_FIREBALL);
				myscreen->soundp->play_sound(SOUND_BLAST);
			else if (weapon->query_family() == FAMILY_SPRINKLE)
				//play_sound(SOUND_SPARKLE);
				myscreen->soundp->play_sound(SOUND_SPARKLE);
			else if (weapon->query_family() == FAMILY_ARROW)
				//play_sound(SOUND_FIRE);
				myscreen->soundp->play_sound(SOUND_BOW);
			else if (weapon->query_family() == FAMILY_FIRE_ARROW)
				//play_sound(SOUND_FIRE);
				myscreen->soundp->play_sound(SOUND_BOW);
			else if (weapon->query_family() == FAMILY_LIGHTNING)
				myscreen->soundp->play_sound(SOUND_BOLT);
			else //play_sound(SOUND_FWIP);
				myscreen->soundp->play_sound(SOUND_FWIP);
		}
		if (order == ORDER_GENERATOR)
		{
			switch (family)
			{
				case FAMILY_TOWER: // mages, no lifetime
					weapon->ani_type = ANI_TELE_IN; // mages teleport
				case FAMILY_TREEHOUSE: // elves also no lifetime
					weapon->stats->level = random(stats->level)+1;
					weapon->set_difficulty( (Uint32) weapon->stats->level );
					weapon->owner = NULL;
					break;
				default: // tents, bones, etc
					weapon->lifetime = 800 + stats->level*11;
					weapon->stats->level = random(stats->level)+1;
					weapon->set_difficulty((Uint32) weapon->stats->level);
					break;
			}
		}
		else if (order == ORDER_LIVING)
		{
			switch (family)
			{
				case FAMILY_ARCHMAGE:
				    {
				        // ArchMage gets 1/20th of 'extra'
                        // magic for more damage ...
                        float extra = stats->magicpoints / 20;
                        stats->magicpoints -= extra;
                        weapon->damage += extra; // get this in damage
				    }
					break;
				default: // do nothing
					break;
			}  // end of switch for living family
		} // end of switch for living
		return weapon;
	}

}

void walker::set_weapon_heading(walker *weapon)
{
	signed char waver;

	// Determine how much the thrown weapon can 'waver'
	waver = (signed char) ((weapon->stepsize)/2); // Absolute amount ..
	waver = (signed char) (random(waver+1) - waver/2);

	set_weapon_heading(weapon, facing(lastx, lasty), waver);  // these are from the 'owner'
}

// The heading table (walker.h), the facing and the waver given: the one table
// fire_check's test weapon and a detached test weapon read (port of the
// current game's 3d9dcdcd8).
void walker::set_weapon_heading(walker *weapon, short dir, signed char waver)
{
	short pad_x = 0, pad_y = 0;
	weapon_pad(weapon, &pad_x, &pad_y, dir);  // fire()'s pad: one table (port of the current game's 55138099)
	weapon->setxy(pad_x, pad_y);
	switch(dir)
	{
		case FACE_RIGHT:
			weapon->lastx = weapon->stepsize;
			weapon->lasty = waver;
			break;
		case FACE_LEFT:
			weapon->lastx = -weapon->stepsize;
			weapon->lasty = waver;
			break;
		case FACE_DOWN:
			weapon->lasty = weapon->stepsize;
			weapon->lastx = waver;
			break;
		case FACE_UP:
			weapon->lasty = - weapon->stepsize;
			weapon->lastx = waver;
			break;
		case FACE_UP_RIGHT:
			weapon->lastx = weapon->stepsize + waver;
			weapon->lasty = -weapon->stepsize + waver;
			break;
		case FACE_UP_LEFT:
			weapon->lastx = -weapon->stepsize - waver;
			weapon->lasty = -weapon->stepsize + waver;
			break;
		case FACE_DOWN_RIGHT:
			weapon->lasty = weapon->stepsize + waver;
			weapon->lastx = weapon->stepsize - waver;
			break;
		case FACE_DOWN_LEFT:
			weapon->lasty = weapon->stepsize + waver;
			weapon->lastx = -weapon->stepsize + waver;
			break;
	}

}

// To avoid problems with limited precision
bool float_eq(float a, float b)
{
    return (a == b || (a - 0.000001f < b && a + 0.000001f > b));
}

void draw_smallHealthBar(walker* w, viewscreen* view_buf)
{
    if(!cfg.is_on("effects", "mini_hp_bar"))
        return;
    
    if(w->query_order() != ORDER_LIVING && w->query_order() != ORDER_GENERATOR)
        return;
    
	Sint32 xscreen = (Sint32) (w->xpos - view_buf->topx + view_buf->xloc);
	Sint32 yscreen = (Sint32) (w->ypos - view_buf->topy + view_buf->yloc);
    
    
    Sint32 walkerstartx = xscreen;
    Sint32 walkerstarty = yscreen;
    Sint32 portstartx = view_buf->xloc;
    Sint32 portstarty = view_buf->yloc;
    Sint32 portendx = view_buf->endx;
    Sint32 portendy = view_buf->endy;
    
    
    SDL_Rect r = {Sint16(walkerstartx), Sint16(walkerstarty + w->sizey + 1), Uint16(w->sizex), 1};
    if(r.x < portstartx || r.x > portendx
       || r.y < portstarty || r.y > portendy)
       return;
    
    // Last hit's effect
    float last_points = w->last_hitpoints;
    float last_ratio = float(last_points)/w->stats->max_hitpoints;
    
    // Current HP
    float points = w->stats->hitpoints;
    float ratio = float(points)/w->stats->max_hitpoints;
    
    char whatcolor;
    
    if (float_eq(points, w->stats->max_hitpoints))
        whatcolor = MAX_HP_COLOR;
    else if ( (points * 3) < w->stats->max_hitpoints)
        whatcolor = LOW_HP_COLOR;
    else if ( (points * 3 / 2) < w->stats->max_hitpoints)
        whatcolor = MID_HP_COLOR;
    else if (points < w->stats->max_hitpoints)
        whatcolor = LIGHT_GREEN;//HIGH_HP_COLOR;
    else 
        whatcolor = ORANGE_START;
    
    if(ratio >= 0.0f)
    {
        if(ratio < 0.95f)
        {
            Uint16 max_w = r.w;
            
            if(w->last_hitpoints > w->stats->hitpoints && last_ratio <= 1.0f)
                myscreen->draw_box(r.x, r.y, r.x + r.w*last_ratio, r.y + r.h, 53, 1);
                
            myscreen->draw_box(r.x, r.y, r.x + r.w*ratio, r.y + r.h, whatcolor, 1);
            myscreen->draw_box(r.x-1, r.y-1, r.x + max_w+1, r.y + r.h+1, BLACK, 0);
        }
    }
}


walker::DamageNumber::DamageNumber(float x, float y, float value, unsigned char color)
    : x(x), y(y), t(1.0f), value(value), color(color)
{}

void walker::DamageNumber::draw(viewscreen* view_buf)
{
	Sint32 xscreen = (Sint32) (x - view_buf->topx + view_buf->xloc);
	Sint32 yscreen = (Sint32) (y - view_buf->topy + view_buf->yloc);
	
	Uint8 alpha = 0;
	if(t >= 255)
        alpha = 255;
    else if(t >= 0)
        alpha = t*255;
    myscreen->text_normal.write_xy_center_alpha(xscreen, yscreen, color, alpha, "%.0f", value);
}

#define ATTACK_LUNGE_SIZE 5
#define HIT_RECOIL_SIZE 3

short walker::draw(viewscreen  *view_buf)
{
    // Update the drawing coords from the real position
    xpos = worldx;
    ypos = worldy;
    
	Sint32 xscreen, yscreen;

	//no need for on screen check, it will be checked at the draw level
	//and the draw level code is cleaner anyway
	//if (!this) return 0;
	if (dead)
	{
		Log("drawing a dead guy!\n");
		return 0;
	}
	//if (!bmp) {Log("No bitmap!\n"); return 0;}
	drawcycle++;

	xscreen = (Sint32) (xpos - view_buf->topx + view_buf->xloc);
	yscreen = (Sint32) (ypos - view_buf->topy + view_buf->yloc);
	
	if(attack_lunge > 0.0f)
    {
        xscreen += attack_lunge*ATTACK_LUNGE_SIZE*cos(attack_lunge_angle);
        yscreen += attack_lunge*ATTACK_LUNGE_SIZE*sin(attack_lunge_angle);
    }
    
	if(hit_recoil > 0.0f)
    {
        xscreen += hit_recoil*HIT_RECOIL_SIZE*cos(hit_recoil_angle);
        yscreen += hit_recoil*HIT_RECOIL_SIZE*sin(hit_recoil_angle);
    }

	if (stats->query_bit_flags( BIT_NAMED ) || invisibility_left || flight_left || invulnerable_left)
	{
		if (outline == OUTLINE_INVULNERABLE)
		{
			if      (flight_left)
				outline = OUTLINE_FLYING;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;

			if (outline != OUTLINE_NAMED)
				if (invisibility_left)
					outline = OUTLINE_INVISIBLE;
		}
		else if (outline == OUTLINE_FLYING)
		{
			//if      (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num)) outline = OUTLINE_NAMED;
			//else if (invisibility_left) outline = OUTLINE_INVISIBLE;
			//else if (invulnerable_left) outline = OUTLINE_INVULNERABLE;

			if (view_buf->control)
				if      (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;

			if (outline != OUTLINE_NAMED)
			{
				if (invisibility_left)
					outline = OUTLINE_INVISIBLE;
				else if (invulnerable_left)
					outline = OUTLINE_INVULNERABLE;
			}
		}
		else if (outline == OUTLINE_NAMED)
		{
			if      (invisibility_left)
				outline = OUTLINE_INVISIBLE;
			else if (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
		}
		else if (outline == OUTLINE_INVISIBLE)
		{
			if      (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;
		}
		else
		{
			if      (invisibility_left)
				outline = OUTLINE_INVISIBLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
			else if (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;
		}
	}
	else
	{
	    outline = 0;
	}
	
	if(view_buf->control != NULL)
    {
        if(outline == 0 && user != -1 && this != view_buf->control && this->team_num == view_buf->control->team_num)
            outline = OUTLINE_INVISIBLE;
    }
    
    bool should_draw_hp = true;
    int fill_mode = 0;
    int outline_style = 0;
    int invisibility_amount = 0;
    int phantom_mode = 0;
    
	if (stats->query_bit_flags(BIT_PHANTOM)) //WE ARE A PHANTOM
    {
        fill_mode = PHANTOM_MODE;
        phantom_mode = SHIFT_RANDOM;
        should_draw_hp = false;
    }
	else if (invisibility_left && view_buf->control != NULL)  //WE ARE INVISIBLE
	{
		if (this->team_num == view_buf->control->team_num)
        {
            fill_mode = INVISIBLE_MODE;
            invisibility_amount = ( invisibility_left + 10 );
            outline_style = outline;
            should_draw_hp = false;
        }
	}
	else if (stats->query_bit_flags(BIT_FORESTWALK) && 
	         myscreen->level_data.mysmoother.query_genre_x_y(xpos/GRID_SIZE, ypos/GRID_SIZE) == TYPE_TREES
	         && !stats->query_bit_flags(BIT_FLYING)
	         && (flight_left < 1) )
    {
        fill_mode = INVISIBLE_MODE;
        invisibility_amount = 1000;
        outline_style = 1;
        should_draw_hp = false;
    }
	else if (outline)    // WE HAVE SOME OUTLINE
	{
	    fill_mode = OUTLINE_MODE;
	    outline_style = outline;
	}
	
	// Draw me
	if(hurt_flash)
    {
        hurt_flash = false;
        
        myscreen->walkputbuffer_flash(xscreen, yscreen, sizex, sizey,
                                   view_buf->xloc, view_buf->yloc,
                                   view_buf->endx, view_buf->endy,
                                   bmp, query_team_color());
    }
    else
    {
        if(fill_mode == 0 && outline_style == 0)
        {
            myscreen->walkputbuffer(xscreen, yscreen, sizex, sizey,
                                   view_buf->xloc, view_buf->yloc,
                                   view_buf->endx, view_buf->endy,
                                   bmp, query_team_color());
        }
        else
        {
            myscreen->walkputbuffer( xscreen, yscreen, sizex, sizey,
                                    view_buf->xloc, view_buf->yloc,
                                    view_buf->endx, view_buf->endy,
                                    bmp, query_team_color(),
                                    fill_mode, //mode
                                    invisibility_amount, //invisibility
                                    outline_style, //outline
                                    phantom_mode); //type of phantom
        }
    }
	
	if(should_draw_hp)
        draw_smallHealthBar(this, view_buf);
	
	for(auto e = damage_numbers.begin(); e != damage_numbers.end();)
    {
        e->t -= 0.05f;
        if(e->t < 0)
        {
            e = damage_numbers.erase(e);
            continue;
        }
        
        e->y -= 1.5f;
        if(view_buf->control == this)
            e->draw(view_buf);
        e++;
    }
	
	if(debug_draw_paths)
        draw_path(view_buf);
	return 1;
}

short walker::draw_tile(viewscreen  *view_buf)
{
	Sint32 xscreen, yscreen;

	//no need for on screen check, it will be checked at the draw level
	//and the draw level code is cleaner anyway
	//if (!this) return 0;
	if (dead)
	{
		Log("drawing a dead guy!\n");
		return 0;
	}
	//if (!bmp) {Log("No bitmap!\n"); return 0;}
	drawcycle++;

	xscreen = (Sint32) (xpos - view_buf->topx + view_buf->xloc);
	yscreen = (Sint32) (ypos - view_buf->topy + view_buf->yloc);

	if (stats->query_bit_flags( BIT_NAMED ) || invisibility_left || flight_left || invulnerable_left)
	{
		if (outline == OUTLINE_INVULNERABLE)
		{
			if      (flight_left)
				outline = OUTLINE_FLYING;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;

			if (outline != OUTLINE_NAMED)
				if (invisibility_left)
					outline = OUTLINE_INVISIBLE;
		}
		else if (outline == OUTLINE_FLYING)
		{
			//if      (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num)) outline = OUTLINE_NAMED;
			//else if (invisibility_left) outline = OUTLINE_INVISIBLE;
			//else if (invulnerable_left) outline = OUTLINE_INVULNERABLE;

			if (view_buf->control)
				if      (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;

			if (outline != OUTLINE_NAMED)
			{
				if (invisibility_left)
					outline = OUTLINE_INVISIBLE;
				else if (invulnerable_left)
					outline = OUTLINE_INVULNERABLE;
			}
		}
		else if (outline == OUTLINE_NAMED)
		{
			if      (invisibility_left)
				outline = OUTLINE_INVISIBLE;
			else if (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
		}
		else if (outline == OUTLINE_INVISIBLE)
		{
			if      (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;
		}
		else
		{
			if      (invisibility_left)
				outline = OUTLINE_INVISIBLE;
			else if (flight_left)
				outline = OUTLINE_FLYING;
			else if (invulnerable_left)
				outline = OUTLINE_INVULNERABLE;
			else if (view_buf->control)
				if (stats->query_bit_flags (BIT_NAMED) && (team_num!=view_buf->control->team_num))
					outline = OUTLINE_NAMED;
		}
	}
	else
	{
	    outline = 0;
	}
	
    if(outline == 0 && user != -1 && this != view_buf->control && this->team_num == view_buf->control->team_num)
        outline = OUTLINE_INVISIBLE;

	if (stats->query_bit_flags(BIT_PHANTOM)) //WE ARE A PHANTOM
		myscreen->walkputbuffer( xscreen, yscreen, sizex, sizey,
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp, query_team_color(),
		                        PHANTOM_MODE, //mode
		                        0, //invisibility
		                        0, //outline
		                        SHIFT_RANDOM); //type of phantom

	else if (invisibility_left)  //WE ARE INVISIBLE
	{
		if (this->team_num == view_buf->control->team_num)
			myscreen->walkputbuffer( xscreen, yscreen, sizex, sizey,
			                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
			                        bmp, query_team_color(),
			                        INVISIBLE_MODE,  //mode
			                        ( invisibility_left + 10 ), //invisibility
			                        outline,  //outline
			                        0 ); //type of phantom
	}
	else if (stats->query_bit_flags(BIT_FORESTWALK) && 
	         myscreen->level_data.mysmoother.query_genre_x_y(xpos/GRID_SIZE, ypos/GRID_SIZE) == TYPE_TREES
	         && !stats->query_bit_flags(BIT_FLYING)
	         && (flight_left < 1) )
		myscreen->walkputbuffer( xscreen, yscreen, sizex, sizey,
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp, query_team_color(),
		                        INVISIBLE_MODE,  //mode
		                        1000, //invisibility
		                        1,  //outline
		                        0 ); //type of phantom

	else if (outline)    // WE HAVE SOME OUTLINE
	{
		myscreen->walkputbuffer( xscreen, yscreen, sizex, sizey,
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp, query_team_color(),
		                        OUTLINE_MODE, //mode
		                        0, //invisibility
		                        outline, //outline
		                        0 ); //type of phantom
		                        
        draw_smallHealthBar(this, view_buf);
	}
	else
	{
		myscreen->walkputbuffer(xscreen, yscreen, sizex, sizey,
		                       view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                       bmp, query_team_color());
        
        draw_smallHealthBar(this, view_buf);
	}

	return 1;
}



#include "micropather.h"
using namespace micropather;

#define MAP_WIDTH 400
#define GRID_SIZE 16  // Should not really be duplicating this from screen.cpp

#define MAKE_STATE(x, y) (void*)intptr_t(((y)/GRID_SIZE)*MAP_WIDTH + ((x)/GRID_SIZE))
#define GET_STATE_X(state) (intptr_t(state)%MAP_WIDTH * GRID_SIZE)
#define GET_STATE_Y(state) (intptr_t(state)/MAP_WIDTH * GRID_SIZE)
#define ALIGN_TO_GRID(x) ((x)/GRID_SIZE * GRID_SIZE)

walker* path_walker = NULL;

class Map : public Graph
{
public:
    virtual float LeastCostEstimate( void* stateStart, void* stateEnd );
    virtual void AdjacentCost( void* state, std::vector< StateCost > *adjacent );
    virtual void  PrintStateInfo( void* state );
};

float Map::LeastCostEstimate( void* stateStart, void* stateEnd )
{
    int x1 = GET_STATE_X(stateStart);
    int y1 = GET_STATE_Y(stateStart);
    int x2 = GET_STATE_X(stateEnd);
    int y2 = GET_STATE_Y(stateEnd);
    
    return sqrtf((x2-x1)*(x2-x1) + (y2-y1)*(y2-y1));
}

// The route finder's cell test: may walker w stand with its corner on the
// corner (x, y) of a 16 px cell? The terrain's answer, the map's edge
// included. This game has no air and no stairs, so the test of a step's cell
// and the test of a diagonal's flank are the same question. (port of the
// current game's og::reach::terrain_passes, one floor)
static bool path_cell_passes(int x, int y, walker *w)
{
    // Any terrain in the way?  This checks boundaries too.
    return myscreen->query_grid_passable(x, y, w);
}

// The route finder's neighbour rule, its passability half, written once
// (port of the current game's og::reach::for_each_step, one floor): each of
// the eight neighbours of the cell whose corner is at (x1, y1), in the route
// finder's order, whose cell passes `passes`, a diagonal only when both its
// flanking cells pass it too; `emit(adj_x, adj_y, i, j)` for each. The route
// finder prices what it emits (Map::AdjacentCost); a fill of the cells a
// walker gets to walks the same steps. Draws nothing.
template <class Passes, class Emit>
static void for_each_path_step(int x1, int y1, Passes&& passes, Emit&& emit)
{
    for(int i = -1; i <= 1; i++)
    {
        for(int j = -1; j <= 1; j++)
        {
            if(i == 0 && j == 0)
                continue;
            
            int adj_x = x1+i*GRID_SIZE;
            int adj_y = y1+j*GRID_SIZE;
            
            if(!passes(adj_x, adj_y))
                continue;
            // No corner cutting (ported from the current game's #132,
            // c409e7c8; see docs/GAMEPLAY_FIXES_FROM_CLASSIC.md "Single-floor
            // pathing wedges"). A full-cell body can only make a diagonal
            // cell transition when BOTH flanking orthogonal cells are open:
            // its swept box necessarily overlaps them, so a diagonal past a
            // blocked flank is pixel-impassable at EVERY offset. Flanks are
            // tested with the same grid passability as the target. The
            // current game also skips "air" flanks for non-flyers; this game
            // has no air tiles, so that half has nothing to port. No RNG.
            if(i != 0 && j != 0)
            {
                bool flanks_open = true;
                const int flank[2][2] = {{x1 + i*GRID_SIZE, y1},
                                         {x1, y1 + j*GRID_SIZE}};
                for(int k = 0; k < 2; k++)
                {
                    if(!passes(flank[k][0], flank[k][1]))
                    {
                        flanks_open = false;
                        break;
                    }
                }
                if(!flanks_open)
                    continue;
            }
            emit(adj_x, adj_y, i, j);
        }
    }
}

void Map::AdjacentCost( void* state, std::vector< StateCost > *adjacent )
{
    int x1 = GET_STATE_X(state);
    int y1 = GET_STATE_Y(state);
    
    // The passability half (for_each_path_step, above); this half prices
    // each step it answers.
    // Gameplay Fixes BI (port of the current game's 708b27b91): for a bot
    // with the setting on (door_is_a_wall_to) a cell on which a door that
    // bars it meets its box does not stand, its own foe left out (so the
    // route of a bot whose foe is such a door ends in it); the cost below is
    // the same, so a door it can open still costs ten.
    const bool walls = door_is_a_wall_to(path_walker);
    const auto passes = [walls](int x, int y) {
        if (!path_cell_passes(x, y, path_walker))
            return false;
        return !walls || !myscreen->level_data.myobmap->door_bars_at(path_walker, (short) x, (short) y,
                                                                    path_walker->foe, path_walker->keys);
    };
    for_each_path_step(x1, y1, passes, [&](int adj_x, int adj_y, int i, int j) {
            StateCost cost;
            cost.state = MAKE_STATE(adj_x, adj_y);
            cost.cost = 0;
            
            // TODO: Make doors impassable without a key.
            // TODO: Make teleporters add another adjacent space on the other side of the teleporter.
            
            // Any moving objects in the way?
            if(myscreen->level_data.myobmap->obmap_get_list(adj_x,adj_y).size() > 0)
                cost.cost = 10;
            else
                // Nothing in the way, cost is 1 for adjacent, sqrt(2) for diagonal
                cost.cost = sqrtf(i*i + j*j);
            
            // Smoothing heuristic using cross-product.  This penalizes going away from a straight line to the goal.
            int dx1 = adj_x - ALIGN_TO_GRID(path_walker->foe->xpos);
            int dy1 = adj_y - ALIGN_TO_GRID(path_walker->foe->ypos);
            int dx2 = path_walker->xpos - ALIGN_TO_GRID(path_walker->foe->xpos);
            int dy2 = path_walker->ypos - ALIGN_TO_GRID(path_walker->foe->ypos);
            float cross = dx1*dy2 - dx2*dy1;
            cost.cost += fabs(cross)*0.01f;
            
            adjacent->push_back(cost);
    });
}

// A cell stands for this walker in a mode (walker.h).
bool walker::cell_stands(short cx, short cy, bool shut, Uint32 keys)
{
    const int x = cx*GRID_SIZE;
    const int y = cy*GRID_SIZE;
    if(!path_cell_passes(x, y, this))
        return false;
    return !shut || !myscreen->level_data.myobmap->door_bars_at(this, (short) x, (short) y, NULL, keys);
}

// The fill of the cells this walker gets to from a cell (walker.h): the
// route finder's steps (for_each_path_step) over the cells that stand.
std::vector<char> walker::reach_fill(short cx, short cy, bool shut, Uint32 keys)
{
    const int w = myscreen->level_data.grid.w;
    const int h = myscreen->level_data.grid.h;
    std::vector<char> reached((size_t) ((w > 0 && h > 0) ? w*h : 0), 0);
    if(cx < 0 || cy < 0 || cx >= w || cy >= h)
        return reached;
    // each cell is asked once in a fill: -1 not asked yet
    std::vector<signed char> stands(reached.size(), -1);
    const auto passes = [&](int x, int y) {
        if(x < 0 || y < 0 || x/GRID_SIZE >= w || y/GRID_SIZE >= h)
            return false;
        signed char& s = stands[(size_t) ((y/GRID_SIZE)*w + x/GRID_SIZE)];
        if(s < 0)
            s = cell_stands((short) (x/GRID_SIZE), (short) (y/GRID_SIZE), shut, keys) ? 1 : 0;
        return s != 0;
    };
    std::vector<int> queue;
    queue.push_back(cy*w + cx);
    reached[(size_t) (cy*w + cx)] = 1;
    for(size_t head = 0; head < queue.size(); head++)
    {
        const int c = queue[head];
        for_each_path_step((c % w)*GRID_SIZE, (c / w)*GRID_SIZE, passes, [&](int adj_x, int adj_y, int, int) {
            const int n = (adj_y/GRID_SIZE)*w + adj_x/GRID_SIZE;
            if(!reached[(size_t) n])
            {
                reached[(size_t) n] = 1;
                queue.push_back(n);
            }
        });
    }
    return reached;
}

// Gameplay Fixes BI: the start cell (walker.h; port of the current game's
// 708b27b91, og::reach Asker::start).
void walker::start_cell(short *cx, short *cy, Uint32 keys)
{
    const short ccx = xpos / GRID_SIZE;
    const short ccy = ypos / GRID_SIZE;
    *cx = ccx;
    *cy = ccy;
    if(cell_stands(ccx, ccy, true, keys) || !cell_stands(ccx, ccy, false, keys))
        return;
    const int x0 = xpos;
    const int y0 = ypos;
    const int x1 = x0 + sizex;
    const int y1 = y0 + sizey;
    int best = 0;
    for(int y = y0/GRID_SIZE; y*GRID_SIZE < y1; y++)
    {
        for(int x = x0/GRID_SIZE; x*GRID_SIZE < x1; x++)
        {
            const int right = (x1 < (x+1)*GRID_SIZE) ? x1 : (x+1)*GRID_SIZE;
            const int left = (x0 > x*GRID_SIZE) ? x0 : x*GRID_SIZE;
            const int bottom = (y1 < (y+1)*GRID_SIZE) ? y1 : (y+1)*GRID_SIZE;
            const int top = (y0 > y*GRID_SIZE) ? y0 : y*GRID_SIZE;
            const int overlap = (right - left)*(bottom - top);
            if(overlap > best && cell_stands((short) x, (short) y, true, keys))
            {
                best = overlap;
                *cx = (short) x;
                *cy = (short) y;
            }
        }
    }
}

// The approach cells of b (walker.h; port of the current game's 708b27b91,
// og::reach for_each_approach): the cells whose grown box could meet b's,
// row by row, left to right.
void walker::approach_cells(walker *b, bool shut, Uint32 keys, std::vector<std::pair<short, short> > &out)
{
    out.clear();
    const int gw = myscreen->level_data.grid.w;
    const int gh = myscreen->level_data.grid.h;
    int x0 = (b->xpos - sizex - 2*GRID_SIZE)/GRID_SIZE - 1;
    int x1 = (b->xpos + b->sizex + 2*GRID_SIZE)/GRID_SIZE + 1;
    int y0 = (b->ypos - sizey - 2*GRID_SIZE)/GRID_SIZE - 1;
    int y1 = (b->ypos + b->sizey + 2*GRID_SIZE)/GRID_SIZE + 1;
    if(x0 < 0)
        x0 = 0;
    if(y0 < 0)
        y0 = 0;
    if(x1 > gw - 1)
        x1 = gw - 1;
    if(y1 > gh - 1)
        y1 = gh - 1;
    for(int y = y0; y <= y1; y++)
    {
        for(int x = x0; x <= x1; x++)
        {
            if(::collide((short) (x*GRID_SIZE - GRID_SIZE), (short) (y*GRID_SIZE - GRID_SIZE),
                       (short) (sizex + 2*GRID_SIZE), (short) (sizey + 2*GRID_SIZE),
                       b->xpos, b->ypos, b->sizex, b->sizey) &&
               cell_stands((short) x, (short) y, shut, keys))
                out.push_back(std::make_pair((short) x, (short) y));
        }
    }
}

// The nearest approach cell reached (walker.h; port of the current game's
// 708b27b91, og::reach Asker::nearest_approach).
bool walker::nearest_approach(walker *b, short scx, short scy, bool shut, Uint32 keys, short *ocx, short *ocy)
{
    std::vector<std::pair<short, short> > cells;
    approach_cells(b, shut, keys, cells);
    if(cells.empty())
        return false;
    const std::vector<char> reached = reach_fill(scx, scy, shut, keys);
    const int gw = myscreen->level_data.grid.w;
    bool found = false;
    int best = 0;
    for(size_t k = 0; k < cells.size(); k++)
    {
        const short cx = cells[k].first;
        const short cy = cells[k].second;
        if(reached.empty() || !reached[(size_t) (cy*gw + cx)])
            continue;
        const int dist = abs(cx - scx) + abs(cy - scy);
        if(!found || dist < best)
        {
            found = true;
            best = dist;
            *ocx = cx;
            *ocy = cy;
        }
    }
    return found;
}

void Map::PrintStateInfo( void* state )
{
    int x1 = GET_STATE_X(state);
    int y1 = GET_STATE_Y(state);
    
    Log("(%d,%d)", x1, y1);
}



Map path_map;
MicroPather pather(&path_map);

void walker::find_path_to_foe()
{
    float totalCost = 0.0f;

    void* startState = MAKE_STATE(xpos, ypos);
    void* endState = MAKE_STATE(foe->xpos, foe->ypos);
    // Gameplay Fixes BI, a door a bot cannot open is a wall to it (port of the
    // current game's 708b27b91, og::reach::plan_route): a bot's route (the
    // setting on) runs from its start cell; its goal is the foe's corner
    // cell, but when the foe is not a door that bars it, the start cell
    // stands with the doors shut, and the foe's cell stands with the doors
    // open and not with them shut (only a barring door closes it), the goal
    // is the nearest approach cell of the foe the bot gets to (none: the goal
    // stays). The route finder's steps are the ones AdjacentCost answers for
    // it. The current game does not run a search that must fail; here it is
    // run and its failed flood leaves the same empty route.
    if (door_is_a_wall_to(this))
    {
        short sx = 0, sy = 0;
        start_cell(&sx, &sy, keys);
        startState = MAKE_STATE(sx*GRID_SIZE, sy*GRID_SIZE);
        const short gx = foe->xpos / GRID_SIZE;
        const short gy = foe->ypos / GRID_SIZE;
        short ax = 0, ay = 0;
        if (!door_bars(this, foe, keys) && cell_stands(sx, sy, true, keys) &&
            !cell_stands(gx, gy, true, keys) && cell_stands(gx, gy, false, keys) &&
            nearest_approach(foe, sx, sy, true, keys, &ax, &ay))
            endState = MAKE_STATE(ax*GRID_SIZE, ay*GRID_SIZE);
    }
    
    path_to_foe.clear();
    pather.Reset();  // Assume that the old paths are invalid
    path_walker = this;  // Set the walker that the path is being generated for
    pather.Solve( startState, endState, &path_to_foe, &totalCost );  // There's a result returned from this, but we don't need it.
}

void walker::follow_path_to_foe()
{
    while(path_to_foe.size() > 0)
    {
        std::vector<void*>::iterator node = path_to_foe.begin();
        void* state = *node;
        int dx = GET_STATE_X(state) - ALIGN_TO_GRID(xpos);
        int dy = GET_STATE_Y(state) - ALIGN_TO_GRID(ypos);
        // Gameplay Fixes BL (port of the current game's 4b1ad8ef9): a
        // melee-only bot whose foe is a live door
        // (statistics::walks_into_door) follows its route from its start
        // cell (start_cell, asked anew at every node): a node on that cell
        // is reached when its corner's cell is another cell (else the
        // route's first hop, back to the start cell, would walk a bot below
        // or right of its door away from it), and the door's own cell, the
        // route's last node, is not reached while its corner stands in it:
        // the step is the hop from its start cell into the door's cell,
        // which meets the door. Every other walker follows as before.
        if (statistics::walks_into_door(this, foe))
        {
            short fx = 0, fy = 0;
            start_cell(&fx, &fy, keys);
            if ((dx != 0 || dy != 0) && GET_STATE_X(state) == fx*GRID_SIZE && GET_STATE_Y(state) == fy*GRID_SIZE)
            {
                path_to_foe.erase(node);
                continue;
            }
            if (dx == 0 && dy == 0 && node + 1 == path_to_foe.end() &&
                GET_STATE_X(state)/GRID_SIZE == foe->xpos/GRID_SIZE &&
                GET_STATE_Y(state)/GRID_SIZE == foe->ypos/GRID_SIZE)
            {
                dx = (GET_STATE_X(state)/GRID_SIZE - fx)*GRID_SIZE;
                dy = (GET_STATE_Y(state)/GRID_SIZE - fy)*GRID_SIZE;
            }
        }
        
        if(dx != 0 || dy != 0)
        {
            // Normalize the deltas so walkstep can use them as stepsize factors.
            if(dx != 0)
                dx /= abs(dx);
            if(dy != 0)
                dy /= abs(dy);
            
            // Convex-corner alignment assist (ported from the current game's
            // #132, c409e7c8; see docs/GAMEPLAY_FIXES_FROM_CLASSIC.md
            // "Single-floor pathing wedges"). The node-reached test below is
            // cell-quantized (ALIGN_TO_GRID), so a node counts as reached
            // while the body still spills up to GRID_SIZE-1 px into the next
            // row/column. When the following hop is CARDINAL and the direct
            // step is pixel-blocked, walkstep's fixed NPC fallback can march
            // the walker back OUT of alignment: a deterministic 2-tick
            // oscillation at convex wall corners. In that exact shape --
            // cardinal hop, perpendicular misalignment, direct step
            // pixel-blocked -- slide toward exact alignment instead, one
            // checked pixel at a time (at most stepsize, at most the
            // misalignment). No RNG; a pure function of position.
            if((dx == 0) != (dy == 0))
            {
                int mis = (dx != 0)
                    ? ypos - ALIGN_TO_GRID(ypos)
                    : xpos - ALIGN_TO_GRID(xpos);
                if(mis > 0 &&
                   !myscreen->query_passable(xpos + float(dx)*stepsize,
                                             ypos + float(dy)*stepsize, this))
                {
                    int budget = int(stepsize);
                    if(budget > mis)
                        budget = mis;
                    bool slid = false;
                    float sx = (dx != 0) ? 0.0f : -1.0f;
                    float sy = (dx != 0) ? -1.0f : 0.0f;
                    for(int i = 0; i < budget; i++)
                    {
                        if(!myscreen->query_passable(xpos + sx, ypos + sy, this))
                            break;
                        worldmove(sx, sy);
                        slid = true;
                    }
                    if(slid)
                        break; // this tick's move went to aligning
                }
            }
            
            // Move toward there and we're done.
            walkstep(dx, dy);
            break;
        }
        
        // We already made it to this node, so remove it
        path_to_foe.erase(node);
    }
}

void walker::draw_path(viewscreen* view_buf)
{
    if(path_to_foe.size() == 0)
        return;
    
    unsigned char mycolor = query_team_color() + intptr_t(this)%5;  // Our pointer is a unique integer... but probably aligned to 4 bytes.
    
    short offsetx = view_buf->topx - view_buf->xloc - 8;
    short offsety = view_buf->topy - view_buf->yloc - 8;
    
    std::vector<void*>::iterator e = path_to_foe.begin();
    int px = GET_STATE_X(*e) - offsetx;
    int py = GET_STATE_Y(*e) - offsety;
    while(e != path_to_foe.end())
    {
        int x1 = GET_STATE_X(*e) - offsetx;
        int y1 = GET_STATE_Y(*e) - offsety;
        
        myscreen->draw_line(px, py, x1, y1, mycolor);
        myscreen->fastbox_outline(x1-1, y1-1, 2, 2, mycolor);
        e++;
        px = x1;
        py = y1;
    }
}

short walker::act()
{
	short temp;

	// Make sure everyone we're pointing to is valid
	if (foe && foe->dead)
		foe = NULL;
	if (leader && leader->dead)
		leader = NULL;
	if (owner && owner->dead)
		owner = NULL;

	collide_ob = NULL; // always start with no collison..

	// Complete previous animations (like firing)
	if (ani_type != ANI_WALK)
		return animate();

	// Are we frozen?
	if (stats->frozen_delay)
	{
		stats->frozen_delay--;
		return 1;
	}

	if (busy > 0)
		busy--; // This allows busy to be our FIRING delay.
	// Find new action

	// Turn if you want to
	//  if (curdir != enddir && query_order() == ORDER_LIVING)
	//       return turn(enddir);


	// No actions for us if we are ACT_CONTROL!
	//  if (act_type == ACT_CONTROL)
	//              stats->clear_command();


	// Are we performing some action?
	if (stats->has_commands())
	{
		temp = stats->do_command();
		if (temp)
			return 1;
	}
	
	if(attack_lunge > 0.0f)
    {
        attack_lunge -= 0.4f;
        if(attack_lunge < 0.0f)
            attack_lunge = 0.0f;
    }
	
	if(hit_recoil > 0.0f)
    {
        hit_recoil -= 0.6f;
        if(hit_recoil < 0.0f)
            hit_recoil = 0.0f;
    }
	
	switch (act_type)
	{
			// We are the control character
		case ACT_CONTROL:
			{
				return 1;

				//break;
			}
			// We are a generator
		case ACT_GENERATE:
			{
				act_generate();
				break;
			}
			// We are a weapon
		case ACT_FIRE:
			{
				act_fire();
				return 1;
				//break;
			}
		case ACT_GUARD:
			{
				act_guard();
				break;
			}
		case ACT_DIE:
			{
				this->dead = 1;
				return 1;
			}
			// We are randomly walking toward enemy
		case ACT_RANDOM:
			{
				if (!random(4) )
				{
					if (!random(20))   // a 1 in 4 then 1 in 20 chance of rand walk
					{
						if (!special())
							stats->try_command(COMMAND_WALK, random(30),
							                   random(3)-1, random(3)-1);
						return 1;
					}
					act_random(); //1 in 4 followed by 19 in 20 of doing this
				}
				else    //3 of 4 times
				{
					if (!foe)
					{
						foe = myscreen->find_far_foe(this);
					}
					if (foe)
						//stats->try_command(COMMAND_SEARCH, 60, 0, 0);
						stats->try_command(COMMAND_SEARCH, 500, 0, 0);
					return 1;
				}
			}  // END RANDOM
			break;
		default:
			{
				Log("No act type set.\n");
				return 0;
			}
	}  // END SWITCH
	return 0;
}

short walker::set_act_type(short num)
{
	old_act_type = act_type;
	act_type = (char) num;
	return num;
}

short walker::restore_act_type()
{
	act_type = old_act_type;
	return old_act_type;
}

short walker::query_act_type()
{
	return act_type;
}

short walker::set_old_act_type(short num)
{
	old_act_type = (char) num;
	return num;
}

short walker::query_old_act_type()
{
	return old_act_type;
}

short walker::collide(walker  *ob)
{
	collide_ob = ob;
	return 1;
}


short get_xp_from_attack(walker* w, walker* target, float damage)
{
    float x = (w->stats->level - target->stats->level);
    // Whooo-ee!  An interpolated (quintic) polynomial to fit {{0,30},{1,25},{2,15},{3,10},{4,5},{5,2.5},{6,1.25},{7,0.5},{8,0.25},{9,-10}} for 20 damage done.
    // Being an odd order polynomial is important so it can rise to infinity leftward and fall to neg infinity rightward.
    // The factor was adjusted to make level ups happen at a good rate.
    float poly = -0.00246795*pow(x,5)+0.013243*pow(x,4)+0.223208*pow(x,3)-1.16091*pow(x,2)-5.54277*x+30.2923;
    float result = 6.0f*damage*poly/20.0f;
    if(result <= 0)
        return 0;
    
    return result;
}

short get_xp_from_kill(walker* w, walker* target)
{
    return get_xp_from_attack(w, target, 20);
}

enum ExpActionEnum {EXP_ATTACK, EXP_KILL, EXP_HEAL, EXP_TURN_UNDEAD, EXP_RAISE_SKELETON, EXP_RAISE_GHOST, EXP_RESURRECT, EXP_RESURRECT_PENALTY, EXP_PROTECTION, EXP_EAT_CORPSE};

short exp_from_action(ExpActionEnum action, walker* w, walker* target, short value)
{
    switch(action)
    {
    case EXP_ATTACK:
        // value == damage done
        {
            return get_xp_from_attack(w, target, value);
        }
    case EXP_KILL:
        {
            return get_xp_from_kill(w, target);
        }
    case EXP_HEAL:
        // value == number of hitpoints healed
        return (random(20*value)/w->stats->level);
    case EXP_TURN_UNDEAD:
        // value == number of turned undead
        return (value*3);
    case EXP_RAISE_SKELETON:
        // target == the new skeleton
        return 45;
    case EXP_RAISE_GHOST:
        // target == the new ghost
        return 60;
    case EXP_RESURRECT:
        // target == the revived guy or ghost (if it was an enemy)
        return 90;
    case EXP_RESURRECT_PENALTY:
        // target == the revived friend
        return ((target->stats->level)*(target->stats->level)*100);
    case EXP_PROTECTION:
        // target == the friend receiving the protection
        return w->stats->level;
    case EXP_EAT_CORPSE:
        // target == the remains to be eaten
        return target->stats->level*5;
    }
    return 0;
}



float get_base_damage(walker* w)
{
    float d = w->damage;
    float sqrtd = sqrtf(d);
    return d - sqrtd/2.0f + random(floor(sqrtd));
}

float get_damage_reduction(walker* w, float damage, walker* target)
{
    if(damage <= 0)
        return 0;

    // 2002 Gladiator: `tempdamage -= random(armor)`, a uniform roll on
    // 0..armor-1 (random(0) and random(1) both give 0), floored at zero
    // damage. The 2013 port replaced the roll with a flat armor/2 as "the
    // same average value" -- true only while armor/2 stays below damage-1;
    // past that its clamp, "// Always do at least 1 damage" in Jonathan
    // Dearborn's 2013 words, turned every high-armor target into a
    // one-point sponge. This is the exact
    // expectation of the 2002 roll for every armor value: with
    // k = min(armor, ceil(damage)) roll values that still leave damage,
    // E[max(0, d - r)] = (k*d - k(k-1)/2) / armor. Mirrors the branch's
    // compute_damage_reduction (src/core/combat_math.cpp) operation for
    // operation; keep them identical or the goldens move.
    const float a = floorf(target->stats->armor);
    if(a < 1.0f)
        return 0;
    const float k = (ceilf(damage) < a) ? ceilf(damage) : a;
    const float expected = (k * damage - k * (k - 1.0f) / 2.0f) / a;
    return damage - expected;
}


void walker::do_heal_effects(walker* healer, walker* target, short amount)
{
    if(!cfg.is_on("effects", "heal_numbers"))
        return;
    
    if(healer)
        healer->damage_numbers.push_back(DamageNumber(target->xpos + target->sizex/2, target->ypos, amount, 56));
	target->damage_numbers.push_back(DamageNumber(target->xpos + target->sizex/2, target->ypos, amount, 56));
}

void walker::do_hit_effects(walker* attacker, walker* target, short tempdamage)
{
    if(cfg.is_on("effects", "damage_numbers"))
    {
        // Orange numbers for the attacker to see
        if(attacker)
            attacker->damage_numbers.push_back(DamageNumber(target->xpos + target->sizex/2, target->ypos, tempdamage, 235));
        // RED numbers for the target to see
        target->damage_numbers.push_back(DamageNumber(target->xpos + target->sizex/2, target->ypos, tempdamage, RED));
    }
	if (target->stats->hitpoints < 0)
		tempdamage += target->stats->hitpoints;
    
    if(cfg.is_on("effects", "hit_anim"))
    {
        // Create hit effect
        if(query_order() != ORDER_FX || query_family() == FAMILY_KNIFE_BACK)
        {
           walker* newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_HIT);
            if (newob)
            {
                newob->owner = target;
                newob->team_num = team_num;
                newob->stats->level = 1;
                newob->damage = 0;
                newob->ani_type = 1 + rand()%3;
                if(attacker == this)
                {
                    newob->center_on(target);
                }
                else
                {
                    // A projectile
                    newob->center_on(this);  // Make the hit effect start at the projectile position
                    // Then move it a little closer to its target (average)
                    newob->setworldxy((target->worldx + target->sizex/2 + newob->worldx)/2, (target->worldy + target->sizey/2 + newob->worldy)/2);
                }
            }
        }
    }
    
    if(tempdamage > 0)
    {
        if(cfg.is_on("effects", "hit_flash"))
            target->hurt_flash = true;
        
        if(cfg.is_on("effects", "hit_recoil"))
        {
            if(target->query_order() == ORDER_LIVING)
            {
                target->hit_recoil = 1.0f;
                target->hit_recoil_angle = atan2(target->ypos + target->sizey/2 - ypos - sizey/2, target->xpos + target->sizex/2 - xpos - sizex/2);
            }
        }
    }
}

void walker::do_combat_damage(walker* attacker, walker* target, short tempdamage)
{
	// Record damage done for records ..
	if (attacker && attacker->myguy && target->query_order() == ORDER_LIVING)  // hit a living
    {
		attacker->myguy->total_damage += tempdamage;
		attacker->myguy->scen_damage += tempdamage;
    }
    
	// Deal the damage
	target->last_hitpoints = target->stats->hitpoints;
	target->stats->hitpoints -= tempdamage;
	
	do_hit_effects(attacker, target, tempdamage);
	
	if (target->stats->hitpoints < 0)
		tempdamage += target->stats->hitpoints;
    
    // Delay HP regeneration
    if(tempdamage > 0)
        target->regen_delay = 50;
    
    if(target->myguy != NULL)
    {
        target->myguy->scen_damage_taken += tempdamage;
        if(target->myguy->scen_min_hp > target->stats->hitpoints)
            target->myguy->scen_min_hp = target->stats->hitpoints;
    }
}

// The current game's award_score rule (src/gameplay/walker_combat.cpp,
// is_valid_score_team), for the setting-on payments of Gameplay Fixes AZ
// (port of 497a97652): a team the score table has no entry for is paid
// nothing. Off, walker::attack keeps the classic statements, which pay
// m_score[team_num] unchecked.
static void pay_side_score(short side, Uint32 points)
{
	const size_t score_teams = sizeof(myscreen->save_data.m_score) / sizeof(myscreen->save_data.m_score[0]);
	if (side >= 0 && (size_t) side < score_teams)
		myscreen->save_data.m_score[side] += points;
}

short walker::attack(walker  *target)
{
	walker  *blood; // temporary stain
	walker *headguy; // guy at top of chain..
	short playerteam = -1;
	char message[80];
	float tempdamage = get_base_damage(this);
	short getscore=0;
	char targetorder = target->query_order();
	char targetfamily= target->query_family();
	walker *attacker; // us or our owner ..
	static short tom = 0;

	if (target && target->dead)
		return 0;

	//if ( (targetorder == ORDER_LIVING && is_friendly(target) ) ||
	if ( is_friendly(target) || (targetorder == ORDER_TREASURE) )
		return 0;

	if (target->stats->query_bit_flags(BIT_INVINCIBLE) ||
	        target->invulnerable_left != 0 )
		return 0;

	if (order != ORDER_LIVING && owner)
		attacker = owner;
	else
		attacker = this;

	// who's the top on our chain (ie, weapon->summoned->mage)
	headguy = this;
	while (headguy->owner && (headguy->owner != headguy) && !headguy->charmed_head() )
		headguy = headguy->owner;

	// Score and kill semantics follow the actual attacker's team. The legacy
	// red-only checks made non-red company heroes deal damage without normal
	// projectile score, and treated their red victims as friendly deaths.
	// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ,
	// #502, #533): with the setting on a blow's side is the colour the hitter
	// fights for (its own; a rider's, its walker's now), read once here as the
	// blow lands: the score gate's colour half, the "another team" tests and
	// every payment read it; the gate's hero half still asks the head's record.
	playerteam = myscreen->gameplay_fixes ? fights_for_team() : headguy->team_num;
	if (headguy->myguy != NULL ||
	    playerteam == myscreen->save_data.my_team)
	{
		getscore = 1;
	}

	if (headguy->myguy && headguy->user == 0 && order == ORDER_WEAPON)
		tom++;

	// Modify attack value based on things like magical attacks, etc.
	switch (targetorder) // generally going to be livings..
	{
		case ORDER_LIVING:
			// Hit a living target, so we get credit for a hit
			if (attacker->myguy)
            {
				attacker->myguy->total_hits++;
				attacker->myguy->scen_hits++;
            }

			switch (targetfamily)
			{
				case FAMILY_SLIME:        // Slimes are hurt MORE by
				case FAMILY_SMALL_SLIME:  // magical or fire weapons
				case FAMILY_MEDIUM_SLIME:
					if (stats->query_bit_flags(BIT_MAGICAL))
						tempdamage *= 2; // twice as susceptible to magic..
					break;  // end of slimes
				case FAMILY_BARBARIAN:              // Barbarians get LESS damaged
					if (stats->query_bit_flags(BIT_MAGICAL)) // by magical attacks
						tempdamage /= 2;
					break;
				default:
					break; // do nothing in default living case
			} // end of living target case
			break; // end of living
		default:
			// We hit something, but it wasn't living, so don't count
			// as a shot, OR as a hit ..
			if (attacker->myguy)
            {
				attacker->myguy->total_shots--; // since we already counted it
				attacker->myguy->scen_shots--;
            }
			break;
	} // end of checking orders

	tempdamage -= get_damage_reduction(attacker, tempdamage, target);
	if (tempdamage < 0)
		tempdamage = 0;
    
    const short tempdamage_i = (tempdamage <= 0) ? (short)0 : (short)floorf(tempdamage + 0.5f);
    do_combat_damage(attacker, target, tempdamage_i);

    // Base exp from attack damage
	short newexp = exp_from_action(EXP_ATTACK, this, target, tempdamage_i);

	// Set our target to fighting our owner
	//in the case of our weapon hit something
	if (order != ORDER_LIVING && owner)
	{
		// port of the current game's 3fe15190e and d8a7f6b32 (Gameplay Fixes
		// BF): with the setting on a blow that lands on a door (anyone's shot,
		// blast or spell) names no foe: a bot leaves a door alone, and a door
		// that already is the owner's foe (a level script or a mod named it)
		// stays its foe, as nothing names another. The door still takes the
		// blow. A fighter, a tent, a grown tree and a golem are made the
		// owner's foe as before; with the setting off whatever the blow lands
		// on is (classic).
		if (!myscreen->gameplay_fixes || !target->is_door())
			owner->foe = target;
		target->stats->hit_response(owner);
		if (headguy->myguy)
		{
            headguy->myguy->exp += newexp;
		}
	}
	else  //melee combat, set target to hit_response to us
	{
		target->stats->hit_response(this);
		if (myguy)
		{
            myguy->exp += newexp;
            if (getscore)
            {
                // port of the current game's 497a97652 (Gameplay Fixes AZ): with the setting on the blow's side above is paid
                if (myscreen->gameplay_fixes)
                    pay_side_score(playerteam, tempdamage_i + target->stats->level);
                else
                    myscreen->save_data.m_score[team_num] += tempdamage_i + target->stats->level;
            }
		}
	}

	if (order == ORDER_WEAPON)
	{
		stats->hitpoints -= tempdamage_i;
		damage--;
		if (stats->hitpoints <= 0)
		{
			if (!stats->query_bit_flags(BIT_IMMORTAL))
				dead = 1;
			death();
		}
		//special effects
		switch (query_family())
		{
			case FAMILY_SPRINKLE:   // Faerie's fire freezes foes :)
				if (targetorder == ORDER_LIVING)
				{
					if (target->myguy)
						target->stats->frozen_delay =
						    random(FAERIE_FREEZE_TIME + (owner->stats->level*2) -
						           (target->myguy->constitution/21) );
					else
						target->stats->frozen_delay =
						    random (FAERIE_FREEZE_TIME + (owner->stats->level*2) );
					if (target->stats->frozen_delay < 0)
						target->stats->frozen_delay = 0;
				}
				break;
			default :
				break;
		}

	}

	// Positive score for hurting enemies, negative for us
	if (owner &&
	        (targetorder != ORDER_WEAPON) ) // are we still alive?
	{
		if (playerteam != target->team_num)
		{
			if (getscore)
			{
				// port of the current game's 497a97652 (Gameplay Fixes AZ): with the setting on the blow's side above is paid
				if (myscreen->gameplay_fixes)
					pay_side_score(playerteam, tempdamage_i + target->stats->level);
				else
					myscreen->save_data.m_score[team_num] += tempdamage_i + target->stats->level; // / 2;
			}
			// port of the current game's c887e03a (Gameplay Fixes AW, #494): with
			// the setting on only a summoned living's blow pays its hero here;
			// the owner arm above already paid every owned hitter that is not
			// a living (a shot, a bomb's blast, a cloud, a magic shield), so an
			// owned effect's blow no longer pays its hero twice. Off, as always.
			if ((myscreen->gameplay_fixes ? order == ORDER_LIVING : order != ORDER_WEAPON) && headguy->myguy)
				headguy->myguy->exp += newexp;
		}
	}

	if (target->stats->hitpoints <= 0)
	{
		if (targetorder == ORDER_LIVING)
		{
			if (playerteam > -1)
			{
				// port of the current game's 497a97652 (Gameplay Fixes AZ): with the
				// setting on a death whose person behind the blow is the victim (a
				// blast that kills its own charmed thrower) takes the same-team arm
				// below: no kill, no kill experience, no kill score.
				if (playerteam != target->team_num && (!myscreen->gameplay_fixes || headguy != target))
				{
					if (headguy->myguy)  // headguy can == this
					{
						headguy->myguy->exp += newexp + exp_from_action(EXP_KILL, this, target, 0);
						headguy->myguy->kills++;
						headguy->myguy->scen_kills++;
						headguy->myguy->level_kills += target->stats->level;
					}
					//else if (myguy)
					//{
					//  myguy->exp += newexp + (8 * target->stats->level);
					//  myguy->kills++;
					//  myguy->level_kills += target->stats->level;
					//}
					if (getscore)
					{
						// port of the current game's 497a97652 (Gameplay Fixes AZ): with the setting on the blow's side above is paid
						if (myscreen->gameplay_fixes)
							pay_side_score(playerteam, tempdamage_i + (10 * target->stats->level));
						else
							myscreen->save_data.m_score[team_num] += tempdamage_i + (10 * target->stats->level);
					}
					// If named, alert us of the enemy's death
					// This arm is selected by the KILLER's team (`playerteam`,
					// set at the top: headguy's colour, with the setting on the
					// colour the hitter fights for), so an enemy killing one of
					// the player's OWN named NPCs lands here too -- and used to
					// be announced as an "ENEMY DEATH". Classic hardcoded
					// `playerteam = 0`, i.e. it compared the victim against the
					// PLAYER's team, and reported a player-team victim with the
					// same-team arm's plain "<name> DIED!" text. Pick the
					// wording off the same comparison classic made; a victim on
					// neither team is still an enemy, so that text is unchanged.
					if (strlen(target->stats->name) && !(target->lifetime)
					        && (!target->owner) ) // do we have an NPC name?
					{
						if (myscreen->save_data.my_team != target->team_num)
							sprintf(message, "ENEMY DEATH: %s DIED!", target->stats->name);
						else
							sprintf(message, "%s DIED!", target->stats->name);
						myscreen->viewob[0]->set_display_text(message, STANDARD_TEXT_TIME);
					}
					if(remaining_foes(myscreen, this) == 1)  // This is the last foe
					{
						sprintf(message, "All foes defeated!");
						myscreen->viewob[0]->set_display_text(message, STANDARD_TEXT_TIME);
					}
				}
				else
				{
					// Alert us of the death
					if ( (target->owner || target->lifetime) // summoned?
					        && (strlen(target->stats->name) ) ) // and have name
						sprintf(message, "%s Dispelled!", target->stats->name);
					else if (strlen(target->stats->name)) // do we have an NPC name?
						sprintf(message, "%s DIED!", target->stats->name);
					else if (target->myguy && strlen(target->myguy->name) )
						sprintf(message, "%s Died!", target->myguy->name);
					else
						switch (target->query_family())
						{
							case FAMILY_SOLDIER:
								strcpy(message, "SOLDIER SLAIN");
								break;
							case FAMILY_ARCHER:
								strcpy(message, "ARCHER DIED");
								break;
							case FAMILY_THIEF:
								strcpy(message, "THIEF KILLED");
								break;
							case FAMILY_ELF:
								strcpy(message, "ELF KILLED");
								break;
							case FAMILY_MAGE:
								strcpy(message, "MAGE DIED");
								break;
							case FAMILY_SKELETON:
								strcpy(message, "SKELETON CRUMBLED");
								break;
							case FAMILY_CLERIC:
								strcpy(message, "CLERIC DIED");
								break;
							case FAMILY_FIREELEMENTAL:
								strcpy(message, "FIRE ELEMENTAL EXTINGUISHED");
								break;
							case FAMILY_FAERIE:
								strcpy(message, "FAERIE POPPED");
								break;
							case FAMILY_SMALL_SLIME:
							case FAMILY_MEDIUM_SLIME:
							case FAMILY_SLIME:
								strcpy(message, "SLIME DESTROYED");
								break;
							case FAMILY_GHOST:
								strcpy(message, "GHOST VANISHED");
								break;
							case FAMILY_DRUID:
								strcpy(message,"DRUID VANQUISHED");
								break;
							case FAMILY_ORC:
								strcpy(message,"ORC DIED");
								break;
							default :
								strcpy(message, "SOMEONE DIED");
								break;
						}
					myscreen->viewob[0]->set_display_text(message, STANDARD_TEXT_TIME);
				}
			}

			/* Blood splats at death */
			// Make temporary stain:
			blood = myscreen->level_data.add_ob(ORDER_WEAPON, FAMILY_BLOOD);
			blood->team_num = target->team_num;
			blood->ani_type = ANI_GROW;
			blood->ignore = 1; // so that we can be walked over .. ?
			blood->setxy(target->xpos,target->ypos);
		}
		if (on_screen() && targetorder == ORDER_LIVING)
		{
			if (random(2))
				myscreen->soundp->play_sound(SOUND_DIE1);
			else
				myscreen->soundp->play_sound(SOUND_DIE2);
		}

		target->dead = 1;
		target->death(); // any special effect upon death ..
	}
	collide_ob = NULL;

	return 1;
}

short walker::animate()
{
	walker  * newob;

	if (!ani)
		return 0;

	int dir_index = (int) (unsigned char) curdir;
	if (dir_index < 0 || dir_index >= NUM_FACINGS)
		dir_index = 0;
	int type_index = (int) ani_type;
	if (type_index < ANI_WALK || type_index > ANI_SLIME_SPLIT)
	{
		type_index = ANI_WALK;
		ani_type = ANI_WALK;
		cycle = 0;
	}

	const signed char* seq = ani[dir_index + type_index*NUM_FACINGS];
	if (!seq)
	{
		ani_type = ANI_WALK;
		cycle = 0;
		return 0;
	}

	int seq_len = 0;
	while (seq_len < 128 && seq[seq_len] != -1)
		seq_len++;
	if (seq_len <= 0 || seq_len >= 128)
	{
		ani_type = ANI_WALK;
		cycle = 0;
		return 0;
	}

	int c = (int) cycle;
	if (c < 0)
		c = 0;

	bool at_end;
	if (c >= seq_len)
	{
		at_end = true;
		cycle = 0;
	}
	else
	{
		set_frame(seq[c]);
		c++;
		at_end = (c >= seq_len);
		cycle = (signed char) c;
	}

	if (at_end)
	{
		//          if (ani_type == ANI_ATTACK &&
		//                        query_order() == ORDER_LIVING)
		if (ani_type == ANI_ATTACK)
		{
			fire();
			ani_type = ANI_WALK;
			cycle = 0;
			return 1;
		}
		// finished teleport out sequence
		//          if (ani_type == ANI_SKEL_GROW && family == FAMILY_SKELETON)
		if (ani_type == ANI_SKEL_GROW && query_type(ORDER_LIVING, FAMILY_SKELETON))
		{
			ani_type = ANI_WALK;
			cycle = 0;
			return 1;
		}
		if (ani_type == ANI_TELE_OUT && order == ORDER_LIVING)
		{
			if (family == FAMILY_MAGE || family==FAMILY_ARCHMAGE)
			{
				ani_type = ANI_TELE_IN;
				cycle = 0;
				teleport();
				return 1;
			}
			else if (family == FAMILY_SKELETON)
			{
				ani_type = ANI_TELE_IN;
				cycle = 0;
				teleport_ranged(stats->level*18);
				return 1;
			}
			else
			{
				ani_type = ANI_WALK;
				cycle = 0;
				return 0;
			}
		}
		// Were we a slime who just split?
		if (ani_type == ANI_SLIME_SPLIT && order == ORDER_LIVING)
		{
			ani_type = ANI_WALK;
			cycle = 0;
			// First, shrink (and move) normal guy ..
			transform_to(ORDER_LIVING, FAMILY_SMALL_SLIME);
			setxy(xpos-10, ypos+10); // diagonal 'down left' of normal

			// Create a new small slime ..
			newob = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_SMALL_SLIME);
			newob->setxy(xpos+12, ypos-12);
			// Transfer stats/etc. across to new guy ..
			//stats->magicpoints -= stats->special_cost[0];
			transfer_stats(newob);
			if (newob->myguy && newob->myguy->exp < (1000*stats->level) )
			{
				delete newob->myguy;  // can't be 'sustained' if too low
				newob->myguy = NULL;
				strcpy(newob->stats->name, "SLIME"); // generic name
				newob->stats->level = calculate_level(myguy->exp/2);
			}
			else if (newob->myguy) // split our experience
			{
				Uint32 exp = myguy->exp / 2;
				
				short newlevel = calculate_level(exp);
				// Downgrade us and the copy
				myguy->upgrade_to_level(newlevel);
				myguy->update_derived_stats(this);
				myguy->exp = exp;
				
				newob->myguy->upgrade_to_level(newlevel);
				newob->myguy->update_derived_stats(newob);
				newob->myguy->exp = exp;
			}

			newob->team_num = team_num;
			newob->foe = foe;
			newob->leader = leader;
			return 1;
		}

		ani_type = ANI_WALK;
		cycle = 0;
	}
	return 1;
}

short walker::set_order_family(char neworder, char newfamily)
{
	order = neworder;
	family = newfamily;
	return 1;
}

walker  *walker::create_weapon()
{
	walker  *weapon;
	short weapon_type;


	// Special case for generators
	if (query_order() == ORDER_GENERATOR)
	{
		weapon = myscreen->level_data.add_ob(ORDER_LIVING, (char) default_weapon);
		weapon->team_num = team_num;
		weapon->owner = this;
		// A12b: no set_difficulty here. fire()'s ORDER_GENERATOR branch rolls
		// the spawn's real level and applies set_difficulty once; this call
		// ALSO applied it here at the generator's own level, so every spawn
		// compounded two additive hp/regen boosts and a squared difficulty
		// multiplier. Ported from the current game's create_weapon (c409e7c8).
		return weapon;
	}
	// Normally, only livings fire
	weapon_type = current_weapon;

	weapon = myscreen->level_data.add_ob(ORDER_WEAPON, (char) weapon_type);
	configure_weapon_profile(weapon, lastx, lasty);

	if (query_family() == FAMILY_CLERIC)
	{
		weapon->ani_type = ANI_GLOWGROW;
		weapon->lifetime += (stats->level * 110);
	}
	//  if (query_family() == FAMILY_DRUID)
	//       weapon->ani_type = ANI_GROW;
	//duhhhh he's not using this as his normal weapon
	return weapon;
}

// The profile create_weapon gives a shot (walker.h; port of the current
// game's configure_weapon_profile_base): moved out of create_weapon, the
// same statements in the same order.
void walker::configure_weapon_profile(walker *weapon, float heading_x, float heading_y)
{
	weapon->team_num = team_num;
	weapon->owner = this;
	weapon->set_difficulty(stats->level);
	weapon->damage = (weapon->damage * (stats->level+3))/4;
	if (myguy)
	{
		weapon->lineofsight += (myguy->strength / 23) + (myguy->dexterity / 31);
		weapon->damage += (myguy->strength / 7.0f);
	}
	else
	{
		weapon->damage *= stats->level;
	}
	weapon->lineofsight += (stats->level / 3);
	switch ( facing(heading_x, heading_y) ) // make 'circular' ranges
	{
		case FACE_UP:
		case FACE_RIGHT:
		case FACE_DOWN:
		case FACE_LEFT:
			// this will multiply by 1.207 ..
			weapon->lineofsight *= 309;
			weapon->lineofsight /= 256; // = 1.207 for circular range
			// this will multiply by 1.414
			weapon->stepsize *= 362;
			weapon->stepsize /= 256;
			break;
		default :
			break;
	}
}

// The detached test weapon of this walker's current weapon (walker.h; port of
// the current game's walker::unhooked_weapon): built as fire_pad_answer
// builds its detached weapon, from the loader's picture and set_walker, but as
// the weapon class add_ob makes, so that it walks as a shot walks; then the
// profile alone, never the family's own part. Nothing is drawn: a detached
// walker rolls no path cadence and set_difficulty draws nothing.
walker *walker::unhooked_weapon(float heading_x, float heading_y)
{
	if (query_order() != ORDER_LIVING || !myscreen)
		return NULL;
	loader *ld = myscreen->level_data.myloader;
	const char fam = (char) current_weapon;  // the family add_ob is given
	if (!ld || !ld->graphics[PIX(ORDER_WEAPON, fam)].valid())
		return NULL;
	// loader::create_walker's statements, the probe built detached
	walker *weapon = new weap(ld->graphics[PIX(ORDER_WEAPON, fam)], true);
	weapon->stats->hitpoints = ld->hitpoints[PIX(ORDER_WEAPON, fam)];
	weapon->stats->max_hitpoints = ld->hitpoints[PIX(ORDER_WEAPON, fam)];
	weapon->stats->special_cost[0] = 0; // shouldn't be used
	weapon->stats->weapon_cost = 1; // default value
	ld->set_walker(weapon, ORDER_WEAPON, fam);
	configure_weapon_profile(weapon, heading_x, heading_y);
	return weapon;
}

short walker::query_next_to()
{
	short newx, newy;

	newx = xpos;
	newy = ypos;

	if (lastx > 0)
		newx += sizex;
	else if (lastx < 0)
		newx += -sizex;
	if (lasty > 0)
		newy += sizey;
	else //if (lasty < 0)
		newy += -sizey;

	if (!myscreen->query_object_passable(newx, newy, this))
	{
		return 1;
	}
	else
	{
		return 0;
	}
}

short walker::special()
{
	walker  * newob;
	weap * fireob;
	walker  * alive, *tempwalk;
	short tempx, tempy;
	short i, j;
	short targetx, targety;
	Uint32 distance;
	short howmany;
	short didheal;
	short generic, generic2 = 0;
	char message[80], tempstr[80];
	short person;

	special_charged = false; // port of the current game's a202cb8a

	// Are we somehow dead already?
	if (dead)
	{
		Log("Dead guy doing special!\n");
		return 0;
	}

	// Do we have a stats object? If not, freak out and exit :)
	if (!stats)
	{
		Log("Special with no stats\n");
		return 0;
	}

	// Do we have enough for our special ability?
	if (stats->magicpoints < stats->special_cost[(int)current_special])
		return 0;

	if (query_order() != ORDER_LIVING)
	{
		return 0;
	}
	switch (query_family())
	{
		case FAMILY_ARCHER:
			switch(current_special)
			{
				case 1: // fire arrows
					tempx = lastx;
					tempy = lasty;
					curdir = -1;
					lastx = 0;
					lasty = 0;
					stats->magicpoints += (8*stats->weapon_cost);
					stats->add_command(COMMAND_SET_WEAPON, 1, FAMILY_FIRE_ARROW, 0);
					stats->add_command(COMMAND_QUICK_FIRE, 1, 0, -1);
					stats->add_command(COMMAND_QUICK_FIRE, 1, 1, -1);
					stats->add_command(COMMAND_QUICK_FIRE, 1, 1, 0);
					stats->add_command(COMMAND_QUICK_FIRE, 1, 1, 1);
					stats->add_command(COMMAND_QUICK_FIRE, 1, 0, 1);
					stats->add_command(COMMAND_QUICK_FIRE, 1, -1, 1);
					stats->add_command(COMMAND_QUICK_FIRE, 1, -1, 0);
					stats->add_command(COMMAND_QUICK_FIRE, 1, -1, -1);
					//                  stats->add_command(COMMAND_WALK, 1, tempx/stepsize, tempy/stepsize);
					stats->add_command(COMMAND_RESET_WEAPON, 1, 0, 0);
					break;
				case 2:  // flurry of arrows
					if (myscreen->gameplay_fixes ? busy > 0 : busy != 0)
						return 0; // port of the current game's 5c5777f8: a busy below zero is not busy (a hero's fractional fire delay leaves it there for good)
					// port of the current game's 1146c4fb (Gameplay Fixes AS, #436): a barrage at terrain refuses before it pays
					if (myscreen->gameplay_fixes && fire_pad_answer() == 1)
						return 0;
					stats->magicpoints += (3*stats->weapon_cost);
					// port of the current game's 1146c4fb (Gameplay Fixes AS, #436): a first arrow that cannot leave refuses; the three refunded shots are taken back
					if (!fire() && myscreen->gameplay_fixes)
					{
						stats->magicpoints -= (3*stats->weapon_cost);
						return 0;
					}
					fire();
					fire();
					busy += (fire_frequency * 2);
					break;
				case 3: // exploding arrows
				case 4:
				default:
					if (myscreen->gameplay_fixes ? busy > 0 : busy != 0)
						return 0; // port of the current game's 5c5777f8: a busy below zero is not busy (a hero's fractional fire delay leaves it there for good)
					// port of the current game's b6fd7eeb (Gameplay Fixes AC, #476): a cast at terrain refuses before fire() pays and draws
					if (myscreen->gameplay_fixes && fire_pad_answer(FAMILY_FIRE_ARROW) == 1) return 0;
					generic = current_weapon;
					current_weapon = FAMILY_FIRE_ARROW;
					newob = fire();
					current_weapon = generic;
					if (!newob)
						return 0; // failsafe
					newob->skip_exit = 5000; // used as a dummy variable to
					// signify exploding .. :(
					newob->stats->hitpoints = 500; // buffed arrows
					newob->damage *= 2;
					break;
			}
			break;  // end of archer
		case FAMILY_SOLDIER:
			switch (current_special)
			{
				case 1: // charge enemy
					// Gameplay Fixes U (port of the current game's 04739688): the
					// front is asked quietly, with no bump swing, busy or turn
					if (!stats->forward_blocked(myscreen->gameplay_fixes != 0))
					{
						stats->add_command(COMMAND_RUSH, 3, lastx/stepsize, lasty/stepsize);
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_CHARGE);
					}
					else
						return 0;
					break;
				case 2: // boomerang
					newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_BOOMERANG);
					newob->owner = this;
					newob->team_num = team_num;
					// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ, #502): the boomerang rides its walker and goes with him
					if (myscreen->gameplay_fixes)
						newob->rides_owner = 1;
					newob->ani_type = 1; // dummy, non-zero value
					newob->lifetime = 30 + (stats->level)*12;
					newob->stats->hitpoints += stats->level*12;
					newob->stats->max_hitpoints = newob->stats->hitpoints;
					newob->damage += stats->level*4;
					break;
				case 3: // whirlwind attack
					if (myscreen->gameplay_fixes ? busy > 0 : busy != 0)
						return 0; // can't do while attacking, etc.
					{
					// port of the current game's e6475850: the foes are found before anything is written (the search draws nothing)
					std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
					                                      32+stats->level*2, &howmany, this);
					if (myscreen->gameplay_fixes && howmany == 0)
						return 0; // port of the current game's e6475850: a spin that would hit nobody is refused for free
					busy += 8;
					tempx = lastx;
					tempy = lasty;
					curdir = -1;
					lastx = 0;
					lasty = 0;
					//stats->magicpoints += (8*stats->weapon_cost);
					stats->add_command(COMMAND_WALK, 1, 0, -1);
					stats->add_command(COMMAND_WALK, 1, 1, -1);
					stats->add_command(COMMAND_WALK, 1, 1, 0);
					stats->add_command(COMMAND_WALK, 1, 1, 1);
					stats->add_command(COMMAND_WALK, 1, 0, 1);
					stats->add_command(COMMAND_WALK, 1, -1, 1);
					stats->add_command(COMMAND_WALK, 1, -1, 0);
					stats->add_command(COMMAND_WALK, 1, -1, -1);
					
					{
                        for(auto e = newlist.begin(); e != newlist.end(); e++)
                        {
                            walker* w = *e;
                            if (w)
                            {
                                tempx = w->xpos - xpos;
                                if (tempx)
                                    tempx = tempx / (abs(tempx));
                                tempy = w->ypos - ypos;
                                if (tempy)
                                    tempy = tempy / (abs(tempy));
                                attack(w);
                                w->stats->force_command(COMMAND_WALK, 8,
                                                               tempx, tempy);
                            }
                        }
					}
					}
					break; // end of whirlwind attack
				case 4:  // Disarm opponent
					if (myscreen->gameplay_fixes ? busy > 0 : busy != 0)
						return 0; // port of the current game's 5c5777f8: a busy below zero is not busy (a hero's fractional fire delay leaves it there for good)
					// Gameplay Fixes U (port of the current game's 04739688): quietly
					if (!stats->forward_blocked(myscreen->gameplay_fixes != 0))
						return 0; // can't do this if no frontal enemy
                    
                    {
                        std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
					                                      28, &howmany, this);
                    
                        generic = 0;
                        short disarmed = 0; // port of the current game's e6475850: the foes really staggered
                        
                        for(auto e = newlist.begin(); e != newlist.end(); e++)
                        {
                            walker* w = *e;
                            if (w)
                            {
                                if (random(stats->level) >= random(w->stats->level))
                                {
                                    int penalty = 6*(stats->level -
                                                            w->stats->level + 1);
                                    // port of the current game's e6475850: a foe above the fighter's
                                    // level is not sped up by a stagger below zero, and only a real
                                    // stagger counts
                                    if (!myscreen->gameplay_fixes || penalty > 0)
                                    {
                                        w->busy += penalty;
                                        disarmed++;
                                    }
                                }
                                generic = 1; // disarmed at least one guy
                            }
                        }
                        
                        if (myscreen->gameplay_fixes && generic && !disarmed)
                        {
                            // port of the current game's 7b1dbf03: everyone in reach resisted, so the try
                            // costs half the slot's price and the usual busy
                            stats->magicpoints -= stats->special_cost[(int)current_special] / 2;
                            busy += 5;
                            return 0; // port of the current game's e6475850: DISARM refuses when nobody was staggered
                        }
                        if (generic)
                        {
                            if (on_screen())
                                myscreen->soundp->play_sound(SOUND_CHARGE);
                            if (team_num == 0 || myguy) // player's team
                                myscreen->do_notify("Fighter Disarmed Enemy!", this);
                            busy += 5;
                        }
                        else
                            return 0;
                    }
					break;
				default:
					break;
			}
			break; // end of fighter
		case FAMILY_CLERIC:
			switch (current_special)
			{
				case 1:  // heal / mystic mace
					if (!shifter_down) // then do normal heal
					{
						std::list<walker*> newlist = myscreen->find_friends_in_range(myscreen->level_data.oblist,
						          60, &howmany, this);
                        
						didheal = 0;
						if (howmany > 0) // some friends here ..
						{
						    for(auto e = newlist.begin(); e != newlist.end(); e++)
							{
								newob = *e;
								if (newob->stats->hitpoints < newob->stats->max_hitpoints &&
								        newob != this )
								{
								    // Get the cost first
									generic = stats->magicpoints/4 + random(stats->magicpoints/4);
									int cost = generic/2;
									// Add bonus healing
									generic += stats->level*5;
									if(stats->magicpoints < cost)
                                    {
                                        generic -= stats->magicpoints;
                                        cost -= stats->magicpoints;
                                    }
                                    if(generic <= 0 || cost <= 0)  // Didn't heal any for this guy
                                        break;
                                    
                                    // Do the heal
									float before = newob->stats->hitpoints; // port of the current game's 1968eec1
									newob->stats->hitpoints += generic;
									if (myscreen->gameplay_fixes && newob->stats->hitpoints > newob->stats->max_hitpoints)
									{
										// port of the current game's 1968eec1: never above full health; the
										// number shown and the reward are what really landed, the mana is
										// still spent
										newob->stats->hitpoints = newob->stats->max_hitpoints;
										generic = (short)(newob->stats->max_hitpoints - before);
									}
									stats->magicpoints -= cost;
									if (myguy)
										myguy->exp += exp_from_action(EXP_HEAL, this, newob, generic);
									didheal++;
									
                                    do_heal_effects(this, newob, generic);
								}
							}
							if (!didheal)
								return 0; // everyone was healthy; don't charge us
							else
							{
                                // Inform screen/view to print a message ..
                                if (didheal == 1)
                                    sprintf(message, "Cleric healed 1 man!");
                                else
                                    sprintf(message, "Cleric healed %d men!", didheal);
                                if (team_num == 0 || myguy) // home team
                                    myscreen->do_notify(message, this);
                                
								// Play sound ...
								if (on_screen())
									myscreen->soundp->play_sound(SOUND_HEAL);
							}  // end of did heal guys case
						}
						else // no friends, so don't charge us
							return 0;
						break;
					}  // end of normal heal
					else  // else do mystic mace
					{
						// First do legality checks:

						// Can't do more than 1/5 rounds
						if (busy > 0)
							return 0;

						// Do we have the int?
						if (myguy && myguy->intelligence < 50) // need 50+
						{
							if (user != -1) // only players get this
								myscreen->do_notify("50 Int required for Mystic Mace!", this);
							return 0;
						}
						if (myguy)
                        {
							myguy->total_shots++; // record that we fired/attacked
							myguy->scen_shots++;
                        }

						// All okay, let's summon!
						newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_MAGIC_SHIELD);
						if (!newob) // safety check
							return 0;
						newob->owner = this;
						newob->team_num = team_num;
						// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ, #502): the mace rides its walker and goes with him
						if (myscreen->gameplay_fixes)
							newob->rides_owner = 1;
						// a summoned weapon starts centred on its caster, at its level, as the current game's og.summon does
						newob->center_on(this);
						newob->stats->level = stats->level;
						newob->ani_type = 1; // dummy, non-zero value
						// Specify settings based on our mana ..
						generic = stats->magicpoints - stats->special_cost[(int)current_special];
						generic /= 2; // get half our excess magic

						newob->lifetime = 100 + generic;
						newob->stats->hitpoints += generic / 2;
						newob->damage += generic / 4.0f;

						// Remove those excess magic points :>
						stats->magicpoints -= generic;

						busy += 5;
						break;
					}  // end of mystic mace
				case 2:  // raise skeletons
					if (shifter_down) // turn undead, low level
					{
						if (busy > 0)
							return 0;
						if (myguy && myguy->intelligence < 60) // check for minimum req.
						{
							if ( (team_num == 0 || myguy) && on_screen() )
								myscreen->do_notify("You need 60 Int to Turn Undead", this);
							busy +=5;
							return 0;
						}
						// port of the current game's 8b4640ca: with the Gameplay Fixes setting
						// the reach is never under 60 px (the raise's own reach)
						int reach = 4*stats->level;
						if (myscreen->gameplay_fixes && reach < 60)
							reach = 60;
						// port of the current game's 7a2ff3cc: -2 (foes in reach, none undead) is refused too
						if ( (generic=turn_undead(reach, stats->level)) < 0 )
							return 0; // failed to turn undead
						if (myguy && generic)
						{
							myguy->exp += exp_from_action(EXP_TURN_UNDEAD, this, NULL, generic); // (stats->level/2));
							if (team_num == 0 || myguy)
							{
								strcpy(message, myguy->name);
								sprintf(message, "%s turned %d undead.",
								        myguy->name, generic);
								myscreen->do_notify(message, this);
							} // end of notify visually
						}
						// Play sound ...
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_HEAL);
					} // end of turn undead, low level
					else
					{
						// Gameplay Fixes T (port of the current game's d80a7faa): the
						// first stain in range whose body fits, and the body's spot
						short fixed = myscreen->gameplay_fixes;
						short spotx = 0, spoty = 0;
						if (fixed)
						{
							if (!raise_spot(60, FAMILY_SKELETON, &newob, &spotx, &spoty))
								return 0;
						}
						else
							newob = myscreen->find_nearest_blood(this);
						if (newob)
						{
							targetx = newob->xpos;
							targety = newob->ypos;
							distance = (Uint32) distance_to_ob(newob); //(targetx-xpos)*(targetx-xpos) + (targety-ypos)*(targety-ypos);
							if (fixed || (myscreen->query_passable(targetx, targety, newob) && distance < 60))
							{
								alive = do_summon(FAMILY_SKELETON, 125 + (stats->level*40) );
								if (!alive)
									return 0;
								alive->team_num = team_num;
								alive->stats->level = random(stats->level) + 1;
								alive->set_difficulty((Uint32) alive->stats->level);
								if (fixed)
									alive->setxy(spotx, spoty);
								else
									alive->setxy(newob->xpos, newob->ypos);
								alive->owner = this;
								//myscreen->remove_fx_ob(newob);
								//myscreen->remove_ob(newob, 0);
								newob->dead = 1;
								if (myguy)
									myguy->exp += exp_from_action(EXP_RAISE_SKELETON, this, alive, 0);
							} // end passable check
							else
								return 0;
						} // end if-newob check
						else
							return 0; //end of raise skeletons
					} // end of the else-check
					break;
				case 3: // Raise ghosts ..
					if (shifter_down) // turn undead, high level
					{
						if (busy > 0)
							return 0;
						if (myguy && myguy->intelligence < 60) // check for minimum req.
						{
							if ((team_num == 0 || myguy) && on_screen() )
								myscreen->do_notify("You need 60 Int to Turn Undead", this);
							busy +=5;
							return 0;
						}
						// port of the current game's 8b4640ca: with the Gameplay Fixes setting
						// the reach is never under 60 px (the raise's own reach)
						int reach = 4*stats->level;
						if (myscreen->gameplay_fixes && reach < 60)
							reach = 60;
						// port of the current game's 7a2ff3cc: -2 (foes in reach, none undead) is refused too
						if ( (generic=turn_undead(reach, stats->level)) < 0 )
							return 0; // failed to turn undead
						if (myguy && generic)
						{
							myguy->exp += exp_from_action(EXP_TURN_UNDEAD, this, NULL, generic); // (stats->level/2));
							if (team_num == 0 || myguy)
							{
								strcpy(message, myguy->name);
								sprintf(message, "%s turned %d undead.",
								        myguy->name, generic);
								myscreen->do_notify(message, this);
							} // end of notify visually
						}
						// Play sound ...
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_HEAL);
					} // end of turn undead, high level
					else
					{
						// Gameplay Fixes T (port of the current game's d80a7faa)
						short fixed = myscreen->gameplay_fixes;
						short spotx = 0, spoty = 0;
						if (fixed)
						{
							if (!raise_spot(30, FAMILY_GHOST, &newob, &spotx, &spoty))
								return 0;
						}
						else
							newob = myscreen->find_nearest_blood(this);
						if (newob)
						{
							targetx = newob->xpos;
							targety = newob->ypos;
							distance = (Uint32) distance_to_ob(newob); //(targetx-xpos)*(targetx-xpos) + (targety-ypos)*(targety-ypos);
							if (fixed || (myscreen->query_passable(targetx, targety, newob) && distance < 30))
							{
								//alive = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_SKELETON);
								alive = do_summon(FAMILY_GHOST, 150 + (stats->level*40) );
								if (!alive)
									return 0;
								alive->stats->level = random(stats->level) + 1;
								// port of the current game's eb78f11f (Gameplay Fixes AX, #495): with the
								// setting on the ghost takes our team before the difficulty scales it, so a
								// foe's ghost takes the percent as its cleric does; off, it is scaled while
								// still on team 0, which the difficulty never scales
								if (fixed)
									alive->team_num = team_num;
								alive->set_difficulty((Uint32) alive->stats->level);
								alive->team_num = team_num;
								if (fixed)
									alive->setxy(spotx, spoty);
								else
									alive->setxy(newob->xpos, newob->ypos);
								alive->owner = this;
								//myscreen->remove_fx_ob(newob);
								//myscreen->remove_ob(newob, 0);
								newob->dead = 1;
								if (myguy)
									myguy->exp += exp_from_action(EXP_RAISE_GHOST, this, alive, 0);
							} // end of passable check
							else
								return 0;
						} // end of if-newob check
						else
							return 0; // end of raise ghosts
					} // end of else check
					break;
				case 4:  // Resurrect our guys ..
				default:
				{
					// Gameplay Fixes T (port of the current game's d80a7faa): the
					// nearest usable stain still decides friend or foe
					short fixed = myscreen->gameplay_fixes;
					short spotx = 0, spoty = 0;
					if (fixed)
					{
						if (!raise_spot(30, -1, &newob, &spotx, &spoty))
							return 0;
					}
					else
						newob = myscreen->find_nearest_blood(this);
					if (newob)
					{
						targetx = newob->xpos;
						targety = newob->ypos;
						distance = distance_to_ob(newob); //(targetx-xpos)*(targetx-xpos) + (targety-ypos)*(targety-ypos);
						if (fixed || (myscreen->query_passable(targetx, targety, newob) && distance < 30))
						{
							if ( is_friendly(newob) ) // normal resurrection
							{
								alive = myscreen->level_data.add_ob(ORDER_LIVING, newob->stats->old_family);
								if(!alive)
									return 0; // failsafe
								newob->transfer_stats(alive);  // restore our old values ..
								alive->stats->hitpoints = (alive->stats->max_hitpoints)/2;
								do_heal_effects(this, alive, (alive->stats->max_hitpoints)/2);
								alive->team_num = newob->team_num;
								
								if(myguy) // take some EXP away as penalty if we're a player
								{
								    unsigned short exp_loss = exp_from_action(EXP_RESURRECT_PENALTY, this, newob, 0);
									if(myguy->exp >= exp_loss)
										myguy->exp -= exp_loss;
									else
										myguy->exp = 0;
								}
							}
							else // raise an opponent as undead
							{
								alive = do_summon(FAMILY_GHOST, 200);
								if (!alive)
									return 0;
								alive->team_num = team_num;
								alive->stats->level = random(stats->level) + 1;
								alive->set_difficulty((Uint32) alive->stats->level);
								alive->owner = this;
							}
							if (fixed)
								alive->setxy(spotx, spoty);
							else
								alive->setxy(newob->xpos, newob->ypos);
							//myscreen->remove_fx_ob(newob);
							//myscreen->remove_ob(newob, 0);
							newob->dead = 1;
							if (myguy)
								myguy->exp += exp_from_action(EXP_RESURRECT, this, alive, 0);
						} // end of passable
						else
							return 0;
					} // end of if newob
					else
						return 0; // end of ressurection
					break;
				}
			}
			break; // end of cleric
		case FAMILY_MAGE:
			switch (current_special)
			{
				case 1:  // Teleport
					if (ani_type == ANI_TELE_OUT || ani_type == ANI_TELE_IN)
						return 0;
					if (shifter_down) // leave/remove a marker
					{
						if (busy > 0)
							return 0;
						if (myguy && (myguy->intelligence < 75) )
						{
							if (user != -1) // we're a real player ..
								myscreen->do_notify("Need 75 Int for Marker!", this);
							return 0; // so as not to charge player
						}
						// Remove a marker, if present
						generic = 0; // used to check progress
						for(auto e = myscreen->level_data.oblist.begin(); e != myscreen->level_data.oblist.end(); e++)
						{
						    walker* ob = *e;
							if (ob &&
							        ob->query_order() == ORDER_FX &&
							        ob->query_family() == FAMILY_MARKER &&
							        ob->owner == this &&
							        !ob->dead
							   )
							{
								ob->dead = 1;
								ob->death();
								if ((team_num == 0 || myguy) && user!=-1)
									myscreen->do_notify("(Old Marker Removed)", this);
								busy += 8;
								break;
							}
						}
						generic = 0; // force new placement, for now
						if (!generic) // didn't remove a marker, so place one
						{
							newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_MARKER);
							if (!newob)
								return 0; // failsafe
							newob->owner = this;
							newob->center_on(this);
							if (myguy)
								newob->lifetime = myguy->intelligence / 33;
							else
								newob->lifetime = (stats->level / 4) + 1;
							newob->ani_type = ANI_SPIN; // non-walking
							if ((team_num == 0 || myguy) && user != -1)
							{
								myscreen->do_notify("Teleport Marker Placed", this);
								sprintf(message, "(%d Uses)", newob->lifetime);
								myscreen->do_notify(message, this);
							}
							busy +=8;
							// Take an extra cost for placing a marker
							generic = stats->magicpoints - stats->special_cost[(int)current_special];
							generic /= 2; // reduce our 'extra' by half
							stats->magicpoints -= generic;
						}
					} // end of put a marker
					else
					{
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_TELEPORT);
						ani_type = ANI_TELE_OUT;
						cycle = 0;
					}
					break;
				case 2:
					tempx = lastx; // store our facing
					tempy = lasty;
					// Do we have extra magic points to spend?
					generic = stats->magicpoints - stats->special_cost[(int)current_special];
					if (generic > 0)
					{
						generic = generic / 15;        // take 7% of remaining magic...
						// runaway-specials 2.12 (current game: min(spare_mp / 15, 40)):
						// the per-fireball add binds only above 660 MP; the
						// lineofsight add/3 below inherits the bound.
						if (generic > 40)
							generic = 40;
						stats->magicpoints -= generic; // and subtract this cost ...
					}
					else
						generic = 0;
					// Now face each direction and fire ..
					stats->magicpoints += (8*stats->weapon_cost);
					for (i=-1;i<2;i++)
						for (j=-1;j<2;j++)
						{
							if (i || j)
							{
								lastx = i;
								lasty = j;
								newob = fire();
								if (newob)
								{
									newob->damage += generic; // bonus for extra mp
									newob->lineofsight += (generic/3);
									if (newob->lastx != 0.0f)
										newob->lastx /= fabs(newob->lastx);
									if (newob->lasty != 0.0f)
										newob->lasty /= fabs(newob->lasty);
								}  // end got a valid weapon
							}  // end checked for not center
						} // end did all 8 directions

					// Restore old facing
					lastx = tempx;
					lasty = tempy;
					break;
				case 3:  // Freeze time
					if (special_rest_left > 0 && special_rest_slot == 3) // port of the current game's 54f5890f: FREEZE TIME rests, a press during the rest is refused for free
						return 0;
					if (myscreen->gameplay_fixes ? (team_num == (unsigned char) myscreen->save_data.my_team) : (team_num == 0 || myguy)) // the player's team; port of the current game's 8a3864c7 (Gameplay Fixes AI, #477): with the setting, only a mage on the player's team stops time
					{
						myscreen->enemy_freeze += 20 + 11*stats->level;
						set_palette(myscreen->bluepalette);
					}
					else
					{
						generic = 5 + 2*stats->level;
						if (generic > 50)
							generic = 50;
						sprintf(message, "TIME IS FROZEN! (%d rounds)", generic);
						myscreen->viewob[0]->set_display_text(message, 2);
						myscreen->viewob[0]->redraw();
						myscreen->viewob[0]->refresh();
						//myscreen->buffer_to_screen(0, 0, 320, 200);
						bonus_rounds += generic;
						std::list<walker*> newlist = myscreen->find_friends_in_range(
						              myscreen->level_data.oblist, 30000, &howmany, this);
						
						for(auto e = newlist.begin(); e != newlist.end(); e++)
						{
						    walker* w = *e;
							if (w)
								w->bonus_rounds += generic;
						}
					}
					special_rest_left = 360; // port of the current game's 54f5890f: FREEZE TIME rests 360 ticks
					special_rest_slot = 3; // port of the current game's 54f5890f
					break;
				case 4:  // Energy wave
					// port of the current game's b6fd7eeb (Gameplay Fixes AC, #476): a cast at terrain refuses before fire() pays and draws
					if (myscreen->gameplay_fixes && fire_pad_answer() == 1) return 0;
					newob = fire();
					if (!newob)
						return 0; // failed somehow? !?!
					alive = myscreen->level_data.add_ob(ORDER_WEAPON, FAMILY_WAVE);
					alive->center_on(newob);
					alive->owner = this;
					// port of the current game's ad9e7ab3e (Gameplay Fixes AZ, #502, #533): the wave wears the mage's colour, and keeps it through WAVE2 and WAVE3
					if (myscreen->gameplay_fixes)
						alive->team_num = team_num;
					alive->stats->level = stats->level;
					alive->lastx = newob->lastx;
					alive->lasty = newob->lasty;
					newob->dead = 1;
					break;
				case 5:
				default: // Burst enemies into flame ..
				{
					std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
					                                      80+2*stats->level, &howmany, this);
					if (!howmany)
						return 0; // didn't find any enemies..
                    
					generic = stats->magicpoints - stats->special_cost[5];
					generic /= 2;
					generic /= howmany; // so do half magic, div enemies
					if (myguy)
                    {
						myguy->total_shots += howmany;
						myguy->scen_shots += howmany;
                    }
					busy += 5;
					
					// Create explosions on top of the target objects
					for(auto e = newlist.begin(); e != newlist.end(); e++)
					{
					    walker* ob = *e;
					    
						newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_EXPLOSION);
						if (!newob)
							return 0; // failsafe
                        
						newob->owner = this;
						newob->team_num = team_num;
						newob->stats->level = stats->level;
						newob->damage = generic;
						newob->center_on(ob);
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_EXPLODE);
						newob->ani_type = ANI_EXPLODE;
						newob->stats->set_bit_flags(BIT_MAGICAL, 1);
						newob->skip_exit = 100; // don't hurt caster
						stats->magicpoints -= generic;
					}
					break; // end of burst enemies
				}
			}
			break; // end of mage
		case FAMILY_ARCHMAGE:
			switch (current_special)
			{
				case 1:  // Teleport
					if (ani_type == ANI_TELE_OUT || ani_type == ANI_TELE_IN)
						return 0;
					if (shifter_down) // leave/remove a marker
					{
						if (busy > 0)
							return 0;
						if (myguy && (myguy->intelligence < 75) )
						{
							myscreen->do_notify("Need 75 Int for Marker!", this);
							return 0; // so as not to charge player
						}
						// Remove a marker, if present
						generic = 0; // used to check progress
						for(auto e = myscreen->level_data.oblist.begin(); e != myscreen->level_data.oblist.end(); e++)
						{
						    walker* ob = *e;
							if (ob &&
							        ob->query_order() == ORDER_FX &&
							        ob->query_family() == FAMILY_MARKER &&
							        ob->owner == this &&
							        !ob->dead
							   )
							{
								ob->dead = 1;
								ob->death();
								if (team_num == 0 || myguy)
									myscreen->do_notify("(Old Marker Removed)", this);
								busy += 8;
								generic = 1;
								break;
							}
						}  // end of cycle through object list
						// Now place a marker ..
						newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_MARKER);
						if (!newob)
							return 0; // failsafe
						newob->owner = this;
						newob->center_on(this);
						if (myguy)
							newob->lifetime = myguy->intelligence / 33;
						else
							newob->lifetime = (stats->level / 4) + 1;
						newob->ani_type = 2; // non-walking
						if (team_num == 0 || myguy)
						{
							myscreen->do_notify("Teleport Marker Placed", this);
							sprintf(message, "(%d Uses)", newob->lifetime);
							myscreen->do_notify(message, this);
						}
						busy +=8;
						// Take an extra cost for placing a marker
						generic = stats->magicpoints - stats->special_cost[(int)current_special];
						generic /= 2; // reduce our 'extra' by half
						stats->magicpoints -= generic;
					} // end of put a marker (shifter_down)
					else
					{
						if (on_screen())
							myscreen->soundp->play_sound(SOUND_TELEPORT);
						ani_type = ANI_TELE_OUT;
						cycle = 0;
					}
					break;  // end of ArchMage's teleport
				case 2: // Burst enemies into flame, or chain lightning..
					if (busy > 0)
						return 0;
					if (shifter_down)
					{
						if (myguy)
							generic = 200+myguy->intelligence/2;  // range to scan for enemies
						else
							generic = 200+stats->level*5;
					}
					else
						generic = 80;
                    
                    {
                        std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
					                                      generic+2*stats->level, &howmany, this);
                        if (!howmany)
                            return 0; // didn't find any enemies..
                        
                        if (!shifter_down) // normal usage
                        {
                            generic = stats->magicpoints - stats->special_cost[2];
                            generic /= 2;
                            generic /= howmany; // so do half magic, div enemies
                            if (myguy)
                            {
                                myguy->total_shots += howmany;
                                myguy->scen_shots += howmany;
                            }
                            busy += 5;
                            
                            // Create explosions on the target objects
                            for(auto e = newlist.begin(); e != newlist.end(); e++)
                            {
                                walker* ob = *e;
                                newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_EXPLOSION);
                                if (!newob)
                                    return 0; // failsafe
                                
                                newob->owner = this;
                                newob->team_num = team_num;
                                newob->stats->level = stats->level;
                                newob->stats->set_bit_flags(BIT_MAGICAL, 1);
                                newob->damage = generic;
                                newob->center_on(ob);
                                if (on_screen())
                                    myscreen->soundp->play_sound(SOUND_EXPLODE);
                                newob->ani_type = ANI_EXPLODE;
                                newob->stats->set_bit_flags(BIT_MAGICAL, 1);
                                newob->skip_exit = 100; // don't hurt caster
                                stats->magicpoints -= generic;
                            }
                        } // end of heartburst, standard case
                        else // do chain-lightning
                        {
                            busy += 5;
                            if (myguy)
                            {
                                myguy->total_shots++; // so can get > 100% :)
                                myguy->scen_shots++;
                            }
                            newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_CHAIN);
                            newob->center_on(this);
                            newob->owner = this;
                            newob->stats->level = stats->level;
                            newob->team_num = team_num;
                            // Use half our remaining magic ..
                            generic = stats->magicpoints - stats->special_cost[2];
                            generic /= 2;
                            stats->magicpoints -= generic;
                            newob->damage = generic;
                            
                            // find closest of our foes in range
                            generic = 30000;
                            for(auto e = newlist.begin(); e != newlist.end(); e++)
                            {
                                walker* w = *e;
                                short dist = distance_to_ob_center(w);
                                if (generic > dist)
                                {
                                    generic = dist;
                                    newob->leader = w;
                                }
                            }
                            //newob->ani_type = ANI_ATTACK;
                        } // end of chain-lightning
                    }
					break; // end of burst enemies, chain lightning
				case 3: // Summoning .. real or illusion
					if (busy > 0)
						return 0;
					if (shifter_down) // then we do true summoning ..
					{
						// Do we have the int?
						if (myguy && myguy->intelligence < 150) // need 150+
						{
							if (user != -1) // only players get this
								myscreen->do_notify("150 Int required to Summon!", this);
							return 0;
						}
						// Take an extra 50% mana-cost
						generic = stats->magicpoints - stats->special_cost[3];
						generic /= 2;
						short surcharge = generic; // port of the current game's 35f0ff49
						if (!myscreen->gameplay_fixes) // port of the current game's 35f0ff49: with the setting on it is paid once the elemental stands
							stats->magicpoints -= generic;
						// First make the guy we'd summon, at least physically
						newob = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_FIREELEMENTAL);
						if (!newob)
							return 0; // failsafe
						// We need to check for a space around the archmage...
						generic = 0; // this means we have or haven't found room
						for (i=-1; i <= 1; i++)
							for (j=-1; j <= 1; j++)
							{
								if ( (i==0 && j==0) || (generic) )
									continue;
								if (myscreen->query_passable(xpos+((newob->sizex+1)*i),
								                            ypos+((newob->sizey+1)*j), newob))
								{
									// We've found a legal spot ..
									generic = 1;
									newob->setxy(xpos+((newob->sizex+1)*i),
									             ypos+((newob->sizey+1)*j));
									newob->stats->level = (stats->level+1)/2;
									// port of the current game's eb78f11f (Gameplay Fixes AX, #495): with the
									// setting on the elemental takes our team before the difficulty scales it
									if (myscreen->gameplay_fixes)
										newob->team_num = team_num;
									newob->set_difficulty(newob->stats->level);
									newob->team_num = team_num; // set to our team
									newob->owner = this; // we're owned!
									newob->lifetime = 200 + 60*stats->level;
								} // end of successfully put summoned creature
							} // end of I and J loops
						if (!generic) // we never found a legal spot
						{
							newob->dead = 1;
							return 0;
						}
						if (myscreen->gameplay_fixes) // port of the current game's 35f0ff49: NO ROOM TO SUMMON costs nothing
							stats->magicpoints -= surcharge;
						busy += 15; // takes lots of time :)
					}  // end of shifter_down true summoning
					else // standard, illusion-only
					{
						// Determine what type of thing to summon image of
						generic = stats->magicpoints - stats->special_cost[3];
						if (generic < 100) // lowest type
							person = FAMILY_ELF;
						else if (generic < 250)
						{
							switch (random(3))
							{
								case 0:
									person = FAMILY_ELF;
									break;
								case 1:
									person = FAMILY_SOLDIER;
									break;
								case 2:
									person = FAMILY_ARCHER;
									break;
								default:
									person = FAMILY_SOLDIER;
									break;
							}
						}
						else if (generic < 500)
						{
							switch (random(5))
							{
								case 0:
									person = FAMILY_ELF;
									break;
								case 1:
									person = FAMILY_SOLDIER;
									break;
								case 2:
									person = FAMILY_ARCHER;
									break;
								case 3:
									person = FAMILY_ORC;
									break;
								case 4:
									person = FAMILY_SKELETON;
									break;
								default:
									person = FAMILY_ARCHER;
									break;
							}
						}
						else if (generic < 1000)
						{
							switch (random(7))
							{
								case 0:
									person = FAMILY_ELF;
									break;
								case 1:
									person = FAMILY_SOLDIER;
									break;
								case 2:
									person = FAMILY_ARCHER;
									break;
								case 3:
									person = FAMILY_ORC;
									break;
								case 4:
									person = FAMILY_SKELETON;
									break;
								case 5:
									person = FAMILY_DRUID;
									break;
								case 6:
									person = FAMILY_CLERIC;
									break;
								default:
									person = FAMILY_ARCHER;
									break;
							}
						}
						else // our maximum possible, insert before if needed
						{
							switch (random(9))
							{
								case 0:
									person = FAMILY_ELF;
									break;
								case 1:
									person = FAMILY_SOLDIER;
									break;
								case 2:
									person = FAMILY_ARCHER;
									break;
								case 3:
									person = FAMILY_ORC;
									break;
								case 4:
									person = FAMILY_SKELETON;
									break;
								case 5:
									person = FAMILY_DRUID;
									break;
								case 6:
									person = FAMILY_CLERIC;
									break;
								case 7:
									person = FAMILY_FIREELEMENTAL;
									break;
								case 8:
									person = FAMILY_BIG_ORC;
									break;
								default:
									person = FAMILY_ARCHER;
									break;
							}
						}

						// Now make the guy we'd summon, at least physically
						newob = myscreen->level_data.add_ob(ORDER_LIVING, person);
						if (!newob)
							return 0; // failsafe
						// We need to check for a space around the archmage...
						generic = 0; // this means we have or haven't found room
						for (i=-1; i <= 1; i++)
							for (j=-1; j <= 1; j++)
							{
								if ( (i==0 && j==0) || (generic) )
									continue;
								if (myscreen->query_passable(xpos+((newob->sizex+1)*i),
								                            ypos+((newob->sizey+1)*j), newob))
								{
									// We've found a legal spot ..
									generic = 1;
									newob->setxy(xpos+((newob->sizex+1)*i),
									             ypos+((newob->sizey+1)*j));
									newob->stats->level = (stats->level+2)/3;
									// port of the current game's eb78f11f (Gameplay Fixes AX, #495): with the
									// setting on the image takes our team before the difficulty scales it
									if (myscreen->gameplay_fixes)
										newob->team_num = team_num;
									newob->set_difficulty(newob->stats->level);
									newob->team_num = team_num; // set to our team
									newob->owner = this; // we're owned!
									newob->lifetime = 100 + 20*stats->level;
									//newob->stats->armor = -(newob->stats->max_hitpoints*10);
									newob->stats->max_hitpoints = 1;
									newob->stats->hitpoints = 0;
									newob->stats->armor = 0;
									newob->foe = foe; // just to help out ..
									newob->stats->set_bit_flags(BIT_MAGICAL, 1); // we're magical
									strcpy(newob->stats->name, "Phantom");
								} // end of successfully put summoned creature-image
							} // end of I and J loops
						if (!generic) // we never found a legal spot
						{
							newob->dead = 1;
							return 0;
						}
						busy += 15; // takes lots of time :)
					}  // end of summon illusion
					break;  // end of summoning/illusion cases
				case 4: // Mind-control enemies
					if (special_rest_left > 0 && special_rest_slot == 4) // port of the current game's 54f5890f: MIND CONTROL rests, a press during the rest is refused for free
						return 0;
					if (busy > 0)
						return 0;
						
                    {
                        std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
                                                              80+4*stats->level, &howmany, this);
                        if (howmany < 1)
                            return 0; // noone to influence
                        
                        didheal = 0; // howmany actually done yet?
                        generic2 = stats->magicpoints - stats->special_cost[(int)current_special] + 10;
                        
                        for(auto e = newlist.begin(); e != newlist.end() && (generic2 >= 10); e++)
                        {
                            walker* ob = *e;
                            if ( (ob->real_team_num == 255) && // never been charmed
                                    (ob->query_order() == ORDER_LIVING) && // alive
                                    // port of the current game's 18b5898b: with the Gameplay Fixes
                                    // setting a hero a player drives resists, as POSSESS's does
                                    !(myscreen->gameplay_fixes && (ob->user != -1 || ob->query_act_type() == ACT_CONTROL)) &&
                                    (ob->charm_left <= 10) // not too charmed
                               )
                            {
                                generic2 -= 10; // count cost for additional guy
                                generic = stats->level - ob->stats->level;
                                if (generic < 0 || (!random(20)) ) // trying to control a higher-level
                                {
                                    ob->real_team_num = ob->team_num;
                                    Uint32 colour = random(8);
                                    // port of the current game's 977f6ded: berserk means someone else's side, never ours
                                    if (myscreen->gameplay_fixes && colour == (Uint32) team_num)
                                        colour = (colour + 1) % 8;
                                    ob->team_num = colour;
                                    // port of the current game's dc1a2a89: a higher-level foe's edge counts
                                    // as 0, so its berserk lasts 25 ticks and nothing is drawn
                                    if (generic < 0)
                                        ob->charm_left = 25;
                                    else
                                        ob->charm_left = 25 + random(generic*20);
                                }
                                else
                                {
                                    ob->real_team_num = ob->team_num;
                                    ob->team_num = team_num;
                                    ob->foe = NULL; // allow choice of new foe
                                    ob->charm_left = 25 + random(generic*20);
                                }
                                didheal++;
                            }
                        }
                    }
					if (!didheal) // didn't actually get anyone?
						return 0;
					// Notify screen of our action
					if (strlen(stats->name)) // do we have an NPC name?
						strcpy(message, stats->name);
					else if (myguy && strlen(myguy->name) )
						strcpy(message, myguy->name);
					else
						strcpy(message, "ArchMage");
					sprintf(tempstr, "%s has controlled %d men", message, didheal);
					myscreen->do_notify(tempstr, this);

					generic2 = stats->magicpoints - stats->special_cost[(int)current_special];
					// port of the current game's 1cd345a2 (#485, Gameplay Fixes AL): with
					// the setting each man taken past the first costs 10 more magic, never
					// more than the magic left after the price (the sap below lowers only
					// the local generic2, so without the setting the cast costs its price)
					if (myscreen->gameplay_fixes)
					{
						Sint32 spare = (Sint32)(stats->magicpoints - stats->special_cost[(int)current_special]);
						if (spare > 0 && didheal > 1)
						{
							Sint32 extra = (didheal - 1) * 10;
							if (extra > spare)
								extra = spare;
							stats->magicpoints -= extra;
						}
					}
					if (generic2 > 0) // sap our extra based on how many guys
					{
						while ( (didheal > 0) && (generic2 >= 10) )
						{
							if (generic2 > 10) // 10 is cost of each additional guy
								generic2 -= 10;
							didheal--;
						}
					}  // end of extra-cost sapping
					busy += 10; // takes a while
					special_rest_left = 240; // port of the current game's 54f5890f: MIND CONTROL rests 240 ticks
					special_rest_slot = 4; // port of the current game's 54f5890f
					break; // end of Mind control
				default:
					break;
			}
			break; // end of ArchMage
		case FAMILY_FIREELEMENTAL:
			switch (current_special)
			{
				case 1:  // lots o' fireballs
				case 2:
				case 3:
				case 4:
				default:
					tempx = lastx; // store our facing
					tempy = lasty;
					// Now face each direction and fire ..
					stats->magicpoints += (8*stats->weapon_cost);
					for (i=-1;i<2;i++)
						for (j=-1;j<2;j++)
						{
							if (i || j)
							{
								lastx = i;
								lasty = j;
								fire();
							}
						}

					// Restore old facing
					lastx = tempx;
					lasty = tempy;
					break;
			}
			break; // end of fire elemental
		case FAMILY_SMALL_SLIME: // grow ..
		case FAMILY_MEDIUM_SLIME:
			if (spaces_clear() > 7) // room to grow?
			{
				if (query_family() == FAMILY_SMALL_SLIME)
					transform_to(ORDER_LIVING, FAMILY_MEDIUM_SLIME);
				else
					transform_to(ORDER_LIVING, FAMILY_SLIME);
			}
			else
			{
				stats->set_command(COMMAND_WALK,10,random(3)-1,random(3)-1);
				return 0;
			}
			break;
		case FAMILY_SLIME:  // Big slime splits to two small slimes
			ani_type = ANI_SLIME_SPLIT;
			cycle = 0;
			break;
		case FAMILY_GHOST: // do nifty scare thing
			if (special_rest_left > 0 && special_rest_slot == 1) // port of the current game's 54f5890f: SCARE rests, a press during the rest is refused for free
				return 0;
			if (myscreen->gameplay_fixes)
			{
				// port of the current game's 5a4ac8e2: the fright only ever moves living
				// foes, so a scare with no living foe inside the scare radius is refused
				// before it spends anything
				std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
				                                      50+10*stats->level, &howmany, this);
				bool living_foe = false;
				for(auto e = newlist.begin(); e != newlist.end(); e++)
				{
					if (*e && (*e)->query_order() == ORDER_LIVING)
					{
						living_foe = true;
						break;
					}
				}
				if (!living_foe)
					return 0;
			}
			newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_GHOST_SCARE); //,1 == underneath
			newob->ani_type = ANI_SCARE;
			newob->setxy(xpos+sizex/2 - newob->sizex/2,
			             ypos+sizey/2 - newob->sizey/2);
			newob->owner = this;
			newob->stats->level = stats->level;
			newob->team_num = team_num; // so we scare OTHER teams
			// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ, #502): the scare rides its ghost and goes with him
			if (myscreen->gameplay_fixes)
				newob->rides_owner = 1;
			// Actual scare effect done in scare's "death" in effect
			special_rest_left = 96; // port of the current game's 54f5890f: SCARE rests 96 ticks
			special_rest_slot = 1; // port of the current game's 54f5890f
			break;
		case FAMILY_THIEF:
			switch (current_special)
			{
				case 1:  // drop a bomb, unregistered
					newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_BOMB, 1); // 1 == underneath
					newob->ani_type = ANI_BOMB;
					if (myguy)
                    {
						myguy->total_shots++;
						myguy->scen_shots++;
                    }
					newob->damage = (stats->level+1)*15;
					newob->setxy(xpos+sizex/2 - newob->sizex/2,
					             ypos+sizey/2 - newob->sizey/2);
					newob->owner = this;
					// port of the current game's ad9e7ab3e (Gameplay Fixes AZ, #502, #533): the bomb wears the thief's colour at the drop
					if (myscreen->gameplay_fixes)
						newob->team_num = team_num;
					// Run away if we're AI
					person = 0;
					for (i=0; i < myscreen->numviews; i++)
						if (myscreen->viewob[i]->control == this)
							person = 1;
					if (!person)
					{
						tempx = random(3)-1;
						tempy = random(3)-1;
						if ( (tempx==0) && (tempy==0) )
							tempx = 1;
						stats->force_command(COMMAND_WALK, 20, tempx,tempy);
					}
					break;
				case 2: // thief cloaking ability, Registered
					invisibility_left += 20 + ((random(20))*stats->level);
					break;
				case 3: // thief Taunt (draw enemies), Registered
					if (!shifter_down) // normal taunt
					{
						if (busy > 0)
							return 0;
							
                        {
                            std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
                                                                  80+4*stats->level, &howmany, this);
                            if (myscreen->gameplay_fixes && howmany == 0)
                                return 0; // port of the current game's f7d5dcf2: a taunt nobody hears is refused for free
                            
                            for(auto e = newlist.begin(); e != newlist.end(); e++)
                            {
                                walker* ob = *e;
                                if (ob && (random(stats->level) >=
                                                 random(ob->stats->level)) )
                                {
                                    // Set our enemy's foe to us..
                                    ob->foe = this;
                                    ob->leader = this; // a hack, yeah
                                    if (ob->query_act_type() != ACT_CONTROL)
                                        ob->stats->force_command(COMMAND_FOLLOW, 10+random(stats->level), 0, 0);
                                }
                            }
                        }
						if (myguy)
							strcpy(message, myguy->name);
						else if ( strlen(stats->name) )
							strcpy(message, stats->name);
						else
							strcpy(message, "THIEF");
						strcat(message, ": 'Nyah Nyah!'");
						myscreen->do_notify(message, this);
						busy += 2;
						break; // end of taunt
					}
					else // charm opponent
					{
						if (busy > 0)
							return 0;
                        
                        {
                            std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
                                                                  16+4*stats->level, &howmany, this);
                            
                            if (howmany < 1)
                                return 0; // noone to influence
                            
                            // port of the current game's 102f1003: with the Gameplay Fixes setting
                            // the thief takes the nearest foe it can take, not the first in list order
                            walker* best = NULL;
                            if (myscreen->gameplay_fixes)
                                best = nearest_charmable(newlist, -1);
                            didheal = 0; // howmany actually done yet?
                            for(auto e = newlist.begin(); e != newlist.end() && !didheal; e++)
                            {
                                walker* ob = *e;
                                if (myscreen->gameplay_fixes && ob != best)
                                    continue; // port of the current game's 102f1003
                                if ( (ob->real_team_num == 255) && // never been charmed
                                        (ob->query_order() == ORDER_LIVING) && // alive
                                        // port of the current game's 102f1003: with the Gameplay Fixes
                                        // setting a hero a player drives resists, as POSSESS's does
                                        !(myscreen->gameplay_fixes && (ob->user != -1 || ob->query_act_type() == ACT_CONTROL)) &&
                                        1 // (ob->charm_left <= 10) // not too charmed
                                   )
                                {
                                    generic = stats->level - ob->stats->level;
                                    if (generic < 0 || (!random(20)) ) // trying to control a higher-level
                                    {
                                        // Enemy gets free attack ..
                                        ob->foe = this;
                                        ob->attack(this);
                                        generic2 = 1;
                                    }
                                    else
                                    {
                                        ob->real_team_num = ob->team_num;
                                        ob->team_num = team_num;
                                        if (foe == ob)
                                            ob->foe = NULL;
                                        else
                                            ob->foe = foe;
                                        ob->charm_left = 75 + generic*25;
                                        generic2 = 0;
                                    }
                                    didheal++;
                                } // end of if-valid-target
                            } // end of until-got-target loop
                        }
						if (!didheal)
							return 0;
						// Notify screen of our action
						if (strlen(stats->name)) // do we have an NPC name?
							strcpy(message, stats->name);
						else if (myguy && strlen(myguy->name) )
							strcpy(message, myguy->name);
						else
							strcpy(message, "Thief");
						if (generic2) // then we actually failed to charm
							sprintf(tempstr, "%s failed to charm!", message);
						else
							sprintf(tempstr, "%s charmed an opponent!", message);
						myscreen->do_notify(tempstr, this);
						busy += 10; // takes a while
						break; // end of Charm Opponent
					}
				case 4: // throw poison cloud
				default:
					if (busy > 0)
						return 0;
					newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_CLOUD);
					if (!newob)
						return 0; // failsafe
					busy += 5;
					newob->ignore = 1;
					newob->lifetime = 40 + 3*stats->level;
					newob->center_on(this);
					newob->invisibility_left = 10;
					newob->ani_type = ANI_SPIN; // non-walking
					newob->team_num = team_num;
					newob->stats->level = stats->level;
					newob->damage = stats->level;
					newob->owner = this;
					break;
			}
			break;
		case FAMILY_ELF:
			// port of the current game's 77dce018 (Gameplay Fixes AC): a volley whose
			// pad the grid refuses (a wall face, the map edge) would swing at nothing
			// and still pay fire()'s one swing; it refuses before the refund and the
			// swing. A body on the pad keeps fixes H and I's paid blow.
			if (myscreen->gameplay_fixes && fire_pad_answer() == 1)
				return 0;
			switch(current_special)
			{
				case 1:  // some rocks (normal)
					stats->magicpoints += (2*stats->weapon_cost);
					fireob = (weap*) fire();
                    if (!fireob) // failsafe
                    {
                        if (myscreen->gameplay_fixes) // port of the current game's 8d8d5e94: the two rocks that never flew are not refunded
                            stats->magicpoints -= (2*stats->weapon_cost);
                        return 0;
                    }
					fireob->lastx *= 0.8f + 0.4f*(rand()%101)/100.0f;
					fireob->lasty *= 0.8f + 0.4f*(rand()%101)/100.0f;
					fireob = (weap*) fire();
                    if (!fireob) // failsafe
                    {
                        if (myscreen->gameplay_fixes) // port of the current game's 8d8d5e94: the second rock never flew
                            stats->magicpoints -= stats->weapon_cost;
                        return 0;
                    }
					fireob->lastx *= 0.8f + 0.4f*(rand()%101)/100.0f;
					fireob->lasty *= 0.8f + 0.4f*(rand()%101)/100.0f;
					break;
				case 2:  // more rocks, and bouncing
					// port of the current game's 8d8d5e94: with the Gameplay Fixes setting the
					// volley refunds the rocks that will fly, not one more
					stats->magicpoints += ((myscreen->gameplay_fixes ? 2 : 3)*stats->weapon_cost);
					for (i=0; i < 2; i++)
					{
						fireob = (weap*) fire();
						if (!fireob) // failsafe
						{
							if (myscreen->gameplay_fixes) // port of the current game's 8d8d5e94: the rocks that never flew are not refunded
								stats->magicpoints -= ((2 - i)*stats->weapon_cost);
							return 0;
						}
						fireob->lineofsight *= 3;  // we get 50% longer, too!
						fireob->lineofsight /= 2;
						fireob->do_bounce = 1;
                        fireob->lastx *= 0.8f + 0.4f*(rand()%101)/100.0f;
                        fireob->lasty *= 0.8f + 0.4f*(rand()%101)/100.0f;
					}
					break;
				case 3:
					// port of the current game's 8d8d5e94: with the Gameplay Fixes setting the
					// volley refunds the rocks that will fly, not one more
					stats->magicpoints += ((myscreen->gameplay_fixes ? 3 : 4)*stats->weapon_cost);
					for (i=0; i < 3; i++)
					{
						fireob = (weap*) fire();
						if (!fireob) // failsafe
						{
							if (myscreen->gameplay_fixes) // port of the current game's 8d8d5e94: the rocks that never flew are not refunded
								stats->magicpoints -= ((3 - i)*stats->weapon_cost);
							return 0;
						}
						fireob->lineofsight *= 2;  // get double distance
						fireob->do_bounce = 1;
                        fireob->lastx *= 0.8f + 0.4f*(rand()%101)/100.0f;
                        fireob->lasty *= 0.8f + 0.4f*(rand()%101)/100.0f;
					}
					break;
				case 4:
				default:
					// port of the current game's 8d8d5e94: with the Gameplay Fixes setting the
					// volley refunds the rocks that will fly, not one more
					stats->magicpoints += ((myscreen->gameplay_fixes ? 4 : 5)*stats->weapon_cost);
					for (i=0; i < 4; i++)
					{
						fireob = (weap*) fire();
						if (!fireob) // failsafe
						{
							if (myscreen->gameplay_fixes) // port of the current game's 8d8d5e94: the rocks that never flew are not refunded
								stats->magicpoints -= ((4 - i)*stats->weapon_cost);
							return 0;
						}
						fireob->lineofsight *= 5;  // we get 150% longer, too!
						fireob->lineofsight /= 2;
						fireob->do_bounce = 1;
                        fireob->lastx *= 0.8f + 0.4f*(rand()%101)/100.0f;
                        fireob->lasty *= 0.8f + 0.4f*(rand()%101)/100.0f;
					}
					break;
			}
			break;
		case FAMILY_DRUID:
			switch (current_special)
			{
				case 1: // plant tree
					if (busy > 0)
						return 0;
					if (myscreen->gameplay_fixes && fire_pad_answer() == 1)
						return 0; // port of the current game's 77dce018 (Gameplay Fixes AC): a bolt at terrain refuses before it pays
					stats->magicpoints += stats->weapon_cost;
					newob = fire();
					if (!newob)
					{
						if (myscreen->gameplay_fixes) // port of the current game's c9b3a332: no free swing
							stats->magicpoints -= stats->weapon_cost;
						return 0;
					}
					busy += (fire_frequency * 2);
					alive = myscreen->level_data.add_ob(ORDER_WEAPON,FAMILY_TREE);
					alive->setxy(newob->xpos,newob->ypos);
					alive->team_num = team_num;
					alive->ani_type = ANI_GROW;
					alive->owner = this;
					newob->dead = 1;
					break;
				case 2:  // summon faerie
					if (busy > 0)
						return 0;
					if (myscreen->gameplay_fixes && fire_pad_answer() == 1)
						return 0; // port of the current game's 77dce018 (Gameplay Fixes AC): a bolt at terrain refuses before it pays
					stats->magicpoints += stats->weapon_cost;
					newob = fire();
					if (!newob)
					{
						if (myscreen->gameplay_fixes) // port of the current game's c9b3a332: no free swing
							stats->magicpoints -= stats->weapon_cost;
						return 0;
					}
					alive = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_FAERIE);
					alive->setxy(newob->xpos, newob->ypos);
					alive->team_num = team_num;
					alive->owner = this;
					alive->lifetime = 50 + stats->level*(40);
					newob->dead = 1;
					if (!myscreen->query_passable(alive->xpos, alive->ypos, alive))
					{
						alive->dead = 1;
						return 0;
					}
					busy += (fire_frequency * 3);
					break;
				case 3: // reveal items
					if (busy > 0)
						return 0;
					view_all += stats->level*10;
					busy += (fire_frequency * 4);
					break;
				case 4:  // circle of protection
				default:
					if (busy > 0)
						return 0;
                    
                    {
                        std::list<walker*> newlist = myscreen->find_friends_in_range(myscreen->level_data.oblist,
                                  60, &howmany, this);
                        didheal = 0;
                        if (howmany > 0) // some friends here ..
                        {
                            //Log("Found %d friends\n", howmany-1);
                            for(auto e = newlist.begin(); e != newlist.end(); e++)
                            {
                                newob = *e;
                                if (newob != this) // not for ourselves
                                {
                                    // First see if this person already has protection (slow)
                                    tempwalk = NULL;
                                    // Look where the circle actually lives:
                                    // add_ob routes ORDER_WEAPON to weaplist,
                                    // so the oblist walk never matched.
                                    short circlecount;
                                    std::list<walker*> circles = myscreen->find_in_range(myscreen->level_data.weaplist,
                                              100, &circlecount, newob);
                                    for(auto f = circles.begin(); f != circles.end(); f++)
                                    {
                                        walker* ob = *f;
                                        if (ob && ob->owner == newob
                                                && ob->query_order() == ORDER_WEAPON
                                                && ob->query_family() == FAMILY_CIRCLE_PROTECTION
                                           ) // found a circle already on newob ...
                                           {
                                            tempwalk = ob;
                                            break;
                                           }
                                    }
                                    if (!tempwalk) // target wasn't protected yet
                                    {
                                        alive = myscreen->level_data.add_ob(ORDER_WEAPON, FAMILY_CIRCLE_PROTECTION);
                                        if (!alive) // failed somehow
                                            return 0;
                                        
                                        alive->owner = newob;
                                        alive->center_on(newob);
                                        alive->team_num = newob->team_num;
                                        // port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ, #502): the circle rides its walker and goes with him
                                        if (myscreen->gameplay_fixes)
                                            alive->rides_owner = 1;
                                        alive->stats->level = newob->stats->level;
                                        didheal++;
                                    } // end of target wasn't protected
                                    else
                                    {
                                        alive = myscreen->level_data.add_ob(ORDER_WEAPON, FAMILY_CIRCLE_PROTECTION);
                                        if (!alive) // failed somehow
                                            return 0;
                                        
                                        tempwalk->stats->hitpoints += alive->stats->hitpoints;
                                        alive->dead = 1;
                                        didheal++;
                                        // TODO: Should we show healing numbers here?
                                    } // end of target WAS protected
                                    
                                    // Get experience either way
                                    if (myguy)
                                        myguy->exp += exp_from_action(EXP_PROTECTION, this, newob, 0);
                                    
                                }  // end of did one guy
                            }  // end of cycling through guys
                            if (!didheal)
                                return 0; // everyone was okay; don't charge us
                            else
                            {
                                // Inform screen/view to print a message ..
                                if (didheal == 1)
                                    sprintf(message, "Druid protected 1 man!");
                                else
                                    sprintf(message, "Druid protected %d men!", didheal);
                                if (team_num == 0 || myguy) // home team
                                    myscreen->do_notify(message, this);
                                // Play sound ...
                                if (on_screen())
                                    myscreen->soundp->play_sound(SOUND_HEAL);
                            }  // end of did protect guys case
                        } // end of checking for friends
                        else // no friends, so don't charge us
                            return 0;
                    }
					break;
					// end of druid's specials ..
			} // end of switch on druid case
			break;
		case FAMILY_ORC: // registered monster
			switch (current_special)
			{
				case 1:  // yell and 'freeze' foes
					if (special_rest_left > 0 && special_rest_slot == 1) // port of the current game's 54f5890f: HOWL rests, a press during the rest is refused for free
						return 0;
					if (busy > 0)
						return 0;
					
					{
                        // port of the current game's 5a4ac8e2: the foes are found before busy is written (the search draws nothing)
                        std::list<walker*> newlist = myscreen->find_foes_in_range(myscreen->level_data.oblist,
					                                      160+(20*stats->level), &howmany, this);
                        if (myscreen->gameplay_fixes && howmany == 0)
                            return 0; // port of the current game's 5a4ac8e2: a howl that would stun nobody is refused for free
                        busy += 2;
                        
                        for(auto e = newlist.begin(); e != newlist.end(); e++)
                        {
                            walker* ob = *e;
                            if (ob)
                            {
                                if (ob->myguy)
                                    tempx = ob->myguy->constitution;
                                else
                                    tempx = ob->stats->hitpoints / 30;
                                tempy = 10 + random(stats->level*10) - random(tempx*10);
                                if (tempy < 0)
                                    tempy = 0;
                                ob->stats->frozen_delay += tempy;
                            }
                        }
                        
                        if (on_screen())
                            myscreen->soundp->play_sound(SOUND_ROAR);
					}
					special_rest_left = 120; // port of the current game's 54f5890f: HOWL rests 120 ticks
					special_rest_slot = 1; // port of the current game's 54f5890f
					break;
				case 2: // eat corpse for health
				case 3:
				case 4:
				default:
					if (stats->hitpoints >= stats->max_hitpoints)
						return 0; // can't eat if we're 'full'
					newob = myscreen->find_nearest_blood(this);
					if (!newob) // no blood, so do nothing
						return 0;
					distance = (Uint32) distance_to_ob_center(newob);
					if (distance > 24) // must be close enough
						return 0;
					stats->hitpoints += newob->stats->level*5;
					do_heal_effects(NULL, this, newob->stats->level*5);
					// Print the eating notice
					if (myguy)
					{
						myguy->exp += exp_from_action(EXP_EAT_CORPSE, this, newob, 0);
						strcpy(message, myguy->name);
					}
					else if ( strlen(stats->name) )
						strcpy(message, stats->name);
					else
						strcpy(message, "Orc");
					strcat(message, " ate a corpse.");
					
                    myscreen->do_notify(message, this);
					if (stats->hitpoints > stats->max_hitpoints)
						stats->hitpoints = stats->max_hitpoints;
					newob->dead = 1;
					newob->death();
					break; // end of eat corpse
			} // end of orc case
			break;
		case FAMILY_SKELETON:
			switch (current_special)
			{
				case 1:  // Tunnel
				case 2:
				case 3:
				case 4:
				default:
					if (ani_type == ANI_TELE_OUT || ani_type == ANI_TELE_IN)
						return 0;
					ani_type = ANI_TELE_OUT;
					cycle = 0;
					break;
					break; // end of tunnel case
			} // end of skeleton case
			break; // end of Skeleton
		case FAMILY_BARBARIAN:
			switch (current_special)
			{
				case 1: // Hurl Boulder
				case 2: // Exploding Boulder
				case 3:
				case 4:
					if (busy > 0)
						return 0;
					// port of the current game's b6fd7eeb (Gameplay Fixes AC, #476): a cast at terrain refuses before fire() pays and draws
					if (myscreen->gameplay_fixes && fire_pad_answer() == 1) return 0;
					newob = fire();
					if (!newob)
						return 0; // failed somehow? !?!
					alive = myscreen->level_data.add_ob(ORDER_WEAPON, FAMILY_BOULDER);
					alive->center_on(newob);
					alive->owner = this;
					// port of the current game's ad9e7ab3e (Gameplay Fixes AZ, #502, #533): the boulder wears the barbarian's colour
					if (myscreen->gameplay_fixes)
						alive->team_num = team_num;
					alive->stats->level = stats->level;
					alive->lastx = newob->lastx;
					alive->lasty = newob->lasty;
					// Set our boulder's speed and extra damage ..
					if (myguy)
					{
						alive->stepsize = 1.0f + myguy->strength / 7;
						alive->damage += myguy->strength / 5.0f;
					}
					else
					{
						alive->stepsize = stats->level * 2;
						alive->damage += stats->level;
					}
					if (alive->stepsize < 1)
						alive->stepsize = 1;
					if (alive->stepsize > 15)
						alive->stepsize = 15;

					if (alive->lasty > 0)
						alive->lasty = alive->stepsize;
					else if (alive->lasty < 0)
						alive->lasty = -(alive->stepsize);

					if (alive->lastx > 0)
						alive->lastx = alive->stepsize;
					else if (alive->lastx < 0)
						alive->lastx = -(alive->stepsize);

					// If we're on 'exploding boulder,' then
					// make it explode on impact.
					if (current_special == 2)
						alive->skip_exit = 5000; // signify exploding
					else
						alive->skip_exit = 0;
					newob->dead = 1;
					busy += 1 + current_special * 5;
					break; // end of hurl boulder
			} // end of Barbarian
			break;

	} // end of family switch

	stats->magicpoints -= stats->special_cost[(int)current_special];
	special_charged = true; // port of the current game's a202cb8a: this cast went through
	return 0;
}

// Teleport destination probe, ported from the current game's
// teleport_landing_clear (c409e7c8, bugs A6/A7). query_passable would route
// through ob_pass_check, which EATS treasures at a rejected spot and fires
// collide() side effects, and its grid half lets transient flight_left bless
// a landing inside trees or boulders. This probe is the grid under ground
// rules (flight_left masked) plus an eat-free sweep for blocking walkers.
static bool teleport_spot_blocked_by(walker *other, walker *self,
                                     Sint32 x, Sint32 y)
{
	if (other == NULL || other == self || other->dead)
		return false;
	char order = other->query_order();
	bool blocking =
		order == ORDER_LIVING || order == ORDER_GENERATOR ||
		(order == ORDER_WEAPON &&
		 (other->query_family() == FAMILY_DOOR || other->query_family() == FAMILY_TREE ||
		  other->query_family() == FAMILY_BOULDER));
	if (!blocking)
		return false;
	return x + self->sizex > other->xpos &&
	       x < other->xpos + other->sizex &&
	       y + self->sizey > other->ypos &&
	       y < other->ypos + other->sizey;
}

static bool teleport_landing_clear(walker *self, Sint32 x, Sint32 y)
{
	short saved_flight = self->flight_left;
	self->flight_left = 0;
	bool grid_ok = myscreen->query_grid_passable((float) x, (float) y, self);
	self->flight_left = saved_flight;
	if (!grid_ok)
		return false;
	if (myscreen->level_data.myobmap == NULL)
		return true;
	// ob_pass_check lets BIT_NO_COLLIDE walkers through every overlap
	if (self->stats != NULL &&
	        self->stats->query_bit_flags(BIT_NO_COLLIDE))
		return true;
	// Walkers register in every 32px obmap bucket their bbox spans; scan all
	// buckets the landing bbox touches.
	for (Sint32 bx = x; bx < x + self->sizex + 32; bx += 32)
	{
		for (Sint32 by = y; by < y + self->sizey + 32; by += 32)
		{
			std::list<walker*>& pile = myscreen->level_data.myobmap->obmap_get_list(
				(short) bx, (short) by);
			for (auto e = pile.begin(); e != pile.end(); e++)
			{
				if (teleport_spot_blocked_by(*e, self, x, y))
					return false;
			}
		}
	}
	return true;
}

short walker::teleport()
{
	short newx,newy;
	Sint32 distance;

	// First check to see if we have a marker to go to
	// NOTE: it must be a bit away from us ..
	for(auto e = myscreen->level_data.oblist.begin(); e != myscreen->level_data.oblist.end(); e++)
	{
	    walker* ob = *e;
		if (ob &&
		        ob->query_order() == ORDER_FX &&
		        ob->query_family() == FAMILY_MARKER &&
		        ob->owner == this &&
		        !ob->dead
		   )
		{
			// Found our marker!
			// We land centered on it (same math as center_on), provided the
			// landing spot is genuinely clear (bug A6; ported from c409e7c8).
			distance = distance_to_ob(ob);
			Sint32 landx = ob->xpos + ob->sizex/2 - sizex/2;
			Sint32 landy = ob->ypos + ob->sizey/2 - sizey/2;
			if ((distance > 64) &&
			        teleport_landing_clear(this, landx, landy))
			{
				center_on(ob);
				ob->lifetime--;
				if (ob->lifetime < 1)
				{
					ob->dead = 1;
					ob->death();
				}
				return 1;
			} // end of successful transport
			else  // blocked somehow?
			{
				if (user != -1 && (distance > 64) ) // only tell players
					myscreen->do_notify("Marker is Blocked!", this);
			}
		}
	} // end of checking for marker (we failed)

	newx = random(myscreen->level_data.grid.w)*GRID_SIZE;
	newy = random(myscreen->level_data.grid.h)*GRID_SIZE;

	while(!teleport_landing_clear(this, newx, newy))
	{
		newx = random(myscreen->level_data.grid.w)*GRID_SIZE;
		newy = random(myscreen->level_data.grid.h)*GRID_SIZE;
	}
	setxy(newx,newy);
	return 1;
}

short walker::teleport_ranged(Sint32 range)
{
	short newx,newy;
	short keep_going = 200; // maxtries

	newx = random(2*range) - range + xpos;
	newy = random(2*range) - range + ypos;

	while(!teleport_landing_clear(this, newx, newy) && keep_going)
	{
		newx = random(2*range) - range + xpos;
		newy = random(2*range) - range + ypos;
		keep_going--;
	}
	if (keep_going)
	{
		setxy(newx,newy);
		return 1;
	}
	return 0; // failed to find safe spot
}

// Port of the current game's 102f1003 (gf.nearest_charmable): the nearest
// foe in `foes` a charm can take, by distance_to_ob (a tie goes to the first
// in the list), or NULL. A foe a charm can take: never charmed, a living
// body, and not a hero a player is driving (POSSESS's "HERO RESISTS" rule).
// max_level < 0 = any level; otherwise only a foe at or below it. Draws
// nothing. Only the Gameplay Fixes branches call it.
walker * walker::nearest_charmable(std::list<walker*>& foes, short max_level)
{
	walker *best = NULL;
	Sint32 best_dist = 0;
	for(auto e = foes.begin(); e != foes.end(); e++)
	{
		walker *ob = *e;
		if (!ob || ob->real_team_num != 255 || ob->query_order() != ORDER_LIVING)
			continue;
		if (ob->user != -1 || ob->query_act_type() == ACT_CONTROL)
			continue;
		if (max_level >= 0 && ob->stats->level > max_level)
			continue;
		Sint32 dist = distance_to_ob(ob);
		if (!best || dist < best_dist)
		{
			best = ob;
			best_dist = dist;
		}
	}
	return best;
}

// port of the current game's be8a6d09 (#195), behind the setting: fix AH
// (#474). With Gameplay Fixes on a warded undead (BIT_INVINCIBLE, or an
// invulnerability potion running) is not turned, counted or rolled for;
// with it off only the family decides, as the classic kill loop did.
static bool turnable(walker *w)
{
	return w && (w->query_family() == FAMILY_SKELETON ||
	             w->query_family() == FAMILY_GHOST) &&
	       !(myscreen->gameplay_fixes &&
	         (w->stats->query_bit_flags(BIT_INVINCIBLE) || w->invulnerable_left != 0));
}

// Port of the current game's 7a2ff3cc (walker::undead_foes_in_range): the
// foes within range TURN UNDEAD could turn (skeleton or ghost). Draws
// nothing. The cleric bot's Gameplay Fixes gate asks it.
short walker::undead_foes_in_range(Sint32 range)
{
	short targets;
	short undead = 0;
	std::list<walker*> foes = myscreen->find_foes_in_range(myscreen->level_data.oblist, range,
	                                       &targets, this);
	for(auto e = foes.begin(); e != foes.end(); e++)
	{
		walker* w = *e;
		if (turnable(w))
			undead++;
	}
	return undead;
}

// Turns undead; ie, skeleton or ghost, within range
// Returns the number of dead destroyed
Sint32 walker::turn_undead(Sint32 range, Sint32 power)
{
	Sint32 killed = 0;
	short targets;

	std::list<walker*> deadlist = myscreen->find_foes_in_range(myscreen->level_data.oblist, range,
	                                       &targets, this);
	if (!targets)
		return -1;

	if (myscreen->gameplay_fixes)
	{
		// port of the current game's 7a2ff3cc: a ring with foes but nothing to
		// turn is refused before any roll, so the cast spends nothing (-2; -1
		// stays "nobody")
		bool any_undead = false;
		for(auto e = deadlist.begin(); e != deadlist.end(); e++)
		{
			walker* w = *e;
			if (turnable(w)) { any_undead = true; break; }
		}
		if (!any_undead)
			return -2;
	}
	// port of the current game's 7a2ff3cc: the classic roll strength is 40 per
	// px of the classic reach, 4 px per level: 160 per level. With the setting
	// on the reach may be wider, so the roll keeps the classic strength by the
	// level (power), and a wider ring never changes who resists.
	Sint32 roll_bound = myscreen->gameplay_fixes ? power*160 : range*40;

    for(auto e = deadlist.begin(); e != deadlist.end(); e++)
	{
	    walker* w = *e;
		if (turnable(w)) // end of if-check
		{
			if (random(roll_bound) > random(w->stats->level*10) )
			{
				w->dead = 1;
				w->stats->hitpoints = 0;
				//w->death();
				attack(w); // to generate bloodspot, etc.
				killed++;
			}
		}
	}
	
	return killed;
}

// *******************************************
//
//    MONSTER intellIGENCE ROUTINES
//
// *******************************************

// Basically, we check a direction for foes.
// If we find one, we init_fire.  If not,
// we do nothing. init_fire will take care of
// turning us if we need it.
short walker::fire_check(short xdelta, short ydelta, FireCheckDenial* denial)
{
	walker  *weapon = NULL;
	//  short newx=0, newy=0;
	short i, loops;
	short xdir = 0;
	short ydir = 0;
	Sint32 distance;
	short targetdir;

	// Reports the denial stage to callers that ask (default: nobody).
	// Same checks, same order, same RNG draws as always.
	const auto deny = [denial](FireCheckDenial why) {
		if (denial != NULL)
			*denial = why;
	};
	deny(FireCheckDenial::None);

	// Allow generators to 'always' succeed
	if (order == ORDER_GENERATOR)
		return 1;

	weapon = create_weapon();
	if (!weapon)
	{
		deny(FireCheckDenial::NoFoe);
		return 0;
	}
	set_weapon_heading(weapon); // set lastx, lasty based on our facing...
	weapon->collide_ob = NULL;
	// Based on facing, we alter the weapon's proposed
	//   size so the collision check is fooled into checking
	//   a Sint32 strip equal to the lineofsight times the size
	//   of the weapon.
	if (!foe)     // nobody to fire at?
	{
		//Log("fire check, no foe.\n");
		//this does happen! but it appears harmless
		deny(FireCheckDenial::NoFoe);
		return 0;
	}

	// The reach gate runs before the NO_RANGED / magic gates so that a
	// NoRanged or NoMagic denial always means "the foe IS within this
	// weapon's reach" — the COMMAND_ATTACK melee loop keys off that to
	// face a bump-range foe instead of sliding around it (guard-standoff
	// fix, 2026-07-07). Every reordered gate returns the same 0 and no
	// gate consumes RNG, so all other callers see identical behavior.
	distance = distance_to_ob(foe);
	if (distance > (Sint32) ( (Sint32) weapon->stepsize * (Sint32) weapon->lineofsight) )
	{
		weapon->dead = 1;
		deny(FireCheckDenial::OutOfRange);
		return 0;
	}

	if (stats->query_bit_flags(BIT_NO_RANGED))
	{
		weapon->dead=1;
		deny(FireCheckDenial::NoRanged);
		return 0;
	}

	if (stats->weapon_cost > stats->magicpoints)
	{
		weapon->dead = 1;
		deny(FireCheckDenial::NoMagic);
		return 0;
	}

	targetdir = facing(xdelta,ydelta);
	if (targetdir != curdir)
	{
		//         turn(targetdir);
		weapon->dead = 1;
		deny(FireCheckDenial::Facing);
		return 0;
	}

	if (xdelta != 0)
		xdir = xdelta / abs(xdelta);

	if (ydelta != 0)
		ydir = ydelta / abs(ydelta);

	/* // why are we assuming walls don't matter in these two cases?
	  if (!xdelta || !ydelta) // aligned on a major axis
	  {
	         weapon->dead = 1;
	         return 1;
	  }
	 
	  if ( abs( abs(xdelta) - abs(ydelta) ) < 3)
	  {
	         weapon->dead = 1;
	         return 1;
	  }
	  else
	  {
	         weapon->dead = 1;
	//         return 0;
	  }
	*/

	// Run weapon through where it would go if all went well ..
	// Gameplay Fixes BD (#538): with the setting on the ray is the shot's own
	// flight (line_check_flight); off, the classic loop below, which places the
	// test weapon 0, 1, 3, 6, 10 ... steps out.
	{
		short flown = line_check_flight(weapon, denial);
		if (flown >= 0)
			return flown;
	}
	for (i=0; i < weapon->lineofsight; i++)
	{
		weapon->setxy(weapon->xpos + i*weapon->lastx,
		              weapon->ypos + i*weapon->lasty);
		if ( !myscreen->query_grid_passable(weapon->xpos, weapon->ypos, weapon) )
		{
			// we hit a wall, so fail
			weapon->dead = 1;
			deny(FireCheckDenial::WallBlocked);
			return 0;
		}
		if ( !myscreen->query_object_passable(weapon->xpos, weapon->ypos, weapon) )
		{
			// we hit an enemy, so good!
			weapon->dead = 1;
			return 1;
		}
	}
	// By this point, we should have won or lost .. fail if we went our
	// range and didn't hit anyone ..
	weapon->dead = 1;
	deny(FireCheckDenial::RayMiss);
	return 0;

	// Determine # of loops to look for guy
	if ( abs(xdelta) > abs(ydelta) )
		loops = abs(xdelta);
	else
		loops = abs(ydelta);

	// * 16 is to match with grid coords
	for (i=0; i <= loops; i+=8)  // half a grid square
		if ( !myscreen->query_grid_passable(xpos+i*xdir, ypos+i*ydir, weapon) )
		{
			weapon->dead = 1;
			//foe = NULL;  // can't hit this guy
			//stats->try_command(COMMAND_RANDOM_WALK, random(8));
			return 0;
		}
	weapon->dead = 1;

	// We have a good chance of hitting, so ..
	return 1;

}

/****************************************************
*
*  Act routines (static)
*
****************************************************/

short
walker::act_generate()
{
	if ( myscreen->level_data.numobs < MAXOBS &&
	        (random(stats->level*3) > (random(300+(myscreen->level_data.numobs*8)) ) )
	   )
	{
		lastx = 1 - static_cast<int>(random(3));
		lasty = 1 - static_cast<int>(random(3));
		if (!lastx && !lasty)
			lastx = 1;
		init_fire(lastx, lasty);
		//    lastx = 0;
		//    lasty = 0;
		stats->hitpoints++;
		if (stats->hitpoints > stats->max_hitpoints)
			stats->hitpoints--;
	}
	return 1;
}

short
walker::act_fire()
{
	if (!(lineofsight--)) // this is the range of the weapon
	{
		dead = 1;
		death();
	}
	else
	{
		// One step (flight_step): a step the weapon could not take, or any
		// step of a NO_COLLIDE weapon, strikes the live body it met; an
		// ordinary weapon is spent by a step it could not take or that struck,
		// a NO_COLLIDE one by every step, unless it is IMMORTAL. (Port of the
		// current game's b0a1001d8: the same statements, the step written once
		// for the shot and for the line check that predicts it.)
		short step = flight_step();
		// Hit the collide_ob;
		if (step == 1)
		{
			attack(collide_ob);
		}
		if ((step != 0 || stats->query_bit_flags(BIT_NO_COLLIDE)) &&
		        !stats->query_bit_flags(BIT_IMMORTAL))
		{
			dead = 1;
			death();
		}
	}
	return 1;
}

short
walker::act_guard()
{

	// Check all directions for foes
	//   if we find one, fire
	//              if (fire_check(lastx, lasty) ||
	//                       fire_check(lasty, lastx) ||
	//                       fire_check(-lasty, -lastx) ||
	//                       fire_check(-lastx, -lasty))
	foe = myscreen->find_near_foe(this);
	if (foe)
	{
		curdir = (char) facing(foe->xpos - xpos, foe->ypos-ypos);
		stats->try_command(COMMAND_FIRE,random(30));
		return 1;
	}
	else
		return 0;
}

short
walker::act_random()
{
	short newx, newy;
	short xdist, ydist;

	// Specially put in to attempt to make enemy harder
	//if (random(sizex/GRID_SIZE)) return 0;

	// Find our foe
	if (!random(70) || (!foe))
		foe = myscreen->find_far_foe(this);
	if (!foe)
		return stats->try_command(COMMAND_RANDOM_WALK,20);

	xdist = foe->xpos - xpos;
	ydist = foe->ypos - ypos;

	// If foe is in firing range, turn and fire
	if (abs(xdist) < lineofsight*GRID_SIZE &&
	        abs(ydist) < lineofsight*GRID_SIZE)
	{
		if (fire_check(xdist, ydist))
		{
			init_fire(xdist, ydist);
			stats->set_command(COMMAND_FIRE, random(24), xdist, ydist);
			return 1;
		}
		else
			// Nearest foe is blocked
			//foe = NULL;
			turn(facing(xdist,ydist));
	}

	// Otherwise, try to walk toward foe
	newx = 0;
	newy = 0;

	if (foe)
	{
		newx = xdist;    // total horizontal distance..
		if (newx)                      // If it's not 0, then get
			newx = newx / abs(newx);       // the normal of it..

		newy = ydist;
		if (newy)
			newy = newy / abs(newy);
	}  // end of if we had a foe ..
	else
	{
		while ( !newx && !newy)
		{
			newx = (1-random(3));   // Walk in some random direction
			newy = (1-random(3));   // other than 0,0 :)
		}
	}

	// If blocked
	collide_ob = NULL;

	// We can slide now, so always just walkstep, NOT using
	// stepsize ..
	return walkstep(newx, newy);
	//    return 1;
}

// Returns the spaces 'clear' around us, out of a maximum
// of eight ..
short walker::spaces_clear()
{
	short count = 0;
	short i, j;

	for (i=-1; i < 2; i++)
		for (j=-1; j < 2; j++)
			if (i || j) // don't check our own location
				if (myscreen->query_passable(xpos+(i*sizex), ypos+(j*sizey), this) )
					count++;

	return count;
}

void walker::transfer_stats(walker  *newob)
{
	guy  *newguy;
	short i;

	// First do the 'stats' stuff ..
	newob->stats->hitpoints = stats->hitpoints;
	newob->stats->max_hitpoints = stats->max_hitpoints;
	newob->stats->heal_per_round = stats->heal_per_round;
	newob->stats->max_heal_delay = stats->max_heal_delay;
	// Magic..
	newob->stats->magicpoints = stats->magicpoints;
	newob->stats->max_magicpoints = stats->max_magicpoints;
	newob->stats->magic_per_round = stats->magic_per_round/2;
	newob->stats->max_magic_delay = stats->max_magic_delay;

	newob->stats->level = stats->level;
	newob->stats->frozen_delay = stats->frozen_delay;
	for (i=0; i < 5; i++)
		newob->stats->special_cost[i] = stats->special_cost[i];
	newob->stats->weapon_cost = stats->weapon_cost;

	newob->stats->bit_flags = stats->bit_flags;
	newob->stats->delete_me = stats->delete_me;

	// Do we have a 'guy' ?
	if (myguy)
	{
		newguy = new guy();
		strcpy(newguy->name, myguy->name);
		newguy->strength = myguy->strength;
		newguy->constitution = myguy->constitution;
		newguy->dexterity = myguy->dexterity;
		newguy->intelligence = myguy->intelligence;
		newguy->set_level_number(myguy->get_level());
		newguy->armor = myguy->armor;
		newguy->exp = myguy->exp;
		// 'Kill-stats'
		newguy->kills = myguy->kills;
		newguy->level_kills = myguy->level_kills;
		newguy->total_damage = myguy->total_damage;
		newguy->total_hits = myguy->total_hits;
		newguy->total_shots = myguy->total_shots;
		
		newguy->scen_damage = myguy->scen_damage;
		newguy->scen_kills = myguy->scen_kills;
		newguy->scen_damage_taken = myguy->scen_damage_taken;
		newguy->scen_min_hp = myguy->scen_min_hp;
		newguy->scen_shots = myguy->scen_shots;
		newguy->scen_hits = myguy->scen_hits;
		
		newob->myguy = newguy;
	}
}

// change picture, etc. but NOT stats (use transfer_stats for that)

void walker::transform_to(char whatorder, char whatfamily)
{
	PixieData data;
	short xcenter, ycenter;
	short tempxpos, tempypos;
	short reset = 0;
	short tempact = query_act_type();;

	// First remove us from the collision table..
	myobmap->remove(this);

	if (order == whatorder) // same object type
	{
		reset = 1;
		tempact = query_act_type();
	}

	// Reset bit flags
	stats->clear_bit_flags();

	// Do this before resetting graphic so illegal
	//  family values don't try to set graphics.
	//  order and family are only set if legal
	myscreen->set_walker(this, whatorder, whatfamily);

	// Reset the graphics
	data = myscreen->level_data.myloader->graphics[PIX(order, family)];
	facings = data.data;
	bmp = data.data;
	frames = data.frames;
	frame = 0;
	cycle = 0;

	// Deal with resizing and centering ..
	xcenter = xpos + sizex/2;
	ycenter = ypos + sizey/2;

	sizex = data.w;
	sizey = data.h;
	size = sizex*sizey;

	tempxpos = xcenter - sizex/2;
	tempypos = ycenter - sizey/2;


	if (reset)
		set_act_type(tempact);

	setxy(tempxpos, tempypos);  // automatically re-adds us to the list ..
	// set_frame(ani[curdir+ani_type*NUM_FACINGS][cycle]);
	// Don't manually set the frame here -- it can break circles
	// of protection, etc., which are special cases .. instead:
	set_frame(0);
	animate();
}


// death is called when an object dies (or weapon destructed, etc.)
// for special effects ..
short walker::death()
{
	// Note that the 'dead' variable should ALREADY be set by the
	// time this function is called, so that we can easily reverse
	// the decision :)
	walker  *newob = NULL;
	Sint32 i;

	if (death_called)
		return 0;

	death_called = 1;

	if (myguy) // were we a real character?  Then make a heart ..
	{
		newob = myscreen->level_data.add_ob(ORDER_TREASURE, FAMILY_LIFE_GEM, 1);
		newob->stats->hitpoints = myguy->query_heart_value();
		newob->stats->hitpoints *= 0.75 / 2;  // 75%, divided by 2, since score is doubled at end of level
		newob->team_num = team_num;
		newob->center_on(this);
	}

	switch (order)
	{
		case ORDER_LIVING:
			if (   (team_num == 0 || myguy) // our team
			        && (myscreen->level_data.type & SCEN_TYPE_SAVE_ALL)
			        && (strlen(stats->name)) // we were named
			   )
				return myscreen->endgame(SCEN_TYPE_SAVE_ALL); // failed
			switch (family)
			{
				case FAMILY_FIREELEMENTAL:  // make us explode
					dead = 0;
					stats->magicpoints += stats->special_cost[1];
					special();
					dead = 1;
					break;
				case FAMILY_SLIME: // shrink to medium ..
					dead = 1;
					//transform_to(ORDER_LIVING, FAMILY_MEDIUM_SLIME);
					newob = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_MEDIUM_SLIME);
					newob->team_num = team_num;
					newob->stats->level = stats->level;
					newob->set_difficulty(stats->level);
					newob->foe = foe;
					newob->leader = leader;
					if (strlen(stats->name))
						strcpy(stats->name, newob->stats->name);
					if (myguy)
					{
						newob->myguy = myguy;
						myguy = NULL;
					}
					newob->center_on(this);
					stats->hitpoints = stats->max_hitpoints;
					break;
				case FAMILY_MEDIUM_SLIME: // shrink to small ..
					dead = 1;
					//transform_to(ORDER_LIVING, FAMILY_SMALL_SLIME);
					newob = myscreen->level_data.add_ob(ORDER_LIVING, FAMILY_SMALL_SLIME);
					newob->team_num = team_num;
					newob->stats->level = stats->level;
					newob->set_difficulty(stats->level);
					newob->foe = foe;
					newob->leader = leader;
					if (strlen(stats->name))
						strcpy(stats->name, newob->stats->name);
					if (myguy)
					{
						newob->myguy = myguy;
						myguy = NULL;
					}
					newob->center_on(this);
					stats->hitpoints = stats->max_hitpoints;
					break;
				case FAMILY_GHOST:     // Undead don't leave bloodspots ..
				case FAMILY_SKELETON:
				case FAMILY_GIANT_SKELETON:
				case FAMILY_TOWER1:    // neither do towers
					break;
				default:
					generate_bloodspot();
					break;
			}  // end of family switch
			break;  // end of order livings case
		case ORDER_GENERATOR:  // go up in flames :>
			for (i=0; i < 4; i++)
			{
				newob = myscreen->level_data.add_ob(ORDER_FX, FAMILY_EXPLOSION, 1);
				if (!newob) // failsafe
					break;
				newob->team_num = team_num;
				newob->stats->level = stats->level;
				newob->ani_type = ANI_EXPLODE;
				newob->setxy(xpos+random(sizex-8)+4, ypos+4+random(sizey-8) );
				newob->damage = stats->level*2;
				newob->set_frame(random(3));
				if (on_screen())
					myscreen->soundp->play_sound(SOUND_EXPLODE);
			}
			break;
		case ORDER_FX:
			//case ORDER_TREASURE:
			Log("Effect dying in walker?\n");
			break;          // end of effect object case
		default:
			break;
	}  // end of switching orders

	return 1;
}

// Generates bloodspot for desired walker...
void walker::generate_bloodspot()
{
	walker  *bloodstain;
	//char  *data;
	// Make permanent stain:

	dead = 1; // just in case ..

	bloodstain = myscreen->level_data.add_fx_ob(ORDER_TREASURE, FAMILY_STAIN);
	bloodstain->ignore = 1;
	transfer_stats(bloodstain);

	bloodstain->order  = ORDER_TREASURE;
	bloodstain->family = FAMILY_STAIN;
	bloodstain->stats->old_order = order;
	bloodstain->stats->old_family= family;

	bloodstain->team_num = team_num;
	bloodstain->dead = 0;
	bloodstain->setxy(xpos, ypos);
	//data = myscreen->myloader->graphics[PIX(ORDER_TREASURE, FAMILY_STAIN)];
	// We can't select other 'bloodspot' frames, because set_frame
	// appears to check the order and family and reset our picture
	// to a living guy .. we need to find a way around this ..
	bloodstain->set_frame(random(4));  // has no effect yet ..
	bloodstain->ani_type = ANI_WALK;
	//bloodstain->bmp = (char *) (data+3); // our image

}

short walker::eat_me(walker  * eater)
{
	if (eater)
		Log("EATING A NON-TREASURE!\n");
	return 0;
}

void walker::set_direct_frame(short whichframe)
{
	PixieData data;
	frame = whichframe;

	data = myscreen->level_data.myloader->graphics[PIX(order, family)];
	bmp = data.data + frame*size;

}

walker * walker::do_summon(char whatfamily, unsigned short lifetime)
{
	if (whatfamily || lifetime)
		Log("Should not be hitting walker::do_summon!\n");
	return NULL;
}

short walker::check_special()
{
	Log("Should not be hitting walker::check_special\n");
	return 0;
}

// Center us on target walker
void walker::center_on(walker  *target)
{
	short newx, newy;

	// First get the center of our target ..
	newx = target->xpos + target->sizex/2;
	newy = target->ypos + target->sizey/2;

	// Now adjust for our position ..
	newx -= sizex/2;
	newy -= sizey/2;

	// Now set our position ..
	setxy(newx, newy);
}

void walker::set_difficulty(Uint32 whatlevel)
{
	Uint32 temp, dif1;

	dif1 = difficulty_level[current_difficulty];

	switch (order)
	{
		case ORDER_GENERATOR:
			temp = 100*whatlevel;
			temp = (temp * dif1) / 100;
			stats->hitpoints = temp;
			// Mirrored from the branch (issue #178): a generator's fighting
			// HP is also its denominator. e761 set hitpoints alone and left
			// max_hitpoints on the loader base (0 for tower/bones/treehouse),
			// so every generator ran at hp > max_hp. Kept in step with
			// src/gameplay/walker.cpp so a companion recapture stays
			// comparable; no parity scenario reaches this arm today, which is
			// why every golden is byte-identical across the change.
			stats->max_hitpoints = temp;
			break;
		default:  // adjust standard settings for the rest ..
			if (team_num != 0)  // do all EXCEPT player characters
			{
				stats->max_hitpoints = (stats->max_hitpoints*dif1) / 100.0f;
				stats->max_magicpoints = (stats->max_magicpoints*dif1) / 100.0f;
				damage = (damage * dif1) / 100.0f;
			}
			break;
	}

	return;
}

Sint32 walker::distance_to_ob(walker  * target)
{
	//Sint32 xdelta,ydelta;

	//xdelta = (Sint32) (target->xpos - xpos) +
	//         (Sint32) ( (target->sizex - sizex) / 2 );
	//ydelta = (Sint32) (target->ypos - ypos) +
	//         (Sint32) ( (target->sizey - sizey) / 2 );
	//return (Sint32) (xdelta*xdelta + ydelta*ydelta);
	return ( abs(target->xpos - xpos) + abs(target->ypos - ypos) );

}

Sint32 walker::distance_to_ob_center(walker * target)
{
	Sint32 xdelta,ydelta;

	xdelta = (Sint32) (target->xpos - xpos) +
	         (Sint32) ( (target->sizex - sizex) / 2 );
	ydelta = (Sint32) (target->ypos - ypos) +
	         (Sint32) ( (target->sizey - sizey) / 2 );
	return (Sint32) (xdelta*xdelta + ydelta*ydelta);
}

unsigned char walker::query_team_color()
{
	// Debugging ..
	//if (foe && !foe->dead)
	return (unsigned char) (team_num*16+40);
	//else
	//  return (unsigned char) (7*16 + 40);
}

Sint32 walker::is_friendly(walker *target)
{
	// is_friendly determines if _target_ is "friendly"
	// towards this walker.

	// In case we're passed a null pointer somehow,
	// we're always unfriendly :)
	if (target == NULL)
		return 0;
	// If either of us is dead, we're also unfriendly :)
	if (dead || target->dead)
		return 0;

	// port of the current game's 497a97652 (Gameplay Fixes AZ, #502): the side
	// question is sides_friendly, which a blast asks without the dead test
	// above.
	return sides_friendly(target);
}

// port of the current game's 0cae0cd11 (Gameplay Fixes AZ, #502, its
// walker::fights_for_team): with the setting on a walker fights for the
// colour it wears, except a thing that rides the walker who owns it
// (rides_owner: a circle of protection, a boomerang, a mace, the ghost's
// scare, a returning knife's probe, the F2 cheat's shield), which goes with
// him: while he lives it fights for his colour now, one hop, no further. A
// rider whose walker is gone or dead, or that owns itself, fights for its own
// colour. Read only with the setting on (the callers gate it); no mark is
// written with the setting off.
unsigned char walker::fights_for_team()
{
	if (rides_owner && owner && owner != this && !owner->dead)
		return owner->team_num;
	return team_num;
}

// port of the current game's 497a97652 (Gameplay Fixes AZ, #502): is_friendly's
// side question without its dead test. With the setting on every walker fights
// for the colour it wears, a rider for its walker's (fights_for_team): the heads
// still decide the allied mode below (whose walker is a hero's is a question
// about persons), and the colours compared are fights_for_team's. Off: the
// classic climbs and compares, in the classic order.
Sint32 walker::sides_friendly(walker *target)
{
	//short allied_mode;
	short has_myguy;
	walker *headguy;
	walker *headus, *headtarget;

	// who's the top on our chains (ie, weapon->summoned->mage)
	// First us ..
	if (myscreen->gameplay_fixes)
	{
		// port of the current game's d7e20962 (Gameplay Fixes AP): friendliness
		// reads the one climb's head, through a dead owner; since Gameplay Fixes
		// AZ the head names only whose walker is a hero's, and the colours are
		// the ones each walker fights for.
		headus = chain_head();
		headtarget = target->chain_head();
	}
	else
	{
		headguy = this;
		while (headguy->owner && (headguy->owner->dead == 0) && (headguy->owner != headguy) && !headguy->charmed_head() )
			headguy = headguy->owner;
		headus = headguy;
		// Now our target ..
		headguy = target;
		while (headguy->owner && (headguy->owner->dead == 0) && (headguy->owner != headguy) && !headguy->charmed_head() )
			headguy = headguy->owner;
		headtarget = headguy;
	}

	// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes AZ):
	// the colours compared below; with the setting on the colour each walker
	// fights for.
	unsigned char usteam = myscreen->gameplay_fixes ? fights_for_team() : headus->team_num;
	unsigned char targetteam = myscreen->gameplay_fixes ? target->fights_for_team() : headtarget->team_num;

	// First, get our allied setting from screen ..
	// 0 is "enemy," and non-zero is "friendly"
	//allied_mode = myscreen->allied_mode;

	// Now, if we or the target don't contain a "myguy" pointer,
	// then we don't care about allied_mode, and we'll
	// treat our state as always in 'enemy' mode
	if (headtarget->myguy == NULL && headus->myguy == NULL)
		has_myguy = 0;
    else if(headtarget->myguy == NULL || headus->myguy == NULL)
        has_myguy = 2;
	else
		has_myguy = 1;

	// Is allied mode set to zero (enemy)?
	// If so, then if our team numbers don't match,
	// we are not friendly
	if (myscreen->save_data.allied_mode == 0 || has_myguy == 0)
	{
		return (usteam == targetteam);
	}

	// Allied
	if(has_myguy == 2)
    {
        // One person is missing a myguy pointer.
        // The one with a myguy pointer is owned by a player.
        // If the other person belongs to team 0 (red), then they are friendly.
        return (headtarget->myguy == NULL && targetteam == 0) || (headus->myguy == NULL && usteam == 0);
    }

	// If we're in 'friendly' mode, then everyone with
	// a "myguy" pointer (a real, saved character)
	// is friendly to each other ..
	// By now we know that both us and the target have
	// myguy's, so we're friendly
	return 1;
}

Sint32 walker::is_friendly_to_team(unsigned char team)
{
	// is_friendly_to_team determines if _team_ is "friendly"
	// towards this walker.
	//short allied_mode;
	short has_myguy;
	walker *headguy;
	walker *headus;
	
	// If dead, we're also unfriendly :)
	if (dead)
		return 0;

	// who's the top on our chains (ie, weapon->summoned->mage)
	// First us ..
	if (myscreen->gameplay_fixes)
	{
		// port of the current game's d7e20962 (Gameplay Fixes AP): the one
		// climb's head, through a dead owner.
		headus = chain_head();
	}
	else
	{
		headguy = this;
		while (headguy->owner && (headguy->owner->dead == 0) && (headguy->owner != headguy) && !headguy->charmed_head() )
			headguy = headguy->owner;
		headus = headguy;
	}
	
	// First, get our allied setting from screen ..
	// 0 is "enemy," and non-zero is "friendly"
	//allied_mode = myscreen->allied_mode;

	// Now, if we or the target don't contain a "myguy" pointer,
	// then we don't care about allied_mode, and we'll
	// treat our state as always in 'enemy' mode
	if (headus->myguy == NULL)
		has_myguy = 0;
	else
		has_myguy = 1;

	// Is allied mode set to zero (enemy) or were we not hired (!myguy)?
	// If so, then our team number must match.
	if (myscreen->save_data.allied_mode == 0 || has_myguy == 0)
	{
		// port of the current game's 497a97652 and 0cae0cd11 (Gameplay Fixes
		// AZ): with the setting on the colour the walker fights for; the
		// hired-guy branch below asks the head's record.
		return ((myscreen->gameplay_fixes ? fights_for_team() : headus->team_num) == team);
	}
	
	// If we're a hired guy in allied mode, then we're friendly with team 0 (red)
	return (has_myguy == 1 && team == 0);
}

// The pad table of fire(): where the weapon it creates is placed, one pixel
// outside this walker's box on the side facing(lastx, lasty) names. fire(),
// set_weapon_heading() and fire_pad_answer() read it: one rule. (port of the
// current game's 15053f4a and 55138099)
void walker::weapon_pad(walker *weapon, short *px, short *py)
{
	weapon_pad(weapon, px, py, facing(lastx, lasty));
}

// The pad table for the facing `dir` (port of the current game's 3d9dcdcd8).
void walker::weapon_pad(walker *weapon, short *px, short *py, short dir)
{
	Sint32 x = weapon->xpos;
	Sint32 y = weapon->ypos;
	switch(dir)
	{
		case FACE_RIGHT:
			x = xpos+sizex+1;
			y = ypos+(sizey - weapon->sizey)/2;
			break;
		case FACE_LEFT:
			x = xpos - weapon->sizex-1;
			y = ypos+(sizey-weapon->sizey)/2;
			break;
		case FACE_DOWN:
			x = xpos+(sizex-weapon->sizex)/2;
			y = ypos+sizey+1;
			break;
		case FACE_UP:
			x = xpos+(sizex-weapon->sizex)/2;
			y = ypos - weapon->sizey-1;
			break;
		case FACE_UP_RIGHT:
			x = xpos+sizex+1;
			y = ypos-weapon->sizey-1;
			break;
		case FACE_UP_LEFT:
			x = xpos - weapon->sizex-1;
			y = ypos-weapon->sizey-1;
			break;
		case FACE_DOWN_RIGHT:
			x = xpos+sizex+1;
			y = ypos + sizey+1;
			break;
		case FACE_DOWN_LEFT:
			x = xpos - weapon->sizex-1;
			y = ypos+sizey+1;
			break;
	}
	// setxy(short, short) narrows the same way
	*px = (short) x;
	*py = (short) y;
}

// The pad fire() would place a weapon on, probed quietly: the same spot
// (weapon_pad), the same weapon rules (own-team bodies pass; an enemy living
// or a generator blocks, and with the setting on an enemy door, Gameplay
// Fixes BM; an enemy tree or weapon in flight, and off a door, passes a
// quiet weapon probe, the weapon-vs-weapon arm coming before the door arm),
// no walker made, no draw (an arrow slit is passable at the pad's distance),
// nothing eaten or opened. The grid half is asked first, then the bodies, as
// the loud query_passable asks them. A bot gate's question. (port of the
// current game's 15053f4a and 6ae833d7)
short walker::fire_pad_answer(short weapon, bool weapons_block)
{
	if (query_order() != ORDER_LIVING || !myscreen)
		return 3;
	short fam = (weapon >= 0) ? weapon : (short) current_weapon;
	loader *ld = myscreen->level_data.myloader;
	if (!ld || !ld->graphics[PIX(ORDER_WEAPON, fam)].valid())
		return 3;
	walker probe(ld->graphics[PIX(ORDER_WEAPON, fam)], true);
	ld->set_walker(&probe, ORDER_WEAPON, fam);
	probe.owner = this;          // the chain create_weapon gives it: is_friendly reads it
	probe.team_num = team_num;
	short px = 0, py = 0;
	weapon_pad(&probe, &px, &py);
	probe.xpos = px;             // the plain fields: never setxy, which
	probe.ypos = py;             // would file the probe in the obmap
	if (!myscreen->query_grid_passable(px, py, &probe, true))
		return 1;
	if (!myscreen->query_object_passable(px, py, &probe, true))
		return 2;
	// port of the current game's b5e29f3c (Gameplay Fixes AV, #451): asked strictly, an enemy
	// weapon in flight or grown tree on the pad (setting off, a door too) is in the way: fire()
	// meets it on 4 rolls in 10 (a door, setting on: 2, above, Gameplay Fixes BM)
	if (weapons_block && !myscreen->query_object_passable(px, py, &probe, true, true))
		return 4;
	return 0;
}

// fire_pad_answer's yes: the weapon would fly.
bool walker::fire_pad_clear(short weapon, bool weapons_block)
{
	return fire_pad_answer(weapon, weapons_block) == 0;
}

// port of the current game's 55596283 (Gameplay Fixes AD): with the setting
// on a charmed walker heads its own chain for the charm's length. charm_left
// is the charm's clock: CHARM and MIND CONTROL set it with the colour, the
// act counts it down and puts the team back when it runs out. Its owner (a
// tent, a bones pile or the caster that summoned it) stays on the old side,
// and the alliance follows the walker's own colour until the charm ends.
// Off, the climbs pass through it as always.
bool walker::charmed_head()
{
	return myscreen->gameplay_fixes && charm_left > 0;
}

// port of the current game's d7e20962 (Gameplay Fixes AP): the one owner-chain
// climb, through a dead owner, stopping at a self-loop and a charmed head.
walker* walker::chain_head()
{
	walker* head = this;
	while (head->owner && head->owner != head && !head->charmed_head())
		head = head->owner;
	return head;
}

// Gameplay Fixes T: where a raise's body stands (port of the current game's
// d80a7faa, packs/core/lib/corpses.lua raise_spot). The stains are walked
// nearest first; the body is probed, not the stain, with its own box and
// flags, the caster blocking it like any body; nothing is drawn or eaten.
short walker::raise_spot(Sint32 range, short body_family, walker **stain, short *sx, short *sy)
{
	std::vector<walker*> stains = myscreen->find_blood_in_reach(this);
	for (size_t i = 0; i < stains.size(); i++)
	{
		walker *blood = stains[i];
		if (distance_to_ob(blood) < range)
		{
			char fam;
			if (body_family >= 0)
				fam = (char) body_family;
			else if (is_friendly(blood))
				fam = blood->stats->old_family;
			else
				fam = FAMILY_GHOST;
			if (myscreen->body_spot_near(ORDER_LIVING, fam, blood->xpos, blood->ypos, 16, sx, sy))
			{
				*stain = blood;
				return 1;
			}
		}
	}
	return 0;
}

// port of the current game's bf79ee0f (Gameplay Fixes AR, #435): room on fire()'s pad for a
// summon of this walker's own (owned by it, on its team), the cast's own query_passable,
// asked quietly with a detached body of that family (never this walker's own body, #423)
bool walker::pad_room(char order, char family, short weapon)
{
	if (query_order() != ORDER_LIVING || !myscreen)
		return false;
	short fam = (weapon >= 0) ? weapon : (short) current_weapon;
	loader *ld = myscreen->level_data.myloader;
	if (!ld || !ld->graphics[PIX(ORDER_WEAPON, fam)].valid() || !ld->graphics[PIX(order, family)].valid())
		return false;
	walker probe(ld->graphics[PIX(ORDER_WEAPON, fam)], true);
	ld->set_walker(&probe, ORDER_WEAPON, fam);
	probe.owner = this;
	probe.team_num = team_num;
	short px = 0, py = 0;
	weapon_pad(&probe, &px, &py);
	walker body(ld->graphics[PIX(order, family)], true);
	ld->set_walker(&body, order, family);
	body.owner = this;
	body.team_num = team_num;
	body.xpos = px;   // the plain fields: never setxy, which would file the body in the obmap
	body.ypos = py;
	return myscreen->query_passable(px, py, &body, true);
}

// One step of a weapon in flight (walker.h): 0 flew, 1 struck, 2 stopped.
// A step the weapon could not take (it met a body or a wall), or any step of
// a NO_COLLIDE weapon, has struck the live body that step met; a wall, the
// map's edge or a corpse is no strike. (Port of the current game's
// b0a1001d8.)
short walker::flight_step()
{
	bool walked = walk();
	if ((!walked || stats->query_bit_flags(BIT_NO_COLLIDE)) && collide_ob && !collide_ob->dead)
		return 1;
	return walked ? 0 : 2;
}

// Gameplay Fixes BD (#538; port of the current game's 2b36b5d09):
// fire_check's ray, flown the way the shot flies (walker.h). The classic loop
// places its test weapon 0, 1, 3, 6, 10 ... steps out, each spot cut to a
// whole pixel, so it steps over a body the shot would strike and over a
// one-tile wall the shot would stop on. With the setting on the check asks
// the pad first, as fire() does (terrain there refuses, a body there
// passes), then flies the steps a fresh shot moves, lineofsight - 1 (fire()
// gives a fresh shot a facing its first act only turns to), each the shot's
// own step: a step that strikes a live body passes, a step stopped by a wall
// or the map's edge refuses, and when the steps run out the check refuses.
// From the pad on, an arrow slit is open to the check and draws nothing
// (screen::slit_open_for, read where the gamble is rolled): the shot itself
// takes the slit's gamble. This game has no mode ball, so the current game's
// questions about one are absent here.
// Gameplay Fixes BF (port of the current game's e205957c6): an enemy door on
// the shot's path refuses the check, as a wall does, unless it is the
// shooter's foe. The test weapon meets that door as the shot does (Gameplay
// Fixes BM, port of the current game's d51a995e1).
// With every_door_stops (port of the current game's 3d9dcdcd8) every live
// enemy door refuses it, the shooter's foe included.
short walker::line_check_flight(walker* weapon, FireCheckDenial* denial, bool every_door_stops)
{
	if (!myscreen->gameplay_fixes)
		return -1;
	short lands = 0;
	FireCheckDenial why = FireCheckDenial::RayMiss;
	// A live enemy door stops it with no clash roll, as it stops the shot
	// (Gameplay Fixes BM).
	myscreen->slit_open_for = weapon;
	// Gameplay Fixes BF: what stopped the test weapon (its collide_ob, which
	// the door arm of ob_pass_check records) is a live enemy door that is not
	// the shooter's own foe, or with every_door_stops any live enemy door. A
	// door of the shooter's side never stops it: ob_pass_check lets a weapon
	// pass its own side. A door is walker::is_door, which asks the order too,
	// since a golem's family number is a door's.
	const auto stopped_by_a_door = [&]() {
		walker* met = weapon->collide_ob;
		return met != NULL && !met->dead && met->is_door() &&
		       (every_door_stops || met != foe);
	};
	if (!myscreen->query_grid_passable(weapon->xpos, weapon->ypos, weapon))
		why = FireCheckDenial::WallBlocked;
	else
	{
		weapon->collide_ob = NULL;  // as fire_check did: the pad reads this question's answer
		if (!myscreen->query_object_passable(weapon->xpos, weapon->ypos, weapon))
		{
			// Gameplay Fixes BF: a pad held by a live enemy door that is not
			// the shooter's foe refuses (WallBlocked: to a shot a shut door is
			// a wall); a door that is the foe, and every other body, passes, a
			// golem too though its family number is a door's.
			if (stopped_by_a_door())
				why = FireCheckDenial::WallBlocked;
			else
			{
				lands = 1;
				why = FireCheckDenial::None;
			}
		}
		else
		{
			// the test weapon is pointed along its heading, so walk() steps at once
			weapon->curdir = (char) weapon->facing(weapon->lastx, weapon->lasty);
			for (short step = 1; step < weapon->lineofsight; ++step)
			{
				weapon->collide_ob = NULL;  // weap::act clears it before every act
				short met = weapon->flight_step();
				if (met == 1)
				{
					// Gameplay Fixes BF: a step struck by a live enemy door
					// that is not the shooter's foe refuses (WallBlocked), as
					// a step a wall stops does; a door that is the foe passes,
					// as every foe does (a level script or a mod can name one;
					// with the setting on a blow that lands on a door names
					// none, walker::attack); a golem, whose family number is a
					// door's, passes as every other body does.
					if (stopped_by_a_door())
						why = FireCheckDenial::WallBlocked;
					else
					{
						lands = 1;
						why = FireCheckDenial::None;
					}
					break;
				}
				if (met == 2)
				{
					why = FireCheckDenial::WallBlocked;
					break;
				}
			}
		}
	}
	myscreen->slit_open_for = NULL;
	weapon->dead = 1;
	if (denial)
		*denial = why;
	return lands;
}

// A door: a body of weapon order and the door's family. A golem's family
// number is a door's (both are 18), so the order is asked as well. The three
// rules of Gameplay Fixes BF ask it (port of the current game's 3fe15190e):
// the line check (line_check_flight above), a bot's bump
// (living::leaves_a_door_alone) and the blow that names a foe
// (walker::attack).
bool walker::is_door()
{
	return query_order() == ORDER_WEAPON && query_family() == FAMILY_DOOR;
}

// A bot (walker.h): a living no player drives. (port of the current game's
// 3d9dcdcd8)
bool walker::is_bot()
{
	return query_order() == ORDER_LIVING && user == -1;
}

// Gameplay Fixes BI (walker.h; port of the current game's 708b27b91).
bool door_is_a_wall_to(walker *w)
{
	return w != NULL && myscreen->gameplay_fixes && w->is_bot();
}

// The firing box (walker.h; port of the current game's f97bc3ec7):
// living::act_random's box test, written once.
bool walker::in_firing_box(short xdelta, short ydelta)
{
	return abs(xdelta) < lineofsight*GRID_SIZE &&
	       abs(ydelta) < lineofsight*GRID_SIZE;
}

// Gameplay Fixes BJ: who is asked (walker.h; port of the current game's
// f97bc3ec7, og::reach::asks). The stationary living of this game is a
// TOWER1, as everywhere here.
bool asks(walker *w)
{
	return w != NULL && myscreen->gameplay_fixes && w->is_bot() &&
	       !(w->query_order() == ORDER_LIVING && w->query_family() == FAMILY_TOWER1) &&
	       w->query_act_type() != ACT_GUARD;
}

// Gameplay Fixes BJ: the shot term (walker.h; port of the current game's
// f97bc3ec7, og::reach::shoots_at). The facing toward b is read from the raw
// pixel delta: the 3:1 snap of statistics::direct_walk never changes a facing.
bool shoots_at(walker *w, walker *b)
{
	if (w->stats->query_bit_flags(BIT_NO_RANGED))
		return false;
	// not judged (the setting off, or no living asks): no question, yes
	if (!myscreen->gameplay_fixes || w->query_order() != ORDER_LIVING)
		return true;
	const short xdist = (short) (b->xpos - w->xpos);
	const short ydist = (short) (b->ypos - w->ypos);
	if (!w->in_firing_box(xdist, ydist))
		return false;
	walker *weapon = w->unhooked_weapon(xdist, ydist);
	// a weapon the loader cannot make: not judged, yes
	if (!weapon)
		return true;
	bool lands = false;
	if (w->distance_to_ob(b) <= (Sint32) ( (Sint32) weapon->stepsize * (Sint32) weapon->lineofsight))
	{
		w->set_weapon_heading(weapon, w->facing(xdist, ydist), 0);  // fire()'s pad for that facing, no waver
		lands = (w->line_check_flight(weapon, NULL, true) != 0);
	}
	delete weapon;
	return lands;
}

// The door question of one walker (walker.h; port of the current game's
// f97bc3ec7, og::reach::Asker).
door_asker::door_asker(walker *asker)
	: w(asker), keys(asker != NULL ? asker->keys : 0), barring(-1), started(false), start_stands(false), sx(0), sy(0)
{
	filled[0] = filled[1] = false;
}

door_asker::door_asker(walker *asker, Uint32 asked_keys)
	: w(asker), keys(asked_keys), barring(-1), started(false), start_stands(false), sx(0), sy(0)
{
	filled[0] = filled[1] = false;
}

// Does some live door filed in the obmap bar the walker (door_bars, the keys
// asked about)? The doors the current game's door question lists: a door
// filed nowhere closes no cell.
bool door_asker::barred()
{
	if (barring < 0)
	{
		barring = 0;
		obmap *map = myscreen->level_data.myobmap;
		std::list<walker*> *lists[3] = { &myscreen->level_data.weaplist,
		                                 &myscreen->level_data.oblist,
		                                 &myscreen->level_data.fxlist };
		for (int k = 0; k < 3 && barring == 0; k++)
		{
			for (auto e = lists[k]->begin(); e != lists[k]->end(); e++)
			{
				walker *d = *e;
				if (d != NULL && map != NULL && map->walker_to_pos.find(d) != map->walker_to_pos.end() &&
				    door_bars(w, d, keys))
				{
					barring = 1;
					break;
				}
			}
		}
	}
	return barring != 0;
}

// The start cell, worked out once a question (walker.h).
bool door_asker::start()
{
	if (!started)
	{
		w->start_cell(&sx, &sy, keys);
		start_stands = w->cell_stands(sx, sy, true, keys);
		started = true;
	}
	return start_stands;
}

// Some approach cell of b standing in the mode is reached by the fill from
// the start cell in that mode (the current game's og::reach walks_to); the
// fill is made once a mode while this question lasts.
bool door_asker::walks_to(walker *b, bool shut)
{
	std::vector<std::pair<short, short> > cells;
	start();
	w->approach_cells(b, shut, keys, cells);
	if (cells.empty())
		return false;
	const int k = shut ? 1 : 0;
	if (!filled[k])
	{
		reached[k] = w->reach_fill(sx, sy, shut, keys);
		filled[k] = true;
	}
	if (reached[k].empty())
		return false;
	const int gw = myscreen->level_data.grid.w;
	for (size_t i = 0; i < cells.size(); i++)
	{
		if (reached[k][(size_t) (cells[i].second*gw + cells[i].first)])
			return true;
	}
	return false;
}

door_asker::Exit door_asker::door_shut_exit(walker *b)
{
	if (!asks(w))
		return Exit::NotAsked;
	if (!barred())
		return Exit::NoBarringDoor;
	if (b->dead || (b->query_order() != ORDER_LIVING && b->query_order() != ORDER_GENERATOR))
		return Exit::NotAFighter;
	if (!start())
		return Exit::NoRegion;
	if (walks_to(b, true))
		return Exit::WalksShut;
	if (!walks_to(b, false))
		return Exit::NoWayOpen;
	if (shoots_at(w, b))
		return Exit::Shot;
	return Exit::DoorShut;
}

bool door_asker::door_shut(walker *b)
{
	return door_shut_exit(b) == Exit::DoorShut;
}

// The hostiles judged: the object list in its order, each a live hostile
// living or generator (screen::foe_candidate, the searches' one test,
// without their cloak roll); the first that is door-shut answers.
bool door_asker::shut_out()
{
	if (!asks(w) || !barred())
		return false;
	for (auto e = myscreen->level_data.oblist.begin(); e != myscreen->level_data.oblist.end(); e++)
	{
		walker *b = *e;
		if (b == NULL || b == w || !screen::foe_candidate(w, b))
			continue;
		if (door_shut_exit(b) == Exit::DoorShut)
			return true;
	}
	return false;
}

door_asker::Exit door_shut_exit(walker *w, walker *b)
{
	door_asker asker(w);
	return asker.door_shut_exit(b);
}

bool door_shut(walker *w, walker *b)
{
	return door_shut_exit(w, b) == door_asker::Exit::DoorShut;
}

bool shut_out(walker *w)
{
	door_asker asker(w);
	return asker.shut_out();
}

// Gameplay Fixes BK (walker.h; port of the current game's 0b5647c36 and
// d61656373): the cheap test of opens_way, a live door filed in the obmap
// whose key w holds, of any side (holds_key_of_level, the key test
// door_bars asks). This game has one floor.
static bool holds_door_key(walker *w)
{
	obmap *map = myscreen->level_data.myobmap;
	if (map == NULL)
		return false;
	std::list<walker*> *lists[3] = { &myscreen->level_data.weaplist,
	                                 &myscreen->level_data.oblist,
	                                 &myscreen->level_data.fxlist };
	for (int k = 0; k < 3; k++)
	{
		for (auto e = lists[k]->begin(); e != lists[k]->end(); e++)
		{
			walker *d = *e;
			if (d != NULL && !d->dead && d->is_door() &&
			    map->walker_to_pos.find(d) != map->walker_to_pos.end() &&
			    holds_key_of_level(w->keys, d->stats->level))
				return true;
		}
	}
	return false;
}

// Gameplay Fixes BK (walker.h).
bool opens_way(walker *w, walker *b)
{
	if (!asks(w))
		return false;
	// the cheap test first: no key of a live door, no question
	if (!holds_door_key(w))
		return false;
	door_asker asker(w);
	// a start cell that does not stand with the doors shut: not judged
	if (!asker.start())
		return false;
	// no way to b even with the doors its keys open
	if (!asker.walks_to(b, true))
		return false;
	// its key opens the way only when the keyless walker, from its own start
	// cell, would not walk to b
	door_asker keyless(w, 0);
	return !keyless.walks_to(b, true);
}

// Gameplay Fixes BL: the last-resort walk (walker.h; port of the current
// game's cfe528040 and 8a8061876, og::reach Asker::last_resort). This game
// keeps no maps: the regions are numbered by fills made while the question
// lasts.
door_asker::LastResort door_asker::last_resort(walker *held)
{
	LastResort out;
	out.door = NULL;
	out.held_leads = false;
	out.shut = false;
	// not asked, or no door bars the walker: shut out by nothing
	if (!asks(w) || !barred())
		return out;
	bool gets_at = false;
	std::vector<walker*> hostiles;
	std::vector<walker*> no_way_open;
	// the hostiles shut_out judges, in the object list's order, until both
	// answers are settled
	for (auto e = myscreen->level_data.oblist.begin(); e != myscreen->level_data.oblist.end(); e++)
	{
		walker *b = *e;
		if (b == NULL || b == w || !screen::foe_candidate(w, b))
			continue;
		const Exit why = door_shut_exit(b);
		// it gets at b: it walks to b with the doors that bar it shut, or
		// its shot lands on b from where it stands
		if (why == Exit::WalksShut || why == Exit::Shot)
			gets_at = true;
		// no way to b even with every door open: got at only by a shot,
		// asked below once the walk shows that it decides the answer
		if (why == Exit::NoWayOpen)
			no_way_open.push_back(b);
		if (why == Exit::DoorShut)
			out.shut = true;
		hostiles.push_back(b);
		if (gets_at && out.shut)
			break;
	}
	// not shut out, or it gets at a hostile: no door
	if (!out.shut || gets_at)
		return out;
	for (size_t i = 0; i < no_way_open.size(); i++)
	{
		// a shot across water gets at a hostile: no door
		if (shoots_at(w, no_way_open[i]))
			return out;
	}
	if (!start())
		return out;
	const int gw = myscreen->level_data.grid.w;
	const int gh = myscreen->level_data.grid.h;
	if (gw <= 0 || gh <= 0)
		return out;
	// the barring doors, in barred()'s order (the lists' order)
	std::vector<walker*> doors;
	{
		obmap *map = myscreen->level_data.myobmap;
		std::list<walker*> *lists[3] = { &myscreen->level_data.weaplist,
		                                 &myscreen->level_data.oblist,
		                                 &myscreen->level_data.fxlist };
		for (int k = 0; k < 3; k++)
		{
			for (auto e = lists[k]->begin(); e != lists[k]->end(); e++)
			{
				walker *d = *e;
				if (d != NULL && map != NULL && map->walker_to_pos.find(d) != map->walker_to_pos.end() &&
				    door_bars(w, d, keys))
					doors.push_back(d);
			}
		}
	}
	const size_t n = doors.size();
	// the cells standing with the doors shut, each asked once, and their
	// regions, numbered on need by a fill over the route finder's steps
	std::vector<signed char> stands((size_t) (gw*gh), -1);
	std::vector<int> region((size_t) (gw*gh), -1);
	int regions = 0;
	const auto stands_at = [&](int cx, int cy) {
		if (cx < 0 || cy < 0 || cx >= gw || cy >= gh)
			return false;
		signed char& s = stands[(size_t) (cy*gw + cx)];
		if (s < 0)
			s = w->cell_stands((short) cx, (short) cy, true, keys) ? 1 : 0;
		return s != 0;
	};
	const auto region_at = [&](int cx, int cy) {
		if (!stands_at(cx, cy))
			return -1;
		const int i = cy*gw + cx;
		if (region[(size_t) i] < 0)
		{
			const int r = regions++;
			std::vector<int> queue;
			queue.push_back(i);
			region[(size_t) i] = r;
			for (size_t head = 0; head < queue.size(); head++)
			{
				const int c = queue[head];
				for_each_path_step((c % gw)*GRID_SIZE, (c / gw)*GRID_SIZE,
				    [&](int x, int y) { return x >= 0 && y >= 0 && stands_at(x/GRID_SIZE, y/GRID_SIZE); },
				    [&](int adj_x, int adj_y, int, int) {
					const int a = (adj_y/GRID_SIZE)*gw + adj_x/GRID_SIZE;
					if (region[(size_t) a] < 0)
					{
						region[(size_t) a] = r;
						queue.push_back(a);
					}
				});
			}
		}
		return region[(size_t) i];
	};
	const int own = region_at(sx, sy);
	// each barring door's closed cells: the cells standing with the doors
	// open on which the walker's box, its corner on the cell's corner, meets
	// the door's box
	std::vector<std::vector<int> > closed(n);
	std::vector<std::pair<int, int> > closers;  // (cell, door), sorted
	for (size_t k = 0; k < n; k++)
	{
		walker *d = doors[k];
		int x0 = (d->xpos - w->sizex)/GRID_SIZE - 1;
		int x1 = (d->xpos + d->sizex)/GRID_SIZE + 1;
		int y0 = (d->ypos - w->sizey)/GRID_SIZE - 1;
		int y1 = (d->ypos + d->sizey)/GRID_SIZE + 1;
		if (x0 < 0)
			x0 = 0;
		if (y0 < 0)
			y0 = 0;
		if (x1 > gw - 1)
			x1 = gw - 1;
		if (y1 > gh - 1)
			y1 = gh - 1;
		for (int y = y0; y <= y1; y++)
		{
			for (int x = x0; x <= x1; x++)
			{
				if (!w->cell_stands((short) x, (short) y, false, keys) ||
				    !::collide((short) (x*GRID_SIZE), (short) (y*GRID_SIZE), w->sizex, w->sizey,
				               d->xpos, d->ypos, d->sizex, d->sizey))
					continue;
				closed[k].push_back(y*gw + x);
				closers.push_back(std::make_pair(y*gw + x, (int) k));
			}
		}
	}
	std::sort(closers.begin(), closers.end());
	// the touches: a door touches a region when one of its closed cells has
	// a 4-neighbour standing (shut) in it, and a door when one of its closed
	// cells is, or is a 4-neighbour of, one of the other's closed cells
	std::vector<std::vector<int> > door_regions(n);
	std::vector<std::vector<int> > door_doors(n);
	const int around[5][2] = { {0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1} };
	for (size_t k = 0; k < n; k++)
	{
		for (size_t i = 0; i < closed[k].size(); i++)
		{
			const int c = closed[k][i];
			for (int a = 0; a < 5; a++)
			{
				const int nx = c % gw + around[a][0];
				const int ny = c / gw + around[a][1];
				if (nx < 0 || ny < 0 || nx >= gw || ny >= gh)
					continue;
				const int r = region_at(nx, ny);
				if (r >= 0)
					door_regions[k].push_back(r);
				const int ni = ny*gw + nx;
				for (auto at = std::lower_bound(closers.begin(), closers.end(), std::make_pair(ni, 0));
				     at != closers.end() && at->first == ni; ++at)
				{
					if (at->second != (int) k)
						door_doors[k].push_back(at->second);
				}
			}
		}
		std::sort(door_regions[k].begin(), door_regions[k].end());
		door_regions[k].erase(std::unique(door_regions[k].begin(), door_regions[k].end()), door_regions[k].end());
		std::sort(door_doors[k].begin(), door_doors[k].end());
		door_doors[k].erase(std::unique(door_doors[k].begin(), door_doors[k].end()), door_doors[k].end());
	}
	// the ends: the regions holding an approach cell of a hostile
	std::vector<int> ends;
	for (size_t i = 0; i < hostiles.size(); i++)
	{
		std::vector<std::pair<short, short> > cells;
		w->approach_cells(hostiles[i], true, keys, cells);
		for (size_t j = 0; j < cells.size(); j++)
		{
			const int r = region_at(cells[j].first, cells[j].second);
			if (r >= 0)
				ends.push_back(r);
		}
	}
	// the barring doors beside each region, in the barring order
	std::vector<std::vector<int> > region_doors((size_t) regions);
	for (size_t k = 0; k < n; k++)
	{
		for (size_t i = 0; i < door_regions[k].size(); i++)
			region_doors[(size_t) door_regions[k][i]].push_back((int) k);
	}
	// The cost from each node to an end: the doors entered after it (nodes
	// 0..regions-1 are regions, regions.. the barring doors), walked
	// backwards from the ends, a door entered costing one (a 0-1 walk).
	const int never = 1 << 29;
	std::vector<int> cost((size_t) regions + n, never);
	std::vector<int> queue_front;
	std::vector<int> queue_back;
	for (size_t i = 0; i < ends.size(); i++)
	{
		if (cost[(size_t) ends[i]] != 0)
		{
			cost[(size_t) ends[i]] = 0;
			queue_front.push_back(ends[i]);
		}
	}
	while (!queue_front.empty() || !queue_back.empty())
	{
		if (queue_front.empty())
		{
			queue_front.swap(queue_back);
			continue;
		}
		const int u = queue_front.back();
		queue_front.pop_back();
		const int cu = cost[(size_t) u];
		const auto relax = [&](int v, int c, bool free_step) {
			// a door leads outward: the walk never steps back into the
			// walker's own region
			if (v < regions && v == own)
				return;
			if (c >= cost[(size_t) v])
				return;
			cost[(size_t) v] = c;
			if (free_step)
				queue_front.push_back(v);
			else
				queue_back.push_back(v);
		};
		if (u < regions)
		{
			// from a region to a door it touches, at no cost
			for (size_t i = 0; i < region_doors[(size_t) u].size(); i++)
				relax(regions + region_doors[(size_t) u][i], cu, true);
			continue;
		}
		const size_t k = (size_t) (u - regions);
		// entering this door costs one, from a region or a door it touches
		for (size_t i = 0; i < door_regions[k].size(); i++)
			relax(door_regions[k][i], cu + 1, false);
		for (size_t i = 0; i < door_doors[k].size(); i++)
			relax(regions + door_doors[k][i], cu + 1, false);
	}
	int best_cost = never;
	int best_md = 0;
	int best_y = 0;
	int best_x = 0;
	for (size_t k = 0; k < n; k++)
	{
		bool edge = false;
		for (size_t i = 0; i < door_regions[k].size(); i++)
			edge = edge || door_regions[k][i] == own;
		const int c = cost[(size_t) regions + k];
		// an edge door that leads to a hostile (it has a count)
		if (!edge || c >= never)
			continue;
		if (doors[k] == held)
			out.held_leads = true;
		const int cx = doors[k]->xpos / GRID_SIZE;
		const int cy = doors[k]->ypos / GRID_SIZE;
		const int md = abs(cx - sx) + abs(cy - sy);
		// the least cost, then the Manhattan cells from the start cell to
		// the door's corner cell, then the row, then the column
		if (out.door == NULL || c < best_cost ||
		    (c == best_cost && (md < best_md || (md == best_md && (cy < best_y || (cy == best_y && cx < best_x))))))
		{
			out.door = doors[k];
			best_cost = c;
			best_md = md;
			best_y = cy;
			best_x = cx;
		}
	}
	return out;
}

// Gameplay Fixes BL (walker.h).
walker *breaks(walker *w)
{
	door_asker asker(w);
	return asker.last_resort(NULL).door;
}

// Gameplay Fixes BL (walker.h).
walker *keeps_door(walker *w, walker *held)
{
	door_asker asker(w);
	const door_asker::LastResort lr = asker.last_resort(held);
	if (lr.door == NULL)
		return NULL;
	return lr.held_leads ? held : lr.door;
}

// port of the current game's edb5afd0a (Gameplay Fixes BM, a door always stops what meets
// it): statistics::foe_on_pad and walker::door_on_pad (walker.h). With the setting on, the
// doors-only box question (obmap::door_bars_at) is asked for fire()'s pad with the detached
// weapon fire_pad_answer asks with, built the same way (owned by this walker, on its side),
// with no key and this walker's foe left out: a live enemy door there answers "no foe's body".
bool walker::foe_on_pad()
{
	if (fire_pad_answer() != 2)
		return false;
	if (!myscreen->gameplay_fixes)
		return true;
	short fam = (short) current_weapon;
	loader *ld = myscreen->level_data.myloader;
	walker probe(ld->graphics[PIX(ORDER_WEAPON, fam)], true);  // fire_pad_answer made it just now
	ld->set_walker(&probe, ORDER_WEAPON, fam);
	probe.owner = this;          // the chain create_weapon gives it: is_friendly reads it
	probe.team_num = team_num;
	short px = 0, py = 0;
	weapon_pad(&probe, &px, &py);
	return !myscreen->level_data.myobmap->door_bars_at(&probe, px, py, foe, 0);
}
