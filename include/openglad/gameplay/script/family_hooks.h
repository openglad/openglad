/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// Scripted family-hook dispatch. Call sites in the sim use the og::script::hooks
// helpers below instead of invoking descriptor function pointers directly:
// each helper tries the current world's registered Lua hook and returns
// nullopt when there is none (the caller keeps its default path). A Lua hook
// that ERRORS counts as absent for that dispatch, identically on every peer,
// so a hook must fail BEFORE mutating sim state or not at all.
// Script errors therefore belong at branch entry (design doc R9).
//
// Pack-installed descriptors carry no C++ callbacks: their Lua hooks are the
// only behavior implementation, and no native family code retries a hook
// that errors. The erroring hook is treated as absent: its caller's engine
// default runs where it has one (the stain, the default gains, attack the
// attacker...), and nothing runs where it has none. The HookFailure latch
// below makes that failure visible to tests and operators.

#include <openglad/core/order.h>
#include <openglad/gameplay/special_result.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

class walker;
class living;
class statistics;
class guy;
class weap;
class effect;
class treasure;
class GameWorld;
struct FamilyDescriptor;
struct WeaponFamilyDescriptor;
struct EffectFamilyDescriptor;
struct TreasureFamilyDescriptor;

namespace og::script {

class ScriptHost;
struct WorldScriptsDetail;

// One bit position per hook, shared across orders (fits uint32_t).
enum class FamilyHook : std::uint8_t {
    // living
    DoSpecial = 0,
    CheckSpecialAi,
    HitResponse,
    SetDifficulty,
    LevelUp,
    OnDeath,
    OnActLiving,
    OnShoved,
    OnFireWeapon,
    HandleTeleport,
    OnCreate,
    CustomizeWeapon,
    OnAniComplete,
    OnMeleeHit,
    // weapon
    WeaponOnDeath,
    WeaponOnAnimate,
    WeaponOnHitTarget,
    // effect
    EffectOnAct,
    EffectOnDeath,
    // treasure
    TreasureOnEat,
    // generator
    GeneratorCustomizeSpawn,
    // living (appended so existing bit positions stay stable): a scripted
    // act override — returning true means the walker's act is DONE this
    // tick (the effect_on_act "true = handled" contract, for livings).
    OnActOverride,
    // living (appended, New Specials): on_kill(self, victim) runs after
    // `self` (the head of the killing chain) has killed a living and the
    // victim's death() has finished, so its corpse and life gem exist.
    OnKill,
    // weapon and effect (appended): on_owner_leaves_level(self, owner) runs
    // once for each live thing a walker owns in the level it leaves, before
    // the move drops its links (og::mission, design 6.4). true = "take me":
    // the thing goes with its owner; anything else leaves it in its level.
    OwnerLeavesLevel,
    Count,
};

// Per-world scripting state: the ScriptHost plus which (order, family)
// pairs registered which hooks during pack-script replay. GameWorld owns
// one lazily; a process-global UI instance serves picker-side hooks that
// run outside any world (guy level-up / promotion math).
class WorldScripts {
public:
    WorldScripts();
    ~WorldScripts();
    WorldScripts(const WorldScripts&) = delete;
    WorldScripts& operator=(const WorldScripts&) = delete;

    ScriptHost& host();
    const ScriptHost& host() const;

    bool has_hook(Order order, int family_id, FamilyHook hook) const;

    // Called by the og.register_hooks binding during replay.
    void note_hook(Order order, int family_id, FamilyHook hook);

    // The pack_scripts_build_generation() (scripts + og.use lib modules)
    // this instance was built against.
    unsigned built_generation() const { return built_generation_; }

private:
    std::unique_ptr<ScriptHost> host_;
    std::unique_ptr<WorldScriptsDetail> detail_;
    // masks_[order][family] — bit per FamilyHook.
    std::array<std::array<std::uint32_t, 256>, 8> masks_{};
    unsigned built_generation_ = 0;
};

// The WorldScripts for hook dispatch right now: the current world's (lazily
// created), or the shared UI instance when no world context exists. Never
// null. The UI instance rebuilds itself when pack scripts change.
WorldScripts& active_world_scripts();

namespace hooks {

// Loud-failure latch for class-pack behavior. Pack-installed descriptors
// carry no C++ callbacks, so a hook error means the family's own behavior
// did not happen (only the caller's engine default, where it has one, runs
// in its place). Every failed family-hook dispatch is therefore traced
// ("script_error"), logged at error level, and counted here — so a test
// cannot pass while a hook is quietly failing. Assert
// `hook_failures().count == 0`, or diff the count around the code under test.
//
// This is process-global bookkeeping, never sim state: no hook, snapshot or
// peer ever reads it, so production stays deterministic and non-fatal.
struct HookFailure {
    std::uint64_t count = 0;   // failed dispatches since reset_hook_failures()
    std::string where;         // most recent, e.g. "hook:do_special"
    std::string message;       // most recent Lua error text (with traceback)
};

const HookFailure& hook_failures();
void reset_hook_failures();

// Which level-hook kinds a level id has registered, as a bitmask over the
// LevelHook enum's bit positions (Load 0, Tick 1, EntityDeath 2,
// EntitySpawn 3, ModeInit 4, ModeTick 5, Damage 6, Respawn 7,
// LineupStage 8). Reads the level's OWN registrations; the -1 "every level"
// wildcard is not folded in. The picker checks the ModeInit bit to distinguish
// a mode that refuses to initialize from a level without that hook.
// Answers 0 when no packs are loaded.
std::uint32_t level_hook_kinds_for(int level_id);

// Living-family hooks (FamilyDescriptor). Pure script hooks: descriptors no
// longer carry C++ behaviour callbacks (promotion_new_level, a formula the
// picker calls straight off the descriptor, is the only one left). Each
// returns the hook's result, or nullopt (false for the bool ones) when no
// script hook ran.
// A failed script dispatch remains nullopt, with a deterministic HUD reason
// in error_reason. A callback that runs successfully clears that reason.
std::optional<SpecialResult> do_special(const FamilyDescriptor* fd, walker* self,
                                        std::string* error_reason = nullptr);
std::optional<bool> check_special_ai(const FamilyDescriptor* fd, living* self);
bool hit_response(const FamilyDescriptor* fd, statistics* stats, walker* who);
bool set_difficulty(const FamilyDescriptor* fd, living* self,
                    std::uint32_t level);
bool level_up(const FamilyDescriptor* fd, guy* self, std::int32_t level_diff);
std::optional<bool> on_death(const FamilyDescriptor* fd, walker* self);
bool on_act_living(const FamilyDescriptor* fd, living* self);
// True when a registered on_act_override hook ran and returned true: the
// walker's act is handled for this tick (living::act returns immediately).
// Pure script hook — descriptors carry no C++ callback for it.
bool on_act_override(const FamilyDescriptor* fd, living* self);
bool on_shoved(const FamilyDescriptor* fd, walker* target);
std::optional<bool> on_fire_weapon(const FamilyDescriptor* fd, walker* self,
                                   walker* weapon);
std::optional<bool> handle_teleport(const FamilyDescriptor* fd, walker* self);
bool on_create(const FamilyDescriptor* fd, walker* self);
bool customize_weapon(const FamilyDescriptor* fd, walker* self,
                      walker* weapon);
std::optional<bool> on_ani_complete(const FamilyDescriptor* fd, walker* self);
bool on_melee_hit(const FamilyDescriptor* fd, walker* self, walker* target);
// The killer's family hook after a kill (see FamilyHook::OnKill). Families
// that do not declare on_kill cost one mask test. No result.
bool on_kill(const FamilyDescriptor* fd, walker* self, walker* victim);

// Weapon-family hooks.
std::optional<bool> weapon_on_death(const WeaponFamilyDescriptor* wfd,
                                    weap* self);
std::optional<bool> weapon_on_animate(const WeaponFamilyDescriptor* wfd,
                                      weap* self);
bool weapon_on_hit_target(const WeaponFamilyDescriptor* wfd, walker* weapon,
                          walker* target, walker* owner);

// Effect-family hooks.
std::optional<bool> effect_on_act(const EffectFamilyDescriptor* efd,
                                  effect* self);
std::optional<bool> effect_on_death(const EffectFamilyDescriptor* efd,
                                    effect* self);

// Weapon- and effect-family hook (see FamilyHook::OwnerLeavesLevel): the
// thing's answer, or nullopt when its family has no such hook (or it failed).
std::optional<bool> on_owner_leaves_level(walker* self, walker* owner);

// Treasure-family hooks.
std::optional<bool> treasure_on_eat(const TreasureFamilyDescriptor* tfd,
                                    treasure* self, walker* eater);

// Generator-family hook: post-processes a freshly generated spawn after the
// descriptor-driven setup (level roll, lifetime, ani). Pure script hook —
// the C++ generator descriptors carry no callbacks.
bool generator_customize_spawn(int generator_family, walker* generator,
                               walker* spawn);

// Level-script hooks (og.register_level_hooks / og.set_entity_hooks). All
// are inert (cheap early-out) when no pack registered matching hooks, so
// script-less sims stay byte-identical.
void level_load(GameWorld* world);         // first tick of a level id
void level_tick(GameWorld* world);         // every tick, before entity acts
// Living + generator deaths. Passes the kill-attribution channel to Lua:
// on_entity_death(ent, killer, killer_team): killer is the topmost living on
// the hitter's owner chain, stamped by the combat path within
// og::sim::kKillAttributionTicks of the death (nil when stale, absent or
// swept, and, with Gameplay Fixes AZ, when no living was behind the blow);
// killer_team is the stamped team (with Gameplay Fixes AZ the colour of the
// thing that struck), -1 for an environment death.
// Per-entity og.set_entity_hooks on_death receives the same args.
void level_entity_death(walker* self);
void level_entity_spawn(walker* spawned);  // sim-authored living/generator

// Scripted-mode level hooks (TYPE_SCRIPTED):
// on_mode_init(level) dispatch; true iff a hook was registered for this
// level (exact or wildcard) AND it ran without error — the mode activation
// condition. Runs ONCE, at staging (mode_stage_init; the lazy tick-1 arm
// serves un-staged worlds), in a REAL world: the hook builds its own
// census over the live oblist/fxlist (mode_match.lua census_inputs) and
// folds its activation decision in-body — the plan phase and its
// marshaling layer are retired (#218 staged lobby).
bool level_mode_init(GameWorld* world);
// on_mode_tick(level, tick) — post-act slot, called by mode_run_tick.
void level_mode_tick(GameWorld* world);
// on_respawn(ent) — dispatched by the respawn engine after an in-place
// scripted-mode revive; the hook repositions via anchors + probes.
void level_respawn(GameWorld* world, walker* revived);

// on_lineup_stage(level) — the MODE-LESS stage step (docs/lineup-design.md
// C2). Peer of on_mode_init, and deliberately registered through the SAME
// registrar (og.register_level_hooks, normally with the -1 "every level"
// wildcard, which is how packs/core arms it for whole campaigns at once):
// same per-VM table, same campaign-dispatch fence, same coverage labels,
// same per-level override seam. A level has at most ONE stage step — the
// mode's when a mode owns it, this one when none does — so the two belong
// in one vocabulary rather than behind a second registrar of its own.
//
// Dispatched by GameWorld::run_lineup_stage_step from exactly the two
// mode_stage_init sites: the stager (MatchStage) for a staged world, and
// the classic arm of GameWorld::tick on the first tick of an un-staged one.
// Returns true iff a hook was registered for this level (exact or wildcard)
// and was CALLED — an error inside it is recorded by the host, and the
// caller must still assume the world changed. Registers nothing, writes
// nothing and draws no RNG when no pack registered the hook, so an
// unmodded classic world is byte-identical with the seam in place (C3).
bool level_lineup_stage(GameWorld* world);

// Pre-damage gate: on_damage(target, attacker, amount, striker) -> nil keep /
// number replace / false cancel / true keep. `striker` is the walker the blow
// comes from: the shot, the blast or the spell effect, or the attacker itself
// for a melee blow or a cast; it is pushed as the hook's fourth argument
// (never nil; Gameplay Fixes AZ reads its colour). Only the hook's first return
// value is read; a number is clamped to [0, 32767] with the fraction
// truncated toward zero, and any other type — as well as a hook that
// errors — keeps the offered amount. Returns the amount to apply, or -1
// for a cancelled hit, so callers must offer a non-negative `amount` or
// "keep" and "cancel" become indistinguishable. Early-outs on the
// level_hook_kinds bit, so classic paths stay byte-identical.
//
// RETURNING 0 IS NOT A CANCEL. Zero is a replacement amount: the hit
// still lands, for no damage. The target still takes the hit-effect and
// retaliation path, and — in walker::attack — the caller's own
// `hitpoints() <= 0` death check runs afterwards regardless of how much
// damage was applied. A 0-damage hit on a target that is already at or
// below 0 hp therefore KILLS it. That check is unconditional and belongs
// to the caller: a classic hit fully absorbed by damage reduction reaches
// it the same way with no hook registered at all. Only `false` returns
// before any of it. A hook that means "this hit does not happen" must
// return false; a hook that shaves damage to nothing must check the
// target's hp first. This is the generator explode-instead-of-flip bug
// (#174): the mode's floor arm returned 0 against a 0-hp shell.
//
// walker::turn_undead's scripted arm runs no death check of its own, so
// there a replacement below the offered lethal amount is always ordinary
// damage and only a replacement >= it kills.
short level_damage_gate(walker* target, walker* attacker, short amount, walker* striker);

}  // namespace hooks

}  // namespace og::script
