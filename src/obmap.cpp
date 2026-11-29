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
// OBMAP -- an object to handle locations of pixies on a hash table.
#include "graph.h"
#include <cmath>
#include <algorithm>

bool debug_draw_obmap = false;

// quiet: the probe asks the loud call's question and changes nothing (no
// draw, no treasure eaten, no door opened, no collide()); see query_list in
// obmap.h. Every caller but obmap::query_list(..., true) is loud.
// weapons_block (with quiet): the weapon-vs-weapon miss roll is taken as
// lost, so an enemy weapon in flight or grown tree on the box (with the
// setting off a door too) is met as the loud probe meets it on 4 rolls in 10.
// A bot gate's strict pad question (port of the current game's b5e29f3c,
// Gameplay Fixes AV, #451). A loud probe ignores it.
short ob_pass_check(short x, short y, walker  *ob, const std::list<walker*>& pile, bool quiet = false, bool weapons_block = false);
//#define XRES GRID_SIZE
//#define YRES GRID_SIZE
#define OBRES 32 //GRID_SIZE

// These are passed in as PIXEL coordinates now...
obmap::obmap()
{
	obmapres = OBRES;
	
	pos_to_walker.clear();
	walker_to_pos.clear();
}

obmap::~obmap()
{}

void obmap::draw()
{
    text& t = myscreen->text_normal;
    short offsetx = myscreen->viewob[0]->topx;
    short offsety = myscreen->viewob[0]->topy;
    // Draw the number of obs in each pile
    for(auto e = pos_to_walker.begin(); e != pos_to_walker.end(); e++)
    {
        short cx = unhash(e->first.first) - offsetx + OBRES/2;
        short cy = unhash(e->first.second) - offsety + OBRES/2;
        myscreen->draw_box(cx - OBRES/2, cy - OBRES/2, cx + OBRES/2, cy + OBRES/2, YELLOW, false);
        t.write_xy_center(cx, cy, YELLOW, "%d", e->second.size());
    }
    
    // Draw a box for each walker
    for(auto e = walker_to_pos.begin(); e != walker_to_pos.end(); e++)
    {
        // Get bounds
        bool unset = true;
        SDL_Rect r = {0, 0, 1, 1};
        for(auto f = e->second.begin(); f != e->second.end(); f++)
        {
            if(unset)
            {
                r.x = f->first;
                r.y = f->second;
                unset = false;
                continue;
            }
            if(f->first < r.x)
            {
                r.w += r.x - f->first;
                r.x = f->first;
            }
            if(f->second < r.y)
            {
                r.h += r.y - f->second;
                r.y = f->second;
            }
            if(f->first > r.x + r.w)
            {
                r.w += f->first - (r.x + r.w);
            }
            if(f->second > r.y + r.h)
            {
                r.h += f->second - (r.y + r.h);
            }
        }
        
        if(!unset)
        {
            // Draw the rect
            short x = unhash(r.x) - offsetx;
            short y = unhash(r.y) - offsety;
            short w = unhash(r.w);
            short h = unhash(r.h);
            myscreen->draw_box(x, y, x + w, y + h, e->first->query_team_color(), false);
        }
    }
}

size_t obmap::size() const
{
    return walker_to_pos.size();
}

short obmap::query_list(walker  *ob, short x, short y, bool quiet, bool weapons_block)
{
	short numx, startnumx, endnumx;
	short numy, startnumy, endnumy;
	if (!ob || ob->dead)
	{
		Log("Bad ob to query_list.\n");
		return 1;
	}
	startnumx = hash(x);
	endnumx   = hash( (short) (x+ob->sizex) );
	startnumy = hash(y);
	endnumy   = hash( (short) (y+ob->sizey) );

	// For each y grid row we are in...
	for (numx = startnumx; numx <= endnumx; numx++)
	{
		for (numy = startnumy; numy <= endnumy; numy++)
		{
			// We should be finding the same item over and over
			if (!ob_pass_check(x, y, ob, pos_to_walker[std::make_pair(numx, numy)], quiet, weapons_block )) //&& ob->collide_ob??
				return 0;
		}
	}
	return 1;
}


short obmap::remove(walker  *ob)  // This goes in walker's destructor
{
    // Find all of the instances of the object and remove them from the map
    
    // Get the list of positions that the walker occupies
    auto e = walker_to_pos.find(ob);
    if(e != walker_to_pos.end())
    {
        // For each position...
        for(auto f = e->second.begin(); f != e->second.end(); f++)
        {
            // Get the pile
            auto g = pos_to_walker.find(*f);
            
            // Find our guy in this pile and remove him
            auto h = std::find(g->second.begin(), g->second.end(), ob);
            if(h != g->second.end())
                g->second.erase(h);
        }
        
        // Erase the walker from the walker map too
        walker_to_pos.erase(e);
        return true;
    }
    
    return false;
}

short obmap::add(walker  *ob, short x, short y)  // This goes in walker's constructor
{
	short numx, startnumx, endnumx;
	short numy, startnumy, endnumy;

	if (x < 0 || y < 0)
		return 0;

	startnumx = hash(x);
	endnumx   = hash( (short) (x + ob->sizex) );
	startnumy = hash(y);
	endnumy   = hash( (short) (y + ob->sizey) );

    // Figure out all of the positions that are occupied
	std::list<std::pair<short,short> > pos;
	for (numx = startnumx; numx <= endnumx; numx++)
	{
		for (numy = startnumy; numy <= endnumy; numy++)
		{
		    // Store this position
		    pos.push_back(std::make_pair(numx, numy));
		    
		    // Put the walker here too
		    pos_to_walker[std::make_pair(numx, numy)].push_back(ob);
		}
	}
	
	// Now record where he is
	walker_to_pos.insert(std::make_pair(ob, pos));
		
	return 1;
}


short obmap::move(walker* ob, short x, short y)  // This goes in walker's setxy
{
    // Do we really need to move?
	if(x == ob->xpos && y == ob->ypos)
        return 1;

	remove(ob);
	add(ob, x, y);
	return 1;
}


short obmap::hash(short y)
{
	//  For now, this assumes no one is smaller than size 8
	//  Also note that the hash table never loops.
	// return (y/8);
	short num = (short) (y/OBRES) ;
	if (num > 198)
		num = 199;
	if (num < 0)
		num = 199;
	return num;
}

short obmap::unhash(short y)
{
    return y*OBRES;
}

std::list<walker*>& obmap::obmap_get_list(short x, short y)
{
	return pos_to_walker[std::make_pair(hash(x), hash(y))];
}

const std::list<walker*>* obmap::find_list(short x, short y)
{
	auto e = pos_to_walker.find(std::make_pair(hash(x), hash(y)));
	if (e == pos_to_walker.end())
		return NULL;
	return &e->second;
}

/***********************************************
**  All pass checking from here down.
***********************************************/

short ob_pass_check(short x, short y, walker  *ob, const std::list<walker*>& pile, bool quiet, bool weapons_block)
{
	short oxsize, oysize;
	short x2,y2,xsize2,ysize2;
	short targetorder;//, targetteam, targetfamily;
	short myorder;
	//short myteam;
	static char message[80];

	oxsize = ob->sizex;
	oysize = ob->sizey;

	myorder = ob->query_order();
	//myteam  = ob->team_num;
	
	if(!ob)
        return 1;

	// Check each object to see if sizes collide.
	for(auto e = pile.begin(); e != pile.end(); e++)
	{
	    walker* w = *e;
	    if (w != ob && !w->dead)
        {
            targetorder = w->query_order();
            
            // Let our own team's weapons pass over us
            if((targetorder == ORDER_WEAPON || myorder == ORDER_WEAPON) && ob->is_friendly(w))
                continue;
            // Allow weapons to sometimes 'miss' opposing team's weapons
            // (a quiet probe never rolls: an enemy weapon in flight passes it)
            // port of the current game's b5e29f3c (Gameplay Fixes AV, #451): asked with weapons_block, a quiet probe takes the roll as lost
            // port of the current game's d51a995e1 (Gameplay Fixes BM): with the setting on a live enemy door is offered no roll by anything that meets it (a shot in flight, the pad of a swing or a shot, a quiet probe lenient or strict, the line check's test weapon, a returning knife's probe, a wave) and draws nothing: it goes on to the box test, so a door its box meets stops it; a grown tree or a shot in flight still rolls, and with the setting off a door rolls too. It takes the place of the port of the current game's e205957c6 (Gameplay Fixes BF), which spared only the line check's test weapon (screen::slit_open_for) the roll at a door
            // port of the current game's 3d9dcdcd8: a detached weapon (walker::detached, a test weapon flown loudly) passes every other enemy weapon-order body without a roll, as a quiet probe does, and draws nothing; no detached weapon was ever flown loudly before it
            else if(targetorder == ORDER_WEAPON && myorder == ORDER_WEAPON && !(myscreen->gameplay_fixes && w->is_door()) && (quiet ? !weapons_block : (ob->detached || random(10) > 3)))
                continue;
            // Weapons never hit treasure
            else if(targetorder == ORDER_TREASURE && myorder == ORDER_WEAPON)
                continue;
            else
            {
                x2 = w->xpos;
                y2 = w->ypos;
                xsize2 = w->sizex;
                ysize2 = w->sizey;
                if(collide(x,y,oxsize,oysize,x2,y2,xsize2,ysize2))
                {
                    if ( targetorder == ORDER_TREASURE )
                    {
                        // A quiet probe eats nothing: a treasure never
                        // blocks, so it is simply passed.
                        if (quiet)
                            continue;
                        w->eat_me(ob);
                    }
                    else if ( (targetorder == ORDER_WEAPON)
                              && (w->query_family() == FAMILY_DOOR) )
                    {
                        // A quiet probe gives the loud answer below without
                        // opening the door, posting the notice or colliding:
                        // a door it holds the key to blocks this round unless
                        // the prober is BIT_NO_COLLIDE; a locked one blocks.
                        if (quiet)
                        {
                            const bool keyed = !door_bars(ob, w, ob->keys);  // the arm sees only live enemy doors
                            return (keyed && ob->stats->query_bit_flags(BIT_NO_COLLIDE)) ? 1 : 0;
                        }
                        // Can we unlock this door?
                        if (!door_bars(ob, w, ob->keys))
                        {
                            // Open the door ..
                            w->dead = 1;
                            w->death();
                            ob->collide(w);
                            if (ob->stats->query_bit_flags(BIT_NO_COLLIDE))
                                return 1;
                            return 0; // block for this round
                        } // end of unlocked door
                        else
                        {
                            // Do we notify?
                            if (!(ob->skip_exit) && (ob->user != -1))
                            {
                                sprintf(message, "Key %d needed!",
                                        w->stats->level);
                                myscreen->do_notify(message, ob);
                                ob->skip_exit = 10;
                            } // end of failed open door notification
                            ob->collide(w);
                            return 0; // failed to open door
                        }
                    } // end of door case
                    else
                    {
                        // Interpenetration escape rule (2026-07-07, part of
                        // the guard-standoff wedge fix — see the current game's
                        // docs/GAMEPLAY_FIXES_FROM_CLASSIC.md). A transient
                        // pass-through can leave two livings overlapped;
                        // classically that state was ABSORBING: every step
                        // the trapped walker tried still collided with the
                        // body around it, so the pair stood merged forever —
                        // an unkillable shield (weapons died on whichever of
                        // the two they met first). If we ALREADY overlap this
                        // living where we stand, let any strictly separating
                        // move pass (it may still be blocked by someone
                        // else); only non-separating moves collide. Purely
                        // integer arithmetic, no RNG, and inert unless the
                        // boxes already interpenetrate.
                        if (myorder == ORDER_LIVING &&
                            targetorder == ORDER_LIVING &&
                            collide(ob->xpos, ob->ypos, oxsize, oysize,
                                    x2, y2, xsize2, ysize2))
                        {
                            const Sint32 tx = 2 * x2 + xsize2;
                            const Sint32 ty = 2 * y2 + ysize2;
                            const Sint32 nx = 2 * x + oxsize - tx;
                            const Sint32 ny = 2 * y + oysize - ty;
                            const Sint32 oxc = 2 * ob->xpos + oxsize - tx;
                            const Sint32 oyc = 2 * ob->ypos + oysize - ty;
                            const Sint64 d_new = (Sint64) nx * nx + (Sint64) ny * ny;
                            const Sint64 d_old = (Sint64) oxc * oxc + (Sint64) oyc * oyc;
                            if (d_new > d_old)
                                continue; // separating: not blocked by w
                        }
                        if (!quiet)
                            ob->collide(w);
                        if (ob->stats->query_bit_flags(BIT_NO_COLLIDE))
                            return 1;
                        return 0;
                    }
                }
                else if (!quiet)
                    // if (ob->collide_ob) //let's just assume its safe
                    ob->collide_ob = NULL;
            }
        }
	}
	
	return 1;
}

// The key test (obmap.h).
bool holds_key_of_level(Uint32 keys, int level)
{
	return (keys & (Sint32) (pow((double) 2, level))) != 0;
}

// The door rule (obmap.h), beside the door arm above: the arm is reached only
// by a live enemy door (the friendly pass and the dead skip come first), so
// there it reads exactly as the key test it replaced.
bool door_bars(walker *mover, walker *door, Uint32 keys)
{
	if (mover == NULL || door == NULL || door->dead || !door->is_door())
		return false;
	// a door of the walker's own side never bars it (the arm's friendly pass)
	if (mover->is_friendly(door))
		return false;
	return !holds_key_of_level(keys, door->stats->level);
}

// The doors-only box question (obmap.h): the buckets query_list walks for
// w's box at (x, y), in its order.
bool obmap::door_bars_at(walker *w, short x, short y, walker *passes, Uint32 keys)
{
	if (!w)
		return false;
	short startnumx = hash(x);
	short endnumx   = hash( (short) (x+w->sizex) );
	short startnumy = hash(y);
	short endnumy   = hash( (short) (y+w->sizey) );
	for (short numx = startnumx; numx <= endnumx; numx++)
	{
		for (short numy = startnumy; numy <= endnumy; numy++)
		{
			auto e = pos_to_walker.find(std::make_pair(numx, numy));
			if (e == pos_to_walker.end())
				continue;
			for (auto f = e->second.begin(); f != e->second.end(); f++)
			{
				walker *b = *f;
				if (b == w || b == passes || b->dead)
					continue;
				if (door_bars(w, b, keys) &&
				    collide(x, y, w->sizex, w->sizey, b->xpos, b->ypos, b->sizex, b->sizey))
					return true;
			}
		}
	}
	return false;
}

short collide(short x,  short y,  short xsize,  short ysize,
              short x2, short y2, short xsize2, short ysize2)
{
	short xright, x2right;
	short ydown,  y2down;

	//return 0; // debug

	// Shrink values:
	x += 1;
	x2 += 1;
	y += 1;
	y2 += 1;
	xsize -= 2;
	xsize2 -= 2;
	ysize -= 2;
	ysize2 -= 2;

	x2right = (short) (x2+xsize2);
	if (x > x2right)
		return 0;

	xright = (short) (x+xsize);
	if (xright < x2)
		return 0;

	y2down = (short) (y2+ysize2);
	if (y > y2down)
		return 0;

	ydown = (short) (y+ysize);
	if (ydown < y2)
		return 0;

	return 1;
}

// Gameplay Fixes X and Z's box test (see obmap.h; port of the current
// game's 94a4ae95)
bool step_meets(walker *mover, float dx, float dy, walker *body)
{
	const float offs[3][2] = { {dx, dy}, {ceilf(dx), ceilf(dy)}, {floorf(dx), floorf(dy)} };
	for (int i = 0; i < 3; i++)
		if (collide((short) (mover->xpos + offs[i][0]), (short) (mover->ypos + offs[i][1]),
		            mover->sizex, mover->sizey, body->xpos, body->ypos, body->sizex, body->sizey))
			return true;
	return false;
}
