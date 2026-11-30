/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The INSTALLER, and the string-id table it fills (headless).
//
// Everything downstream of the declaration pass: a harvested ClasspackData
// goes into install_classpack_data or arrives from a real mount, and these
// tests read the registries back. Wire-id assignment (pinned, auto, out of
// range, freed on unmount), string-id resolution for all five orders, the
// sparse copy-and-patch override rule, presentation, pack-shipped animation
// tables and the tuning store are all installer contracts, independent of
// how the data was written.
//
// The front end that writes it is `og.family` — see
// tests/unit/test_classpack_lua_decl.cpp for the declaration pass and its
// error surface. Where a test here needs data, it declares it, because a
// hand-built ClasspackData can hold shapes no author can write.

#include <gtest/gtest.h>

#include "family_registry_dump.h"
#include "registry_difference.h"
#include "test_game_world_fixture.h"
#include "unit_pack_store_guard.h"

#include <openglad/core/constants.h>
#include <openglad/core/campaign_ids.h>
#include <openglad/core/family_presentation.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/classpack_data.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/families/effect_family_descriptor.h>
#include <openglad/gameplay/families/generator_family_descriptor.h>
#include <openglad/gameplay/families/specials_view.h>
#include <openglad/gameplay/script/family_decl.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/family_tuning.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/families/treasure_family_descriptor.h>
#include <openglad/gameplay/families/weapon_family_descriptor.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/pack_transfer_io.h>
#include <openglad/resources/packs.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/headless_server_runtime.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>  // mkdtemp lives here on macOS (stdlib.h on glibc)
#endif

using og::data::ClasspackData;

namespace {

// One family chunk, harvested. This is the front end: registering the chunk
// is what a mount does, and declare_pack_families is what the installer
// calls before it touches a registry. The chunk name stays clear of the
// `packs/` prefix on purpose — that prefix declares the bytes to the
// pack-Lua coverage inventory (pack_scripts.h), which is right for the
// mounted scratch packs further down this file and wrong for a literal.
void declare_or_die(const std::string& lua, ClasspackData& out,
                    const char* pack_id = "testpack")
{
    og::script::clear_pack_family_chunks();
    og::script::register_pack_family_chunk(
        {pack_id, std::string(pack_id) + "/families/a.lua", lua});
    const og::script::DeclareResult r =
        og::script::declare_pack_families(pack_id, out);
    og::script::clear_pack_family_chunks();
    ASSERT_TRUE(r.ok) << r.error;
}

// A costs block with a hire price and no training table — the smallest
// declaration that gives an entry one value worth checking after an install.
og::data::ClasspackCostsBlock hire_only(std::int32_t gold)
{
    og::data::ClasspackCostsBlock costs;
    costs.hire = gold;
    return costs;
}

} // namespace

// ---------------------------------------------------------------------------
// Family string-id resolution + the installer's name vocabulary
// ---------------------------------------------------------------------------

TEST(FamilyStringIds, resolution)
{
    init_all_registries();

    ASSERT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:soldier"),
              FAMILY_SOLDIER);
    ASSERT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "soldier"),
              FAMILY_SOLDIER)
        << "bare names resolve too";
    ASSERT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:#19"),
              FAMILY_GIANT_SKELETON);
    ASSERT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:no_such"),
              -1);
}

TEST(FamilyStringIds, reader_vocabulary)
{
    const std::pair<const char*, FamilyAnimationType> animation_types[] = {
        {"standard", FamilyAnimationType::FAMILY_ANIM_STANDARD},
        {"mage", FamilyAnimationType::FAMILY_ANIM_MAGE},
        {"skeleton", FamilyAnimationType::FAMILY_ANIM_SKELETON},
        {"giant_skeleton", FamilyAnimationType::FAMILY_ANIM_GIANT_SKELETON},
        {"slime", FamilyAnimationType::FAMILY_ANIM_SLIME},
        {"small_slime", FamilyAnimationType::FAMILY_ANIM_SMALL_SLIME},
        {"static", FamilyAnimationType::FAMILY_ANIM_STATIC},
    };
    for (const auto& [name, expected] : animation_types) {
        FamilyAnimationType actual{};
        ASSERT_TRUE(og::families::animation_type_from_name(name, actual));
        ASSERT_EQ(actual, expected);
    }
    FamilyAnimationType unused{};
    ASSERT_FALSE(og::families::animation_type_from_name("moonwalk", unused));

    ASSERT_EQ(og::families::bit_flag_from_name("FLYING"), BIT_FLYING);
    ASSERT_EQ(og::families::bit_flag_from_name("ETHEREAL"), BIT_ETHEREAL);
    ASSERT_EQ(og::families::bit_flag_from_name("SPELUNKING"), 0);
}

// ---------------------------------------------------------------------------
// The committed core pack, declared
// ---------------------------------------------------------------------------

namespace {

// The first id a `wire_id = 'auto'` weapon takes: New Specials reserves core
// weapon ids 20 (bone wall) and 21 (war banner), so the weapon floor is
// one above every other order's (21).
constexpr int kFirstAutoWeaponId = 22;

// The five registries are process-global and every install test shares
// them. Frees the pack-installed slots on the way IN and OUT, so a
// shuffled run order can never leak a mod family into a test that counts
// core families (and so each test's `auto` ids start from the same place).
// Core pins are never touched by reset_all_registry_mod_slots().
class ModSlotGuard {
public:
    // declare_or_die() clears the family-chunk store on the way in and out,
    // so the shipped chunks come back too — destroyed after the dump compare
    // below, which therefore still sees exactly what the test left.
    og::test::ScopedPackStoreState pack_store_restore_;

    ModSlotGuard()
    {
        init_all_registries();
        reset_all_registry_mod_slots();
        entry_ = og::testing::dump_installed_families();
    }
    ~ModSlotGuard()
    {
        reset_all_registry_mod_slots();
        const std::string exit = og::testing::dump_installed_families();
        EXPECT_EQ(entry_, exit)
            << "this test left a CORE pin edited: the mod-slot reset does "
               "not undo one, so every later test in a --gtest_shuffle order "
               "inherits it. Hold a CorePinGuard (or RegistrySnapshotGuard) "
               "over the install.\n"
            << og::testing::first_registry_difference(entry_, exit);
    }

    ModSlotGuard(const ModSlotGuard&) = delete;
    ModSlotGuard& operator=(const ModSlotGuard&) = delete;

private:
    std::string entry_;
};

// Loads the committed core pack the way the loader does: every
// families/*.lua in sorted filename order, evaluated by the declaration
// pass into ONE ClasspackData. The pack header is og.pack, declared in
// families/00-pack.lua like everything else. Every committed-core test
// goes through it.
void load_committed_core_pack(ClasspackData& data)
{
    const auto read_all = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        std::stringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    };
    std::vector<std::filesystem::path> family_chunks;
    for (const auto& entry :
         std::filesystem::directory_iterator("packs/core/families"))
    {
        if (entry.path().extension() == ".lua")
            family_chunks.push_back(entry.path());
    }
    std::sort(family_chunks.begin(), family_chunks.end());
    // 76 declaration files (the slime trio shares one; the CTF flag/
    // waypoint pair left with the CTF retirement; New Specials added the
    // kit marker, the mine, the wail, the hook blade, the ember, the bone
    // wall and the war banner) plus the header.
    ASSERT_EQ(family_chunks.size(), 77u);
    for (const std::filesystem::path& p : family_chunks) {
        og::script::register_pack_family_chunk(
            {"core", "packs/core/families/" + p.filename().string(),
             read_all(p)});
    }
    const og::script::DeclareResult declared =
        og::script::declare_pack_families("core", data);
    ASSERT_TRUE(declared.ok) << declared.error;
}

// Restores one core pin verbatim. The mod-slot reset deliberately leaves
// the pins alone, so a test that installs over one has to put it back or
// every later test (in any --gtest_shuffle order) inherits the edit.
class CorePinGuard {
public:
    explicit CorePinGuard(int family_id)
        : family_id_(family_id), saved_(*get_family_descriptor(family_id))
    {
        // Installing over a slot replaces its tuning too (an entry that
        // declares none erases what was there), so the pin is not restored
        // by the descriptor alone.
        if (const og::script::TuningMap* tuning =
                og::script::family_tuning(Order::Living, family_id))
            saved_tuning_ = *tuning;
    }
    ~CorePinGuard()
    {
        set_family_descriptor(family_id_, saved_);
        og::script::set_family_tuning(Order::Living, family_id_, saved_tuning_);
    }

    CorePinGuard(const CorePinGuard&) = delete;
    CorePinGuard& operator=(const CorePinGuard&) = delete;

private:
    int family_id_;
    FamilyDescriptor saved_;
    og::script::TuningMap saved_tuning_;
};

}  // namespace

TEST(CommittedCorePack, matches_the_built_in_registries)
{
    ClasspackData data;
    load_committed_core_pack(data);
    if (::testing::Test::HasFatalFailure())
        return;
    // The og.pack header, which is all families/00-pack.lua declares.
    ASSERT_EQ(data.pack, "core");
    ASSERT_EQ(data.version, "1");
    ASSERT_EQ(data.title, "OpenGlad Core Families");
    ASSERT_EQ(data.authors, "FSGames / the OpenGlad project");
    ASSERT_EQ(data.living.size(), static_cast<std::size_t>(NUM_FAMILIES));
    // 20 classic weapons plus the New Specials bone wall (wire id 20) and
    // war banner (wire id 21).
    ASSERT_EQ(data.weapons.size(), 22u);
    // 13 classic effects plus the New Specials mine, wail, hook blade, ember
    // and kit marker (wire ids 13 to 17).
    ASSERT_EQ(data.effects.size(), 18u);
    ASSERT_EQ(data.treasures.size(), 13u);
    ASSERT_EQ(data.generators.size(), 4u);

    init_all_registries();
    // Spot-check the soldier entry against the live registry: the
    // committed declaration must mirror the C++ descriptor data exactly.
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(fd, nullptr);
    const auto& e = data.living[0];
    ASSERT_EQ(e.id, "core:soldier");
    ASSERT_EQ(e.wire_id, "0");
    ASSERT_EQ(*e.name, fd->name);
    ASSERT_TRUE(e.stats.has_value());
    ASSERT_EQ(e.stats->strength, fd->base_stats[StatAxis::Strength]);
    ASSERT_EQ(e.stats->dexterity, fd->base_stats[StatAxis::Dexterity]);
    ASSERT_EQ(e.stats->constitution, fd->base_stats[StatAxis::Constitution]);
    ASSERT_EQ(e.stats->intelligence, fd->base_stats[StatAxis::Intelligence]);
    ASSERT_EQ(e.stats->armor, fd->base_stats[StatAxis::Armor]);
    ASSERT_EQ(e.stats->level, fd->base_stats[StatAxis::Level]);
    ASSERT_TRUE(e.combat.has_value());
    ASSERT_EQ(e.combat->hp, fd->combat.hp);
    ASSERT_EQ(e.combat->melee_damage, fd->combat.melee_damage);
    ASSERT_EQ(e.combat->stepsize, fd->combat.stepsize);
    ASSERT_EQ(e.combat->fire_delay, fd->combat.fire_delay);
    ASSERT_EQ(e.combat->fire_mp_cost, fd->combat.fire_mp_cost);
    ASSERT_TRUE(e.costs.has_value());
    ASSERT_EQ(e.costs->hire, fd->hiring_cost);
    ASSERT_TRUE(e.costs->train.has_value());
    ASSERT_EQ(e.costs->train->strength, fd->stat_costs[StatAxis::Strength]);
    ASSERT_EQ(e.costs->train->armor, fd->stat_costs[StatAxis::Armor]);
    // The specials list is slot-ordered and its ids are what soldier.lua
    // keys its handlers by; the disabled slots it omits are the registry
    // defaults (index 0 is the engine artifact, index 5 is unused here).
    ASSERT_TRUE(e.specials.has_value());
    ASSERT_EQ(e.specials->size(), 4u);
    for (const og::data::ClasspackSpecialEntry& s : *e.specials) {
        ASSERT_STREQ(s.name.c_str(), fd->special_names[s.slot]);
        ASSERT_EQ(s.mp_cost, fd->special_cost[s.slot]);
        ASSERT_STREQ(s.id.c_str(), fd->special_ids[s.slot]);
    }
    ASSERT_EQ((*e.specials)[0].id, "charge");
    ASSERT_EQ((*e.specials)[0].slot, 1);
    ASSERT_EQ((*e.specials)[3].id, "disarm");
    ASSERT_EQ((*e.specials)[3].slot, 4);
    ASSERT_EQ(e.default_weapon.value_or(""), "core:knife");
    ASSERT_EQ(e.description.value, fd->description);
    ASSERT_EQ(e.names->size(),
              static_cast<std::size_t>(fd->name_pool_size));
    ASSERT_EQ(e.animation.value_or(""), "standard");

    // Every living entry's wire_id is the pinned legacy byte, and every one
    // of them declares all four blocks. A family that omitted one would
    // install whatever the registry slot happened to hold, which for a mod
    // slot is nothing at all.
    for (std::size_t i = 0; i < data.living.size(); i++) {
        ASSERT_EQ(data.living[i].wire_id, std::to_string(i));
        ASSERT_TRUE(data.living[i].stats.has_value()) << data.living[i].id;
        ASSERT_TRUE(data.living[i].combat.has_value()) << data.living[i].id;
        ASSERT_TRUE(data.living[i].costs.has_value()) << data.living[i].id;
        ASSERT_TRUE(data.living[i].specials.has_value()) << data.living[i].id;
    }
}

// ---------------------------------------------------------------------------
// Registry install: declared data overwrites, callbacks preserved
// ---------------------------------------------------------------------------

TEST(ClasspackInstall, overrides_data_preserves_callbacks)
{
    init_all_registries();
    CorePinGuard pin(FAMILY_SOLDIER);
    const FamilyDescriptor before = *get_family_descriptor(FAMILY_SOLDIER);

    og::data::ClasspackData data;
    data.pack = "test";
    og::data::ClasspackLivingEntry e;
    e.id = "test:soldier_override";
    e.wire_id = "0"; // pins the soldier slot
    e.stats = og::data::ClasspackStatsBlock{99, 6, 12, 8, 9, 1};
    e.death_message.present = true;
    e.death_message.value = "SOLDIER TESTED";
    e.names = std::vector<std::string>{"Alpha", "Beta"};
    data.living.push_back(std::move(e));

    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* after = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(after, nullptr);
    // Declared fields reflect the override...
    ASSERT_EQ(after->base_stats[0], 99);
    ASSERT_STREQ(after->death_message, "SOLDIER TESTED");
    ASSERT_EQ(after->name_pool_size, 2);
    ASSERT_STREQ(after->name_pool[0], "Alpha");
    ASSERT_STREQ(after->name_pool[1], "Beta");
    // ...undeclared data fields keep their current values...
    ASSERT_EQ(after->hiring_cost, before.hiring_cost);
    ASSERT_STREQ(after->name, "SOLDIER");
    ASSERT_EQ(after->description, before.description)
        << "absent description must keep the exact current pointer";
    ASSERT_EQ(after->default_weapon, before.default_weapon);
    // ...and the promotion callback pointer is preserved unchanged.
    ASSERT_EQ(after->promotion_new_level, before.promotion_new_level);
}

// #209: `radar_ping = true` rides the presentation fold onto the
// descriptor's RadarBlip; an absent key keeps the current (false) value.
TEST(ClasspackInstall, radar_ping_installs_onto_the_descriptor)
{
    init_all_registries();
    CorePinGuard pin(FAMILY_SOLDIER);
    const FamilyDescriptor before = *get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_FALSE(before.radar.ping) << "core families ship no ping";

    og::data::ClasspackData data;
    data.pack = "test";
    og::data::ClasspackLivingEntry e;
    e.id = "test:soldier_ping";
    e.wire_id = "0"; // pins the soldier slot
    e.presentation.radar_ping = true;
    data.living.push_back(std::move(e));

    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
    const FamilyDescriptor* after = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(after, nullptr);
    EXPECT_TRUE(after->radar.ping);
    EXPECT_EQ(after->radar.color, before.radar.color)
        << "ping never disturbs the blip colour";

    // A second declaration that omits the key keeps the current value.
    og::data::ClasspackData keep;
    keep.pack = "test";
    og::data::ClasspackLivingEntry e2;
    e2.id = "test:soldier_ping2";
    e2.wire_id = "0";
    keep.living.push_back(std::move(e2));
    ASSERT_EQ(og::resources::install_classpack_data(std::move(keep)), 1);
    EXPECT_TRUE(get_family_descriptor(FAMILY_SOLDIER)->radar.ping)
        << "omitting radar_ping keeps whatever the slot holds";
}

TEST(ClasspackInstall, wire_id_pins_and_references_resolve)
{
    init_all_registries();
    CorePinGuard pin_mage(FAMILY_MAGE);
    const GeneratorFamilyDescriptor before_tent =
        *get_generator_family_descriptor(FAMILY_TENT);

    og::data::ClasspackData data;
    {
        og::data::ClasspackLivingEntry e;
        e.id = "test:mage_override";
        e.wire_id = "3"; // FAMILY_MAGE
        e.default_weapon = "core:rock";
        e.promotes_to.present = true; // explicit ~ → no promotion
        e.promotes_to.is_null = true;
        data.living.push_back(std::move(e));
    }
    {
        og::data::ClasspackGeneratorEntry g;
        g.id = "test:tent_override";
        g.wire_id = "0"; // FAMILY_TENT
        g.default_weapon = "core:ghost"; // living family reference
        data.generators.push_back(std::move(g));
    }
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 2);

    const FamilyDescriptor* mage = get_family_descriptor(FAMILY_MAGE);
    ASSERT_EQ(mage->default_weapon, FAMILY_ROCK)
        << "default_weapon resolves through the weapon registry";
    ASSERT_EQ(mage->promotes_to, -1) << "explicit ~ clears the promotion";

    const GeneratorFamilyDescriptor* tent =
        get_generator_family_descriptor(FAMILY_TENT);
    ASSERT_EQ(tent->default_weapon, FAMILY_GHOST)
        << "generator default_weapon resolves through the living registry";

    ASSERT_TRUE(set_generator_family_descriptor(FAMILY_TENT, before_tent));
}

TEST(ClasspackInstall, a_declaration_installs_and_skips_bad_refs)
{
    ModSlotGuard mod_slots;
    const WeaponFamilyDescriptor before_rock =
        *get_weapon_family_descriptor(FAMILY_ROCK);
    const FamilyDescriptor before_elf = *get_family_descriptor(FAMILY_ELF);

    og::data::ClasspackData data;
    declare_or_die(
        "og.family('weapon', { id = 'test:rock', wire_id = 1,\n"
        "                      fire_sound = 42,\n"
        "                      flags = { 'MAGICAL', 'FIRE' } })\n"
        "og.family('living', { id = 'test:elf', wire_id = 1,\n"
        "                      default_weapon = 'test:no_such_weapon',\n"
        "                      animation = 'moonwalk',\n"
        "                      costs = { hire = 7 } })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 2);

    const WeaponFamilyDescriptor* rock =
        get_weapon_family_descriptor(FAMILY_ROCK);
    ASSERT_EQ(rock->fire_sound, 42);
    ASSERT_EQ(rock->init_bit_flags, BIT_MAGICAL | BIT_FIRE);

    const FamilyDescriptor* elf = get_family_descriptor(FAMILY_ELF);
    ASSERT_EQ(elf->hiring_cost, 7) << "good fields apply";
    ASSERT_EQ(elf->default_weapon, before_elf.default_weapon)
        << "unresolved reference keeps the current value";
    ASSERT_EQ(elf->animation_type, before_elf.animation_type)
        << "unknown animation name keeps the current value";

    ASSERT_TRUE(set_weapon_family_descriptor(FAMILY_ROCK, before_rock));
    ASSERT_TRUE(set_family_descriptor(FAMILY_ELF, before_elf));
}

// ---------------------------------------------------------------------------
// The named blocks → the descriptor's parallel arrays
// ---------------------------------------------------------------------------
//
// A living descriptor still holds the shapes the DOS data files had: six
// base_stats columns, six stat_costs columns, and three parallel
// special_* arrays with a dead slot 0 and a disabled-cost sentinel. The
// declaration spells none of that — it names its axes and lists its
// specials — so the fold is the installer's, and these four cases are what
// says it folds the way the arrays were written by hand.

namespace {

// The soldier's shipped numbers, on a free wire slot. Every value is one
// the original arrays carried:
//   base_stats: [12, 6, 12, 8, 9, 1]      hiring_cost: 250
//   derived_bonuses: [120, 0, 20, 0, 0, 0, 4, 6]   weapon_cost: 2
//   stat_costs: [6, 10, 6, 25, 50, 200]
//   special_costs: [5000, 25, 100, 120, 150, 5000]
//   special_names: ["NONE", "CHARGE", "BOOMERANG", "WHIRLWIND", "DISARM",
//                   "NONE"]
//   alternate_names: ["NONE", "NONE", "NONE", "MYSTIC MACE", "NONE", "NONE"]
constexpr const char* kSoldierDecl = R"LUA(
og.family('living', {
  id = 'decl:soldier',
  wire_id = 61,
  name = 'SOLDIER',
  stats  = { strength = 12, dexterity = 6, constitution = 12,
             intelligence = 8, armor = 9, level = 1 },
  combat = { hp = 120, melee_damage = 20, stepsize = 4,
             fire_delay = 6, fire_mp_cost = 2 },
  costs  = { hire = 250,
             train = { strength = 6, dexterity = 10, constitution = 6,
                       intelligence = 25, armor = 50, level = 200 } },
  specials = {
    { id = 'charge',    name = 'CHARGE',    mp_cost = 25 },
    { id = 'boomerang', name = 'BOOMERANG', mp_cost = 100 },
    { id = 'whirlwind', name = 'WHIRLWIND', mp_cost = 120,
      alternate = { name = 'MYSTIC MACE' } },
    { id = 'disarm',    name = 'DISARM',    mp_cost = 150 },
  },
})
)LUA";

}  // namespace

TEST(ClasspackInstall, a_declaration_installs_the_shipped_soldier_bytes)
{
    ModSlotGuard mod_slots;

    ClasspackData data;
    declare_or_die(kSoldierDecl, data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* d = get_family_descriptor(61);
    ASSERT_NE(d, nullptr);

    // The six base_stats columns, in the order the array had them.
    const std::int32_t stats[StatAxis::Count] = {12, 6, 12, 8, 9, 1};
    const std::int32_t train[StatAxis::Count] = {6, 10, 6, 25, 50, 200};
    for (int i = 0; i < StatAxis::Count; i++) {
        ASSERT_EQ(d->base_stats[i], stats[i]) << "base_stats " << i;
        ASSERT_EQ(d->stat_costs[i], train[i]) << "stat_costs " << i;
    }
    ASSERT_EQ(d->hiring_cost, 250);
    // The four live derived_bonuses columns: 0, 2, 6, 7.
    ASSERT_EQ(d->combat.hp, 120.0f);
    ASSERT_EQ(d->combat.melee_damage, 20.0f);
    ASSERT_EQ(d->combat.stepsize, 4.0f);
    ASSERT_EQ(d->combat.fire_delay, 6.0f);
    ASSERT_EQ(d->combat.fire_mp_cost, 2);

    // The three parallel special arrays, folded out of one list. Slot 0 is
    // the engine artifact and slot 5 was never declared; both are the
    // disabled pair, which is what the arrays spelled out by hand.
    const char* names[FD_NUM_SPECIALS] = {"NONE",      "CHARGE",   "BOOMERANG",
                                          "WHIRLWIND", "DISARM",   "NONE"};
    const unsigned short costs[FD_NUM_SPECIALS] = {5000, 25, 100, 120, 150,
                                                   5000};
    for (int i = 0; i < FD_NUM_SPECIALS; i++) {
        ASSERT_STREQ(d->special_names[i], names[i]) << "slot " << i;
        ASSERT_EQ(d->special_cost[i], costs[i]) << "slot " << i;
    }
    ASSERT_STREQ(d->alternate_names[3], "MYSTIC MACE");
    ASSERT_STREQ(d->alternate_names[1], "NONE");

    // ...and the ids the arrays could not spell: a script keys its handler
    // by these, and og.family binds its casts through them.
    ASSERT_STREQ(d->special_ids[1], "charge");
    ASSERT_STREQ(d->special_ids[4], "disarm");
    ASSERT_EQ(d->special_ids[0], nullptr) << "slot 0 is not a special";
    ASSERT_EQ(d->special_ids[5], nullptr) << "undeclared slot has no id";
}

// A specials list is not sparse: it rewrites all five slots. Anything else
// and a mod that renamed one special would silently inherit four.
TEST(ClasspackInstall, a_specials_list_rewrites_every_slot)
{
    ModSlotGuard mod_slots;
    ClasspackData full;
    declare_or_die(kSoldierDecl, full);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(full)), 1);
    ASSERT_STREQ(get_family_descriptor(61)->special_names[4], "DISARM");

    ClasspackData thin;
    declare_or_die(
        "og.family('living', { id = 'decl:soldier', wire_id = 61,\n"
        "  specials = { { id = 'charge', name = 'CHARGE',\n"
        "                 mp_cost = 25 } } })\n",
        thin);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(thin)), 1);

    const FamilyDescriptor* d = get_family_descriptor(61);
    ASSERT_STREQ(d->special_names[1], "CHARGE");
    ASSERT_STREQ(d->special_names[4], "NONE");
    ASSERT_EQ(d->special_cost[4], kSpecialCostDisabled);
    ASSERT_EQ(d->special_ids[4], nullptr);
    // Everything outside the list is untouched by a sparse entry.
    ASSERT_EQ(d->base_stats[StatAxis::Strength], 12);
}

// `slot = N` jumps the cursor and the list resumes after it, so a family
// can leave a hole where an older one had a special and still fill slot 5.
TEST(ClasspackInstall, an_explicit_slot_leaves_a_hole_behind_it)
{
    ModSlotGuard mod_slots;
    ClasspackData data;
    declare_or_die(
        "og.family('living', { id = 'decl:slots', wire_id = 62,\n"
        "  specials = {\n"
        "    { id = 'a', name = 'A', mp_cost = 1 },\n"
        "    { id = 'b', name = 'B', mp_cost = 2, slot = 4 },\n"
        "    { id = 'c', name = 'C', mp_cost = 3 } } })\n",
        data);
    const auto& list = *data.living[0].specials;
    ASSERT_EQ(list[0].slot, 1);
    ASSERT_EQ(list[1].slot, 4);
    ASSERT_EQ(list[2].slot, 5) << "the list resumes after an explicit slot";

    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
    const FamilyDescriptor* d = get_family_descriptor(62);
    ASSERT_NE(d, nullptr);
    ASSERT_STREQ(d->special_names[1], "A");
    ASSERT_STREQ(d->special_names[2], "NONE") << "the hole is a hole";
    ASSERT_STREQ(d->special_names[3], "NONE");
    ASSERT_STREQ(d->special_names[4], "B");
    ASSERT_STREQ(d->special_names[5], "C")
        << "slot 5 is real: a level-13 caster cycles into it";
    ASSERT_EQ(d->special_cost[5], 3);
    ASSERT_STREQ(d->special_ids[5], "c");
}

// A training table names only the axes it prices. The rest install 0 —
// free to train, exactly as the original tables shipped it.
TEST(ClasspackInstall, absent_train_axes_install_zero)
{
    ModSlotGuard mod_slots;
    ClasspackData data;
    declare_or_die(
        "og.family('living', { id = 'decl:sparse', wire_id = 63,\n"
        "  costs = { hire = 40, train = { strength = 7 } } })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
    const FamilyDescriptor* d = get_family_descriptor(63);
    ASSERT_NE(d, nullptr);
    ASSERT_EQ(d->hiring_cost, 40);
    ASSERT_EQ(d->stat_costs[StatAxis::Strength], 7);
    ASSERT_EQ(d->stat_costs[StatAxis::Armor], 0)
        << "an unpriced axis is 0, exactly as v1 shipped it";
}

// ---------------------------------------------------------------------------
// Mod families above the core pins
// ---------------------------------------------------------------------------

namespace {

// Which ids of one order currently answer a descriptor. Used to prove an
// install changes exactly one slot and leaves every never-populated id
// answering nullptr.
template <typename GetFn>
std::vector<bool> populated_map(GetFn get)
{
    std::vector<bool> out(static_cast<std::size_t>(NUM_FAMILY_SLOTS), false);
    for (int id = 0; id < NUM_FAMILY_SLOTS; id++)
        out[static_cast<std::size_t>(id)] = get(id) != nullptr;
    return out;
}

}  // namespace

// The headline third-party-class case: a pack entry with `wire_id: auto`
// must land in a real slot above the core pins, become visible through the
// ordinary getter, and resolve by string id — while every id the install
// did NOT claim keeps answering nullptr.
TEST(ClasspackInstall, auto_wire_id_lands_above_core_pins_and_resolves)
{
    ModSlotGuard guard;

    const std::vector<bool> living_before =
        populated_map(get_family_descriptor);
    const std::vector<bool> weapon_before =
        populated_map(get_weapon_family_descriptor);
    const std::vector<bool> effect_before =
        populated_map(get_effect_family_descriptor);
    ASSERT_EQ(get_family_descriptor(NUM_FAMILIES), nullptr)
        << "the first living mod slot starts free";

    og::data::ClasspackData data;
    data.pack = "mod";
    {
        og::data::ClasspackLivingEntry e;
        e.id = "mod:warlock";
        e.wire_id = "auto";
        e.name = "WARLOCK";
        e.costs = hire_only(250);
        e.default_weapon = "core:knife";
        e.death_message.present = true;
        e.death_message.value = "WARLOCK UNDONE";
        data.living.push_back(std::move(e));
    }
    {
        // The weapon auto counter starts at 22 (New Specials reserves core
        // weapon ids 20 and 21), so this lands ABOVE the slots 20 and 21 — free in
        // this test's registry — a hole the id scans must walk past rather
        // than mistake for the end of the registry.
        og::data::ClasspackWeaponEntry w;
        w.id = "mod:hexbolt";
        w.wire_id = "auto";
        w.name = "HEXBOLT";
        w.fire_sound = 42;
        data.weapons.push_back(std::move(w));
    }
    {
        // Effects pin only 13 core ids, so this one sits above EIGHT
        // consecutive free slots (13..20).
        og::data::ClasspackEffectEntry fx;
        fx.id = "mod:hexburst";
        fx.wire_id = "auto";
        fx.name = "HEXBURST";
        fx.loops_animation = true;
        data.effects.push_back(std::move(fx));
    }
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 3);

    // (a) the auto ids land above the core pins.
    const int living_id =
        og::families::resolve_family_string_id(Order::Living, "mod:warlock");
    const int weapon_id =
        og::families::resolve_family_string_id(Order::Weapon, "mod:hexbolt");
    const int effect_id =
        og::families::resolve_family_string_id(Order::FX, "mod:hexburst");
    ASSERT_GE(living_id, NUM_FAMILIES) << "mod living family below the pins";
    ASSERT_GE(weapon_id, NUM_FAMILIES) << "mod weapon family below the pins";
    ASSERT_GE(effect_id, NUM_FAMILIES) << "mod effect family below the pins";
    // A fresh auto counter starts each order at its floor — the first id
    // past the living pins, and one higher for weapons — so the assignment
    // is exactly reproducible.
    EXPECT_EQ(living_id, NUM_FAMILIES);
    EXPECT_EQ(weapon_id, kFirstAutoWeaponId);
    EXPECT_EQ(effect_id, NUM_FAMILIES);

    // (b) the ordinary getters hand the mod descriptors back.
    const FamilyDescriptor* warlock = get_family_descriptor(living_id);
    ASSERT_NE(warlock, nullptr);
    EXPECT_EQ(warlock->family_id, living_id);
    EXPECT_STREQ(warlock->name, "WARLOCK");
    EXPECT_EQ(warlock->hiring_cost, 250);
    EXPECT_EQ(warlock->default_weapon, FAMILY_KNIFE)
        << "a mod family's references resolve against the core registries";
    EXPECT_STREQ(warlock->death_message, "WARLOCK UNDONE");

    const WeaponFamilyDescriptor* hexbolt =
        get_weapon_family_descriptor(weapon_id);
    ASSERT_NE(hexbolt, nullptr);
    EXPECT_STREQ(hexbolt->name, "HEXBOLT");
    EXPECT_EQ(hexbolt->fire_sound, 42);

    const EffectFamilyDescriptor* hexburst =
        get_effect_family_descriptor(effect_id);
    ASSERT_NE(hexburst, nullptr);
    EXPECT_STREQ(hexburst->name, "HEXBURST");
    EXPECT_TRUE(hexburst->loops_animation);

    // (c) exactly one slot per order changed; every id in between — and
    // every id above — still answers nullptr.
    const std::vector<bool> living_after =
        populated_map(get_family_descriptor);
    const std::vector<bool> weapon_after =
        populated_map(get_weapon_family_descriptor);
    const std::vector<bool> effect_after =
        populated_map(get_effect_family_descriptor);
    for (int id = 0; id < NUM_FAMILY_SLOTS; id++) {
        const auto i = static_cast<std::size_t>(id);
        EXPECT_EQ(living_after[i], living_before[i] || id == living_id)
            << "living slot " << id;
        EXPECT_EQ(weapon_after[i], weapon_before[i] || id == weapon_id)
            << "weapon slot " << id;
        EXPECT_EQ(effect_after[i], effect_before[i] || id == effect_id)
            << "effect slot " << id;
    }
    // Spelled out for the specific holes the scans have to survive.
    EXPECT_EQ(get_weapon_family_descriptor(weapon_id - 1), nullptr)
        << "weapon slot 21 is free here and must stay invisible";
    EXPECT_EQ(get_weapon_family_descriptor(weapon_id - 2), nullptr)
        << "weapon slot 20 is free here and must stay invisible";
    for (int id = 13; id < effect_id; id++)
        EXPECT_EQ(get_effect_family_descriptor(id), nullptr)
            << "effect slot " << id << " was never populated";
}

// An explicitly pinned mod id far above the pins: the id scans must walk
// the whole byte range, not stop at the first free slot.
TEST(ClasspackInstall, pinned_mod_id_resolves_across_a_gap)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id = "mod:lich";
    e.wire_id = "40";  // deliberate gap: 21..39 stay free
    e.name = "LICH";
    e.costs = hire_only(900);
    data.living.push_back(std::move(e));
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* lich = get_family_descriptor(40);
    ASSERT_NE(lich, nullptr);
    EXPECT_STREQ(lich->name, "LICH");
    EXPECT_EQ(lich->family_id, 40);
    EXPECT_EQ(lich->hiring_cost, 900);

    for (int id = NUM_FAMILIES; id < 40; id++)
        EXPECT_EQ(get_family_descriptor(id), nullptr) << "gap slot " << id;

    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "mod:lich"),
              40)
        << "the name scan must walk past the 21..39 gap";
    // A gap slot has no positional escape.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:#30"),
              -1)
        << "an unpopulated id must not become resolvable";
}

// The top of the byte range is a usable slot; anything outside it is not.
TEST(ClasspackInstall, wire_ids_outside_the_byte_range_are_skipped)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    for (const char* bad : {"256", "-1", "banana", "12x"}) {
        og::data::ClasspackLivingEntry e;
        e.id = std::string("mod:bad_") + bad;
        e.wire_id = bad;
        e.costs = hire_only(1);
        data.living.push_back(std::move(e));
    }
    {
        og::data::ClasspackLivingEntry e;
        e.id = "mod:edge";
        e.wire_id = "255";  // the last slot a family byte can name
        e.name = "EDGE";
        data.living.push_back(std::move(e));
    }
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1)
        << "only the in-range pin installs";

    const FamilyDescriptor* edge =
        get_family_descriptor(NUM_FAMILY_SLOTS - 1);
    ASSERT_NE(edge, nullptr);
    EXPECT_STREQ(edge->name, "EDGE");
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "mod:edge"),
              NUM_FAMILY_SLOTS - 1);
}

// reset_all_registry_mod_slots() is what makes a re-install mirror exactly
// the packs mounted now: an unmounted pack must leave no family behind,
// and the core pins must survive untouched.
TEST(ClasspackInstall, reset_mod_slots_frees_pack_families_and_keeps_core)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id = "mod:transient";
    e.wire_id = "auto";
    e.name = "TRANSIENT";
    data.living.push_back(std::move(e));
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
    ASSERT_NE(get_family_descriptor(NUM_FAMILIES), nullptr);

    reset_all_registry_mod_slots();

    EXPECT_EQ(get_family_descriptor(NUM_FAMILIES), nullptr)
        << "the pack family is gone";
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "mod:transient"),
              -1)
        << "and is no longer resolvable by string id";
    for (int id = 0; id < NUM_FAMILIES; id++)
        EXPECT_NE(get_family_descriptor(id), nullptr)
            << "core pin " << id << " must survive the reset";
    EXPECT_STREQ(get_family_descriptor(FAMILY_SOLDIER)->name, "SOLDIER");
}

// ---------------------------------------------------------------------------
// Pack namespaces are a real scope
// ---------------------------------------------------------------------------

namespace {

// One living entry, spelled out because these tests care about exactly two
// fields: the declared id and the display name.
og::data::ClasspackData one_living(const char* pack, const char* id,
                                   const char* wire_id, const char* name,
                                   std::int32_t hiring_cost)
{
    og::data::ClasspackData data;
    data.pack = pack;
    og::data::ClasspackLivingEntry e;
    e.id = id;
    e.wire_id = wire_id;
    e.name = name;
    e.costs = hire_only(hiring_cost);
    data.living.push_back(std::move(e));
    return data;
}

// Restores every populated slot of all five registries verbatim. Same
// reason as CorePinGuard above, for a test that installs a whole pack over
// the pins.
class RegistrySnapshotGuard {
public:
    RegistrySnapshotGuard()
        : living_(grab<FamilyDescriptor>(get_family_descriptor)),
          weapons_(grab<WeaponFamilyDescriptor>(get_weapon_family_descriptor)),
          effects_(grab<EffectFamilyDescriptor>(get_effect_family_descriptor)),
          treasures_(
              grab<TreasureFamilyDescriptor>(get_treasure_family_descriptor)),
          generators_(grab<GeneratorFamilyDescriptor>(
              get_generator_family_descriptor))
    {
    }

    ~RegistrySnapshotGuard()
    {
        put(living_, set_family_descriptor);
        put(weapons_, set_weapon_family_descriptor);
        put(effects_, set_effect_family_descriptor);
        put(treasures_, set_treasure_family_descriptor);
        put(generators_, set_generator_family_descriptor);
    }

    RegistrySnapshotGuard(const RegistrySnapshotGuard&) = delete;
    RegistrySnapshotGuard& operator=(const RegistrySnapshotGuard&) = delete;

private:
    template <typename Desc, typename Get>
    static std::vector<std::pair<int, Desc>> grab(Get get)
    {
        std::vector<std::pair<int, Desc>> out;
        for (int id = 0; id < NUM_FAMILY_SLOTS; id++)
            if (const Desc* d = get(id))
                out.emplace_back(id, *d);
        return out;
    }

    template <typename Desc, typename Set>
    static void put(const std::vector<std::pair<int, Desc>>& saved, Set set)
    {
        for (const auto& entry : saved)
            (void)set(entry.first, entry.second);
    }

    std::vector<std::pair<int, FamilyDescriptor>> living_;
    std::vector<std::pair<int, WeaponFamilyDescriptor>> weapons_;
    std::vector<std::pair<int, EffectFamilyDescriptor>> effects_;
    std::vector<std::pair<int, TreasureFamilyDescriptor>> treasures_;
    std::vector<std::pair<int, GeneratorFamilyDescriptor>> generators_;
};

}  // namespace

// THE pluggability case: two independent packs that each ship a "WARLOCK".
// The fully-qualified declared id keeps each one separately addressable.
TEST(FamilyStringIds, two_packs_may_ship_the_same_family_name)
{
    ModSlotGuard guard;

    // Explicit wire ids: each install_classpack_data call starts its own
    // auto counter (a real install pass shares one across all packs), so
    // two separate calls would both claim the first auto slot.
    ASSERT_EQ(og::resources::install_classpack_data(
                  one_living("alpha", "alpha:warlock", "30", "WARLOCK", 111)),
              1);
    ASSERT_EQ(og::resources::install_classpack_data(
                  one_living("beta", "beta:warlock", "31", "WARLOCK", 222)),
              1);

    const int alpha =
        og::families::resolve_family_string_id(Order::Living, "alpha:warlock");
    const int beta =
        og::families::resolve_family_string_id(Order::Living, "beta:warlock");
    ASSERT_EQ(alpha, 30);
    ASSERT_EQ(beta, 31);
    ASSERT_NE(alpha, beta) << "the namespace is what tells them apart";

    // Each id reaches its OWN descriptor, not merely a valid one.
    ASSERT_NE(get_family_descriptor(alpha), nullptr);
    ASSERT_NE(get_family_descriptor(beta), nullptr);
    EXPECT_EQ(get_family_descriptor(alpha)->hiring_cost, 111);
    EXPECT_EQ(get_family_descriptor(beta)->hiring_cost, 222);
    EXPECT_STREQ(get_family_descriptor(alpha)->declared_id, "alpha:warlock");
    EXPECT_STREQ(get_family_descriptor(beta)->declared_id, "beta:warlock");

    // Case and spaces normalize on both sides, as for bare names.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "Alpha:Warlock"),
              alpha);

    // The documented fallbacks: a bare name, or a namespace nobody
    // declared, still resolve — to the lowest matching byte.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "warlock"),
              alpha)
        << "bare names keep working; first match wins";
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "gamma:warlock"),
              alpha)
        << "an undeclared namespace falls back to the bare-name match";
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "alpha:no_such"),
              -1)
        << "a namespace that exists does not invent families";
}

// With the real core pack installed, EVERY id it declares — all 71 across
// the five orders, positional escapes included — must resolve to the byte
// the pack pinned. This is what every `og.family_id(order, "core:...")` in
// packs/core/families/*.lua depends on.
TEST(FamilyStringIds, every_committed_core_pack_id_resolves_to_its_wire_id)
{
    ModSlotGuard mods;
    RegistrySnapshotGuard pins;

    ClasspackData data;
    load_committed_core_pack(data);
    if (::testing::Test::HasFatalFailure())
        return;

    // (order, declared id, pinned wire id) for every entry, kept before the
    // install moves the parsed data into the process-lifetime store.
    std::vector<std::tuple<Order, std::string, int>> expected;
    const auto collect = [&expected](Order order, const auto& entries) {
        for (const auto& e : entries)
            expected.emplace_back(order, e.id, std::stoi(e.wire_id));
    };
    collect(Order::Living, data.living);
    collect(Order::Weapon, data.weapons);
    collect(Order::FX, data.effects);
    collect(Order::Treasure, data.treasures);
    collect(Order::Generator, data.generators);
    ASSERT_EQ(expected.size(), 78u) << "the whole core pack";

    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 78);

    for (const auto& [order, id, wire] : expected) {
        EXPECT_EQ(og::families::resolve_family_string_id(order, id.c_str()),
                  wire)
            << id << " must resolve to its pinned byte";
    }
    EXPECT_STREQ(get_family_descriptor(FAMILY_SOLDIER)->declared_id,
                 "core:soldier");
    // The escapes the core pack ships for its own name collisions.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "core:#19"),
              FAMILY_GIANT_SKELETON);
    // Ruling R14: 18-20 carry their own display names, so each bare name
    // resolves to its own byte and the retired shared name BEAST to none.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "golem"),
              FAMILY_GOLEM);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "giant_skel"),
              FAMILY_GIANT_SKELETON);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "tower"),
              FAMILY_TOWER1);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "beast"), -1)
        << "no core living family is named BEAST any more";
}

// A mod family may reuse a CORE display name without shadowing the core
// family: "core:soldier" keeps its byte, the mod answers to its own id.
TEST(FamilyStringIds, a_mod_family_reusing_a_core_name_does_not_shadow_it)
{
    ModSlotGuard guard;

    ASSERT_EQ(og::resources::install_classpack_data(one_living(
                  "mod", "mod:soldier", "30", "SOLDIER", 777)),
              1);

    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:soldier"),
              FAMILY_SOLDIER);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "mod:soldier"),
              30);
    EXPECT_EQ(get_family_descriptor(FAMILY_SOLDIER)->hiring_cost, 250)
        << "the core soldier is untouched";
    EXPECT_EQ(get_family_descriptor(30)->hiring_cost, 777);

    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "soldier"),
              FAMILY_SOLDIER)
        << "the bare name still means the core family (lowest byte)";
}

// Two slots that declare the SAME id are ambiguous by name, but each remains
// addressable through the positional escape.
TEST(FamilyStringIds, duplicate_declared_ids_keep_positional_resolution)
{
    ModSlotGuard guard;

    og::data::ClasspackData data =
        one_living("dup", "dup:twin", "30", "FIRST TWIN", 1);
    {
        og::data::ClasspackLivingEntry e;
        e.id = "dup:twin";  // same declared id, different slot
        e.wire_id = "31";
        e.name = "SECOND TWIN";
        e.costs = hire_only(2);
        data.living.push_back(std::move(e));
    }
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 2);

    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "dup:#30"),
              30);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "dup:#31"),
              31);
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living, "dup:twin"),
              30)
        << "the ambiguous id itself resolves to the lowest byte";
    // Their display names differ, so the bare-name path still separates them.
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "second_twin"),
              31);
}

// Overriding a stock family in place — the supported reskin. Pin the core
// family's wire_id, KEEP its id, and every reference to "core:soldier"
// (Lua hook registrations included) keeps landing on the same byte.
TEST(ClasspackInstall, a_pack_may_override_a_core_family_in_place)
{
    ModSlotGuard guard;
    CorePinGuard pin(FAMILY_SOLDIER);

    ASSERT_EQ(og::resources::install_classpack_data(one_living(
                  "mod", "core:soldier", "0", "SOLDIER", 1234)),
              1);

    const FamilyDescriptor* soldier = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(soldier, nullptr);
    EXPECT_EQ(soldier->hiring_cost, 1234) << "the pack's data won";
    EXPECT_STREQ(soldier->declared_id, "core:soldier");
    EXPECT_EQ(og::families::resolve_family_string_id(Order::Living,
                                                     "core:soldier"),
              FAMILY_SOLDIER)
        << "the id an overriding pack keeps is the id that still resolves";
}

// ---------------------------------------------------------------------------
// Presentation fields (glyph + radar + editor label)
// ---------------------------------------------------------------------------

// The committed core pack must carry an exact transcription of the UI
// switch tables, so the sweep that deletes them changes no pixel.
TEST(CommittedCorePack, carries_ui_presentation)
{
    ClasspackData data;
    load_committed_core_pack(data);
    if (::testing::Test::HasFatalFailure())
        return;

    // Every core family of every order declares the whole block: the sweep
    // agent may read the descriptor unconditionally.
    auto complete = [](const og::data::ClasspackPresentation& p) {
        return p.glyph && p.glyph_ascii && p.glyph_color && p.glyph_bold &&
               p.glyph_transparent && p.radar_color && p.radar_jitter;
    };
    for (const auto& e : data.living)
        EXPECT_TRUE(complete(e.presentation)) << e.id;
    for (const auto& e : data.weapons)
        EXPECT_TRUE(complete(e.presentation)) << e.id;
    for (const auto& e : data.effects)
        EXPECT_TRUE(complete(e.presentation)) << e.id;
    for (const auto& e : data.treasures)
        EXPECT_TRUE(complete(e.presentation)) << e.id;
    for (const auto& e : data.generators) {
        EXPECT_TRUE(complete(e.presentation)) << e.id;
        EXPECT_TRUE(e.editor_label.has_value()) << e.id;
    }

    // Spot pins against the legacy switch bodies.
    EXPECT_EQ(data.living[FAMILY_SOLDIER].presentation.glyph.value_or(""),
              "S");
    EXPECT_EQ(data.living[FAMILY_TOWER1].presentation.glyph.value_or(""), "Y");
    EXPECT_EQ(data.weapons[FAMILY_TREE].presentation.glyph.value_or(""),
              "\xe2\x99\xa3");
    EXPECT_EQ(data.weapons[FAMILY_TREE].presentation.glyph_ascii.value_or(""),
              "&");
    EXPECT_EQ(data.weapons[FAMILY_TREE].presentation.glyph_color.value_or(""),
              "green");
    EXPECT_EQ(data.treasures[FAMILY_STAIN]
                  .presentation.glyph_transparent.value_or(false),
              true);
    EXPECT_EQ(data.treasures[FAMILY_GOLD_BAR].presentation.radar_color.value_or(0),
              88);
    EXPECT_EQ(
        data.treasures[FAMILY_GOLD_BAR].presentation.radar_jitter.value_or(0),
        5);
    EXPECT_EQ(
        data.treasures[FAMILY_SILVER_BAR].presentation.radar_color.value_or(0),
        23);
    EXPECT_EQ(
        data.treasures[FAMILY_DRUMSTICK].presentation.radar_color.value_or(0),
        136);
    EXPECT_EQ(
        data.treasures[FAMILY_DRUMSTICK].presentation.radar_jitter.value_or(0),
        2);
    EXPECT_EQ(data.treasures[FAMILY_EXIT].presentation.radar_color.value_or(0),
              120);
    EXPECT_EQ(data.treasures[FAMILY_EXIT].presentation.radar_jitter.value_or(0),
              7);
    // SPEED_POTION is deliberately absent from the radar potion case list.
    EXPECT_EQ(
        data.treasures[FAMILY_SPEED_POTION].presentation.radar_color.value_or(0),
        og::kRadarColorNone);
    EXPECT_EQ(data.generators[FAMILY_TOWER].editor_label.value_or(""),
              "MAGE TOWER");
    EXPECT_EQ(data.generators[FAMILY_BONES].editor_label.value_or(""),
              "BONEPILE");
}

TEST(ClasspackInstall, presentation_lands_on_every_order)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    {
        og::data::ClasspackLivingEntry e;
        e.id = "mod:wisp";
        e.wire_id = "auto";
        e.presentation.glyph = "\xe2\x86\xaf";  // U+21AF
        e.presentation.glyph_ascii = "/";
        e.presentation.glyph_color = "team";
        e.presentation.glyph_bold = true;
        e.presentation.radar_color = og::kRadarColorTeam;
        e.presentation.radar_jitter = 7;
        data.living.push_back(std::move(e));
    }
    {
        og::data::ClasspackGeneratorEntry g;
        g.id = "mod:hut";
        g.wire_id = "auto";
        g.editor_label = "HUT";
        g.presentation.glyph = "H";
        g.presentation.glyph_transparent = true;
        data.generators.push_back(std::move(g));
    }
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 2);

    const FamilyDescriptor* living = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(living, nullptr);
    EXPECT_EQ(living->glyph.codepoint, U'↯');
    EXPECT_EQ(living->glyph.ascii, '/');
    EXPECT_EQ(living->glyph.color, og::GlyphColor::Team);
    EXPECT_TRUE(living->glyph.bold);
    EXPECT_FALSE(living->glyph.transparent) << "undeclared keeps the default";
    EXPECT_EQ(living->radar.color, og::kRadarColorTeam);
    EXPECT_EQ(living->radar.jitter, 7);

    const GeneratorFamilyDescriptor* gen =
        get_generator_family_descriptor(4);  // 4 core generators, auto = 21
    (void)gen;
    const GeneratorFamilyDescriptor* installed =
        get_generator_family_descriptor(21);
    ASSERT_NE(installed, nullptr);
    EXPECT_STREQ(installed->editor_label, "HUT");
    EXPECT_EQ(installed->glyph.codepoint, U'H');
    EXPECT_TRUE(installed->glyph.transparent);
    EXPECT_EQ(installed->glyph.color, og::GlyphColor::Default)
        << "an undeclared colour keeps the generator default";
}

// A mod family that declares no presentation renders exactly like an
// unknown family always did: the order's legacy `default:` branch.
TEST(ClasspackInstall, undeclared_presentation_is_the_legacy_default)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id = "mod:blob";
    e.wire_id = "auto";
    data.living.push_back(std::move(e));
    og::data::ClasspackWeaponEntry w;
    w.id = "mod:shard";
    w.wire_id = "auto";
    data.weapons.push_back(std::move(w));
    og::data::ClasspackTreasureEntry t;
    t.id = "mod:coin";
    t.wire_id = "auto";
    data.treasures.push_back(std::move(t));
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 3);

    EXPECT_EQ(get_family_descriptor(NUM_FAMILIES)->glyph.codepoint, U'?');
    EXPECT_EQ(get_weapon_family_descriptor(kFirstAutoWeaponId)->glyph.codepoint, U'*');
    EXPECT_EQ(get_weapon_family_descriptor(kFirstAutoWeaponId)->glyph.color,
              og::GlyphColor::White);
    EXPECT_EQ(get_treasure_family_descriptor(21)->glyph.codepoint, U'$');
    EXPECT_EQ(get_treasure_family_descriptor(21)->glyph.color,
              og::GlyphColor::Yellow);
    EXPECT_EQ(get_treasure_family_descriptor(21)->radar.color,
              og::kRadarColorNone);
}

// A malformed cosmetic value warns and keeps the current setting — it must
// never sink the pack (behaviour data is what a pack really ships).
TEST(ClasspackInstall, malformed_presentation_keeps_the_current_value)
{
    ModSlotGuard guard;

    og::data::ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id = "mod:garbled";
    e.wire_id = "auto";
    e.presentation.glyph = "ab";           // two characters
    e.presentation.glyph_ascii = "";       // zero bytes
    e.presentation.glyph_color = "puce";   // not in the vocabulary
    e.presentation.radar_jitter = -3;      // negative span
    data.living.push_back(std::move(e));
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* d = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->glyph.codepoint, U'?');
    EXPECT_EQ(d->glyph.ascii, '?');
    EXPECT_EQ(d->glyph.color, og::GlyphColor::Default);
    EXPECT_EQ(d->radar.jitter, 0);
}

// ---------------------------------------------------------------------------
// anims: pack-defined animation tables
// ---------------------------------------------------------------------------

// The headline Feature-2 case: a pack-defined set survives parse → install
// → descriptor, with the row pointers, the -1 sentinels and — critically —
// the explicit row count that bounds walker::ani_count.
TEST(ClasspackInstall, pack_animation_set_reaches_the_descriptor)
{
    ModSlotGuard guard;

    ClasspackData data;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.anims('wisp_walk', { rows = 16,\n"
        "                        frames = { {0, 1, 2}, false } })\n"
        "og.family('living', { id = 'mod:wisp', wire_id = 'auto',\n"
        "                      animation = 'wisp_walk',\n"
        "                      sprite = 'packs/mod/sprites/wisp.png' })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* d = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(d, nullptr);
    ASSERT_NE(d->anim_table, nullptr);
    EXPECT_EQ(d->anim_row_count, 16)
        << "the row count must be explicit: gloader's anim_table_count() "
           "registry lookup answers 0 for a pack table, and ani_count == 0 "
           "disables the animate() bounds checks";

    // Row 0 is the declared frame list plus the -1 end sentinel; row 1 is
    // the explicit null row; the remaining rows repeat cyclically.
    ASSERT_NE(d->anim_table[0], nullptr);
    EXPECT_EQ(d->anim_table[0][0], 0);
    EXPECT_EQ(d->anim_table[0][1], 1);
    EXPECT_EQ(d->anim_table[0][2], 2);
    EXPECT_EQ(d->anim_table[0][3], -1);
    EXPECT_EQ(d->anim_table[1], nullptr);
    EXPECT_EQ(d->anim_table[2], d->anim_table[0]);
    EXPECT_EQ(d->anim_table[15], d->anim_table[1]);

    // The pack-relative sprite path is passed through untouched:
    // read_pixie_file tries "pix/<name>" first and then the raw name.
    ASSERT_NE(d->pix_filename, nullptr);
    EXPECT_STREQ(d->pix_filename, "packs/mod/sprites/wisp.png");
}

// Built-in animation names stay reserved and keep working; naming one
// clears any pack table the slot was carrying.
TEST(ClasspackInstall, builtin_animation_names_still_win)
{
    ModSlotGuard guard;

    ClasspackData first;
    declare_or_die(
        "og.anims('custom', { frames = { {0} } })\n"
        "og.family('living', { id = 'mod:shifter', wire_id = 'auto',\n"
        "                      animation = 'custom' })\n",
        first);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(first)), 1);
    ASSERT_NE(get_family_descriptor(NUM_FAMILIES)->anim_table, nullptr);

    ClasspackData second;
    declare_or_die(
        "og.family('living', { id = 'mod:shifter', wire_id = 21,\n"
        "                      animation = 'skeleton' })\n",
        second);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(second)), 1);

    const FamilyDescriptor* d = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->animation_type, FamilyAnimationType::FAMILY_ANIM_SKELETON);
    EXPECT_EQ(d->anim_table, nullptr)
        << "a built-in name returns the family to the gloader table";
    EXPECT_EQ(d->anim_row_count, 0);
}

// A set the installer rejects leaves the family's animation alone rather
// than planting a table with a bogus row count.
TEST(ClasspackInstall, rejected_animation_sets_leave_the_family_alone)
{
    ModSlotGuard guard;

    ClasspackData data;
    declare_or_die(
        // rows < the declared row count
        "og.anims('too_short', { rows = 1, frames = { {0}, {1} } })\n"
        // a frame index outside 0..127
        "og.anims('bad_frame', { frames = { {999} } })\n"
        "og.anims('empty_row',  { frames = { {} } })\n"
        "og.family('living', { id = 'mod:a', wire_id = 21,\n"
        "                      animation = 'too_short' })\n"
        "og.family('living', { id = 'mod:b', wire_id = 22,\n"
        "                      animation = 'bad_frame' })\n"
        "og.family('living', { id = 'mod:c', wire_id = 23,\n"
        "                      animation = 'empty_row' })\n"
        "og.family('living', { id = 'mod:d', wire_id = 24,\n"
        "                      animation = 'nope' })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 4);

    for (int id = 21; id <= 24; id++) {
        const FamilyDescriptor* d = get_family_descriptor(id);
        ASSERT_NE(d, nullptr) << id;
        EXPECT_EQ(d->anim_table, nullptr) << id;
        EXPECT_EQ(d->anim_row_count, 0) << id;
    }
}

// The remaining set-level rejections: no frames at all, a row count past
// the cap, an over-long row, and a duplicate set name (first wins).
TEST(ClasspackInstall, animation_set_bounds_are_enforced)
{
    ModSlotGuard guard;

    std::string lua =
        "og.anims('no_frames', { rows = 4, frames = {} })\n"
        "og.anims('too_many_rows', { rows = 257, frames = { {0} } })\n"
        "og.anims('long_row', { frames = { {";
    for (int i = 0; i < 256; i++)
        lua += (i > 0 ? ", 1" : "1");
    lua +=
        "} } })\n"
        "og.anims('twice', { frames = { {1} } })\n"
        "og.anims('twice', { frames = { {2} } })\n"
        "og.family('living', { id = 'mod:a', wire_id = 21,\n"
        "                      animation = 'no_frames' })\n"
        "og.family('living', { id = 'mod:b', wire_id = 22,\n"
        "                      animation = 'too_many_rows' })\n"
        "og.family('living', { id = 'mod:c', wire_id = 23,\n"
        "                      animation = 'long_row' })\n"
        "og.family('living', { id = 'mod:d', wire_id = 24,\n"
        "                      animation = 'twice' })\n";
    ClasspackData data;
    declare_or_die(lua, data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 4);

    for (int id = 21; id <= 23; id++) {
        const FamilyDescriptor* d = get_family_descriptor(id);
        ASSERT_NE(d, nullptr) << id;
        EXPECT_EQ(d->anim_table, nullptr) << id;
    }
    // The duplicate name keeps the FIRST definition.
    const FamilyDescriptor* dup = get_family_descriptor(24);
    ASSERT_NE(dup, nullptr);
    ASSERT_NE(dup->anim_table, nullptr);
    EXPECT_EQ(dup->anim_table[0][0], 1);
    EXPECT_EQ(dup->anim_row_count, 1);
}

// A non-living family naming a set that does not exist keeps its table.
TEST(ClasspackInstall, unknown_animation_name_on_a_weapon_keeps_the_table)
{
    ModSlotGuard guard;

    ClasspackData data;
    declare_or_die(
        "og.family('weapon', { id = 'mod:shard', wire_id = 'auto',\n"
        "                      animation = 'nope' })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
    ASSERT_NE(get_weapon_family_descriptor(kFirstAutoWeaponId), nullptr);
    EXPECT_EQ(get_weapon_family_descriptor(kFirstAutoWeaponId)->anim_table, nullptr);
    EXPECT_EQ(get_weapon_family_descriptor(kFirstAutoWeaponId)->anim_row_count, 0);
}

// Every non-living order can carry a pack table too, and the row count
// travels with it.
TEST(ClasspackInstall, pack_animation_sets_reach_the_other_orders)
{
    ModSlotGuard guard;

    ClasspackData data;
    declare_or_die(
        "og.anims('spin', { rows = 24, frames = { {3, 4} } })\n"
        "og.family('weapon', { id = 'mod:shard', wire_id = 'auto',\n"
        "                      animation = 'spin',\n"
        "                      sprite = 'packs/mod/sprites/shard.png' })\n"
        "og.family('effect', { id = 'mod:spark', wire_id = 'auto',\n"
        "                      animation = 'spin' })\n"
        "og.family('treasure', { id = 'mod:relic', wire_id = 'auto',\n"
        "                        animation = 'spin' })\n"
        "og.family('generator', { id = 'mod:hut', wire_id = 'auto',\n"
        "                         animation = 'spin' })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 4);

    const WeaponFamilyDescriptor* w =
        get_weapon_family_descriptor(kFirstAutoWeaponId);
    ASSERT_NE(w, nullptr);
    ASSERT_NE(w->anim_table, nullptr);
    EXPECT_EQ(w->anim_row_count, 24);
    EXPECT_EQ(w->anim_table[0][0], 3);
    EXPECT_EQ(w->anim_table[0][2], -1);
    EXPECT_STREQ(w->pix_filename, "packs/mod/sprites/shard.png");

    ASSERT_NE(get_effect_family_descriptor(21), nullptr);
    EXPECT_EQ(get_effect_family_descriptor(21)->anim_row_count, 24);
    ASSERT_NE(get_treasure_family_descriptor(21), nullptr);
    EXPECT_EQ(get_treasure_family_descriptor(21)->anim_row_count, 24);
    ASSERT_NE(get_generator_family_descriptor(21), nullptr);
    EXPECT_EQ(get_generator_family_descriptor(21)->anim_row_count, 24);
    // All four share the one materialized table.
    EXPECT_EQ(get_effect_family_descriptor(21)->anim_table, w->anim_table);
}

// Animation sets are pack-local: pack B cannot name pack A's set.
TEST(ClasspackInstall, animation_sets_do_not_leak_between_packs)
{
    ModSlotGuard guard;

    ClasspackData a;
    declare_or_die("og.anims('shared', { frames = { {0} } })\n", a, "packa");
    ASSERT_EQ(og::resources::install_classpack_data(std::move(a)), 0);

    ClasspackData b;
    declare_or_die(
        "og.family('living', { id = 'modb:thief', wire_id = 'auto',\n"
        "                      animation = 'shared' })\n",
        b, "packb");
    ASSERT_EQ(og::resources::install_classpack_data(std::move(b)), 1);

    const FamilyDescriptor* d = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->anim_table, nullptr);
    EXPECT_EQ(d->anim_row_count, 0);
}

// ---------------------------------------------------------------------------
// UTF-8 helpers behind the `glyph:` scalar
// ---------------------------------------------------------------------------

TEST(FamilyPresentation, glyph_utf8_round_trips)
{
    for (const char32_t cp : {U'S', U'$', U' ', U'é', U'♣', U'↯',
                              U'✺', U'◍', U'\U0001F600'}) {
        const std::string encoded = og::glyph_to_utf8(cp);
        ASSERT_FALSE(encoded.empty()) << static_cast<std::uint32_t>(cp);
        char32_t back = U'\0';
        ASSERT_TRUE(og::glyph_from_utf8(encoded, back))
            << static_cast<std::uint32_t>(cp);
        EXPECT_EQ(back, cp);
    }

    char32_t out = U'\0';
    EXPECT_FALSE(og::glyph_from_utf8("", out));
    EXPECT_FALSE(og::glyph_from_utf8("ab", out)) << "two characters";
    EXPECT_FALSE(og::glyph_from_utf8("\xC0\x80", out)) << "overlong NUL";
    EXPECT_FALSE(og::glyph_from_utf8("\xE2\x99", out)) << "truncated";
    EXPECT_FALSE(og::glyph_from_utf8("\x80", out)) << "lone continuation";
    EXPECT_FALSE(og::glyph_from_utf8("\xED\xA0\x80", out)) << "surrogate";
    EXPECT_TRUE(og::glyph_to_utf8(static_cast<char32_t>(0x110000u)).empty());

    // The colour vocabulary round-trips both ways.
    for (std::size_t i = 0; i < og::kGlyphColorNames.size(); i++) {
        og::GlyphColor c{};
        ASSERT_TRUE(og::glyph_color_from_name(og::kGlyphColorNames[i], c));
        EXPECT_EQ(static_cast<std::size_t>(c), i);
        EXPECT_STREQ(og::glyph_color_name(c), og::kGlyphColorNames[i]);
    }
    og::GlyphColor unknown{};
    EXPECT_FALSE(og::glyph_color_from_name("puce", unknown));
}

// is_valid_utf8 walks a whole string through glyph_from_utf8, so every scalar
// rule above applies at every position -- and a Latin-1 byte, the shape of a
// folder name libyaml refuses to save, fails the string.
TEST(FamilyPresentation, is_valid_utf8_accepts_only_well_formed_runs)
{
    EXPECT_TRUE(og::is_valid_utf8("")) << "the empty run is well-formed";
    EXPECT_TRUE(og::is_valid_utf8("cafe")) << "plain ASCII";
    EXPECT_TRUE(og::is_valid_utf8("caf\xC3\xA9")) << "UTF-8 e-acute";
    EXPECT_TRUE(og::is_valid_utf8("\xE2\x99\xA3 \xF0\x9F\x98\x80!"))
        << "three- and four-byte scalars mixed with ASCII";

    EXPECT_FALSE(og::is_valid_utf8("caf\xE9")) << "Latin-1 e-acute at the end";
    EXPECT_FALSE(og::is_valid_utf8("\xE9t\xE9")) << "Latin-1 in the middle";
    EXPECT_FALSE(og::is_valid_utf8("ab\x80")) << "lone continuation";
    EXPECT_FALSE(og::is_valid_utf8("a\xC0\x80" "b")) << "overlong NUL";
    EXPECT_FALSE(og::is_valid_utf8("\xED\xA0\x80")) << "surrogate";
    EXPECT_FALSE(og::is_valid_utf8("x\xE2\x99")) << "truncated tail";
    EXPECT_FALSE(og::is_valid_utf8("\xF4\x90\x80\x80")) << "above U+10FFFF";
}

// ---------------------------------------------------------------------------
// tuning: maps (read by scripts via og.tuning)
// ---------------------------------------------------------------------------

namespace {

using og::data::ClasspackTuningValue;

// The tuning store is process-global (like the registries); every test
// that touches it restores emptiness on both sides of itself.
// A tuning test wants the store empty to start with, but the store is
// process-global and packs/core fills it for the CORE families -- clearing
// it and walking away costs every later test in the process its core
// tuning. Save what is there, clear, and put it back.
class TuningStoreGuard {
public:
    TuningStoreGuard() : saved_(grab()) { og::script::clear_all_family_tuning(); }

    ~TuningStoreGuard()
    {
        og::script::clear_all_family_tuning();
        for (const auto& entry : saved_)
            og::script::set_family_tuning(entry.first.first, entry.first.second,
                                          entry.second);
    }

    TuningStoreGuard(const TuningStoreGuard&) = delete;
    TuningStoreGuard& operator=(const TuningStoreGuard&) = delete;

private:
    using Key = std::pair<Order, int>;

    static std::vector<std::pair<Key, og::script::TuningMap>> grab()
    {
        std::vector<std::pair<Key, og::script::TuningMap>> out;
        for (const Order order : {Order::Living, Order::Weapon, Order::FX,
                                  Order::Treasure, Order::Generator})
            for (int id = 0; id < NUM_FAMILY_SLOTS; id++)
                if (const og::script::TuningMap* map =
                        og::script::family_tuning(order, id))
                    out.emplace_back(Key{order, id}, *map);
        return out;
    }

    std::vector<std::pair<Key, og::script::TuningMap>> saved_;
};

}  // namespace

// ---------------------------------------------------------------------------
// tuning install — declared data lands in the gameplay-side store
// ---------------------------------------------------------------------------

// install_classpack_data carries each entry's tuning into
// og::script::set_family_tuning under the entry's (order, wire id), with
// every value kind converted; an entry that declares nothing installs
// nothing.
TEST(ClasspackInstall, tuning_reaches_the_gameplay_store)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;

    ClasspackData data;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.family('living', { id = 'mod:tuned', wire_id = 'auto',\n"
        "                      name = 'TUNED',\n"
        "                      tuning = { stun = 7, scale = 1.5,\n"
        "                                 brave = true, tag = 'knife' } })\n"
        "og.family('living', { id = 'mod:plain', wire_id = 'auto',\n"
        "                      name = 'PLAIN' })\n"
        "og.family('weapon', { id = 'mod:zap', wire_id = 'auto',\n"
        "                      name = 'ZAP', tuning = { speed = 9 } })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 3);

    const int tuned_id =
        og::families::resolve_family_string_id(Order::Living, "mod:tuned");
    const int plain_id =
        og::families::resolve_family_string_id(Order::Living, "mod:plain");
    const int zap_id =
        og::families::resolve_family_string_id(Order::Weapon, "mod:zap");
    ASSERT_GE(tuned_id, 0);
    ASSERT_GE(plain_id, 0);
    ASSERT_GE(zap_id, 0);

    // Key order: sorted, not as typed — a Lua table has no source order,
    // so the harvest imposes one (brave, scale, stun, tag).
    const og::script::TuningMap* tuned =
        og::script::family_tuning(Order::Living, tuned_id);
    ASSERT_NE(tuned, nullptr);
    ASSERT_EQ(tuned->size(), 4u);
    EXPECT_EQ((*tuned)[0].key, "brave");
    ASSERT_EQ((*tuned)[0].value.kind,
              og::script::TuningValue::Kind::Boolean);
    EXPECT_TRUE((*tuned)[0].value.boolean);
    EXPECT_EQ((*tuned)[1].key, "scale");
    ASSERT_EQ((*tuned)[1].value.kind, og::script::TuningValue::Kind::Number);
    EXPECT_EQ((*tuned)[1].value.number, 1.5);
    EXPECT_EQ((*tuned)[2].key, "stun");
    ASSERT_EQ((*tuned)[2].value.kind,
              og::script::TuningValue::Kind::Integer);
    EXPECT_EQ((*tuned)[2].value.integer, 7);
    EXPECT_EQ((*tuned)[3].key, "tag");
    ASSERT_EQ((*tuned)[3].value.kind, og::script::TuningValue::Kind::String);
    EXPECT_EQ((*tuned)[3].value.string, "knife");

    EXPECT_EQ(og::script::family_tuning(Order::Living, plain_id), nullptr)
        << "an entry without tuning installs nothing";

    const og::script::TuningMap* zap =
        og::script::family_tuning(Order::Weapon, zap_id);
    ASSERT_NE(zap, nullptr);
    ASSERT_EQ(zap->size(), 1u);
    EXPECT_EQ((*zap)[0].key, "speed");
    EXPECT_EQ((*zap)[0].value.integer, 9);
}

// Tuning belongs to whoever occupies the slot NOW: a reinstall of the same
// wire id without tuning erases the previous occupant's map (the
// set_family_tuning empty-map contract the installer relies on between
// full clear_all passes).
TEST(ClasspackInstall, reinstalling_a_slot_without_tuning_clears_it)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;

    ClasspackData first;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.family('living', { id = 'mod:v1', wire_id = 255,\n"
        "                      name = 'V1', tuning = { cap = 420 } })\n",
        first);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(first)), 1);
    ASSERT_NE(og::script::family_tuning(Order::Living, 255), nullptr);

    ClasspackData second;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.family('living', { id = 'mod:v2', wire_id = 255,\n"
        "                      name = 'V2' })\n",
        second);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(second)), 1);
    EXPECT_EQ(og::script::family_tuning(Order::Living, 255), nullptr)
        << "the replacing entry declared no tuning, so the slot is bare";
}

namespace {

// Wires a world's entity services to one loader, the way the platform layer
// wires the real ones, and lays a 32x32 grass grid to stand on.
void wire_world_to(loader& ldr, GameWorld& world)
{
    loader* const l = &ldr;
    world.entity_factory = [l](Order order, std::int32_t family) {
        return l->create_walker_owned(order, family);
    };
    world.entity_configurator =
        [l](walker& entity, Order order,
            std::int32_t family) -> const PixieData* {
        l->set_walker(&entity, order, family);
        return l->graphics_for(entity.query_order(), entity.family());
    };
    world.entity_derived_stats = [l](walker* entity, Order order,
                                     std::int32_t family) {
        if (entity != nullptr)
            l->set_derived_stats(entity, order, family);
    };
    world.resize_grid(32, 32);
    std::fill_n(world.grid.data.get(),
                static_cast<std::size_t>(world.grid.w) * world.grid.h,
                static_cast<std::uint8_t>(PIX_GRASS1));
}

} // namespace

// #443: a pack may pin a living family at any wire_id in 0..255, and an id
// from 128 up is its own family everywhere the simulation keeps it. The
// walker kept its family in a signed char, so on x86 an id of 200 read back
// as -56: the walker found no family descriptor, a tent or a summon of that
// family made a family 0 body, a corpse remembered family 0, and a mirror
// clamped the byte to family 0. Here the id is followed end to end: the
// loader's walker, a world's spawn, a tent's spawn, a summon, a corpse and
// a keyframe applied on a second world.
// RED with the loader's narrowing planted back (128..255 stand as family 0).
TEST(ClasspackInstall, a_living_family_at_wire_id_200_spawns_as_itself)
{
    ModSlotGuard guard;
    constexpr int kHigh = 200;
    og::data::ClasspackData data;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.family('living', { id = 'mod:high', wire_id = 200, name = 'HIGH',\n"
        "                      sprite = 'orc.png',\n"
        "                      combat = { hp = 140, melee_damage = 23,\n"
        "                                 stepsize = 3, fire_delay = 7,\n"
        "                                 fire_mp_cost = 2 } })\n",
        data);
    ASSERT_EQ(1, og::resources::install_classpack_data(std::move(data)));
    const FamilyDescriptor* high = get_family_descriptor(kHigh);
    ASSERT_NE(nullptr, high);
    ASSERT_STREQ("HIGH", high->name);

    // Built after the install, so reload_graphics fills slot 200.
    loader ldr{EntityFactory{}};
    const std::unique_ptr<walker> w = ldr.create_walker_owned(Order::Living, kHigh);
    ASSERT_NE(nullptr, w);
    EXPECT_EQ(kHigh, static_cast<int>(w->family()));
    EXPECT_EQ(high, get_family_descriptor(w->family()))
        << "the walker finds its own family";
    EXPECT_EQ(140.0f, w->stats()->max_hitpoints()) << "read from slot 200's row";
    const PixieData* own_art = ldr.graphics_for(Order::Living, kHigh);
    ASSERT_NE(nullptr, own_art) << "slot 200 carries the declared sprite";
    EXPECT_EQ(own_art, ldr.graphics_for(w->query_order(), w->family()))
        << "the walker draws with its own art";
    EXPECT_NE(ldr.graphics_for(Order::Living, FAMILY_SOLDIER), own_art)
        << "not family 0's";

    og::sim::WorldSnapshot keyframe;
    std::uint32_t body_id = 0;
    {
        TestGameWorld tw;
        GameWorld& world = tw.world();
        wire_world_to(ldr, world);

        walker* body = world.add_ob(Order::Living, kHigh);
        ASSERT_NE(nullptr, body);
        EXPECT_EQ(kHigh, static_cast<int>(body->family())) << "a world's spawn";
        body->setxy(64, 64);
        body_id = body->entity_id();

        // A tent of that family (walker::create_weapon's generator spawn).
        walker* tent = world.add_ob(Order::Generator, FAMILY_TENT);
        ASSERT_NE(nullptr, tent);
        tent->set_team_num(1);
        tent->setxy(320, 360);
        tent->stats()->set_level(1);
        tent->set_default_weapon(static_cast<unsigned short>(kHigh));
        walker* spawn = tent->fire();
        ASSERT_NE(nullptr, spawn);
        EXPECT_EQ(kHigh, static_cast<int>(spawn->family())) << "a tent's spawn";
        EXPECT_EQ(high, get_family_descriptor(spawn->family()));

        // A summon of that family (living::do_summon).
        walker* caster = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, caster);
        caster->setxy(160, 64);
        walker* summon = caster->do_summon(static_cast<std::uint8_t>(kHigh), 50);
        ASSERT_NE(nullptr, summon);
        EXPECT_EQ(kHigh, static_cast<int>(summon->family())) << "a summon";
        EXPECT_EQ(caster, summon->owner());

        // A corpse that remembers it.
        walker* stain = world.add_fx_ob(Order::Treasure, FAMILY_STAIN);
        ASSERT_NE(nullptr, stain);
        stain->stats()->set_old_family(static_cast<std::uint8_t>(kHigh));
        EXPECT_EQ(kHigh, static_cast<int>(stain->stats()->old_family()))
            << "a corpse";

        keyframe = og::sim::capture_keyframe_snapshot(world);
    }
    const og::sim::EntitySnapshot* captured = nullptr;
    for (const og::sim::EntitySnapshot& e : keyframe.oblist)
        if (e.entity_id == body_id)
            captured = &e;
    ASSERT_NE(nullptr, captured);
    EXPECT_EQ(kHigh, static_cast<int>(captured->family)) << "the snapshot";

    TestGameWorld mirror_tw;
    GameWorld& mirror = mirror_tw.world();
    wire_world_to(ldr, mirror);
    ASSERT_TRUE(og::sim::apply_snapshot(mirror, keyframe));
    walker* const mirrored = mirror.find_by_id(body_id);
    ASSERT_NE(nullptr, mirrored);
    EXPECT_EQ(kHigh, static_cast<int>(mirrored->family())) << "a mirror";
    EXPECT_EQ(high, get_family_descriptor(mirrored->family()));
    EXPECT_EQ(og::sim::compute_snapshot_hash(keyframe),
              og::sim::compute_snapshot_hash(
                  og::sim::peek_keyframe_snapshot(mirror)))
        << "the mirror's own capture agrees with the authority's";
}

// #500: a company character (the hero's own record, guy::family) of a pack
// class from 128 up keeps its class, so the one spawn path every client uses
// (spawn_team_from_save) builds and draws it as that class. The record kept a
// signed byte until #500, so a hero of class 200 read back as -56 from the
// moment it was made: it stood as the loader's soldier stand-in with the
// soldier's art and step, and was worth nothing to the company.
TEST(ClasspackInstall, a_company_hero_of_class_200_is_built_and_drawn_as_itself)
{
    ModSlotGuard guard;
    constexpr int kHigh = 200;
    og::data::ClasspackData data;
    declare_or_die(
        "og.pack{ id = 'mod' }\n"
        "og.family('living', { id = 'mod:high', wire_id = 200, name = 'HIGH',\n"
        "                      sprite = 'orc.png',\n"
        "                      costs = { hire = 250 },\n"
        "                      combat = { hp = 140, melee_damage = 23,\n"
        "                                 stepsize = 3, fire_delay = 7,\n"
        "                                 fire_mp_cost = 2 } })\n",
        data);
    ASSERT_EQ(1, og::resources::install_classpack_data(std::move(data)));
    ASSERT_NE(nullptr, get_family_descriptor(kHigh));

    guy hero(kHigh);
    hero.name = "Highborn";
    hero.teamnum = 0;
    EXPECT_EQ(kHigh, static_cast<int>(hero.family)) << "the record keeps its class";
    EXPECT_EQ(250, hero.query_heart_value())
        << "a hero at its class's base stats is worth its hire price";

    // Built after the install, so reload_graphics fills slot 200.
    loader ldr{EntityFactory{}};
    TestGameWorld tw;
    GameWorld& world = tw.world();
    wire_world_to(ldr, world);
    // A team-0 start marker, so the spawn stands on it instead of teleporting.
    walker* const marker = world.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
    ASSERT_NE(nullptr, marker);
    marker->set_team_num(0);
    marker->setxy(64, 64);

    SaveData save;
    save.team_list[0] = std::make_unique<guy>(hero);
    save.team_size = 1;
    og::server::spawn_team_from_save(world, save);

    walker* built = nullptr;
    for (const auto& entry : world.oblist)
        if (entry != nullptr && entry->myguy != nullptr)
            built = entry.get();
    ASSERT_NE(nullptr, built);
    EXPECT_EQ(kHigh, static_cast<int>(built->family()))
        << "built as its class, not the soldier stand-in";
    EXPECT_EQ(kHigh, static_cast<int>(built->myguy->family));
    const PixieData* const own_art = ldr.graphics_for(Order::Living, kHigh);
    ASSERT_NE(nullptr, own_art);
    EXPECT_EQ(own_art, ldr.graphics_for(built->query_order(), built->family()))
        << "drawn with its class's art";
    EXPECT_NE(ldr.graphics_for(Order::Living, FAMILY_SOLDIER),
              ldr.graphics_for(built->query_order(), built->family()))
        << "not the soldier's";
    EXPECT_FLOAT_EQ(3.0f + hero.get_speed_bonus(), built->stepsize())
        << "its own row's step (3) plus dexterity/54; the soldier's row is 4";
}

// ---------------------------------------------------------------------------
// lib/ end to end — the REAL enumeration path (packs.cpp), mount to unmount
// ---------------------------------------------------------------------------

namespace {

// The three Lua sources this fixture writes to disk. Their exact bytes are
// declared in scripts/coverage/runtime_only_lua.txt (the engine compiles
// them under packs/-prefixed chunk names, so an armed coverage run must
// recognize the digests) — CHANGING A BYTE HERE MEANS UPDATING THAT LEDGER.
constexpr const char* kLibAaa = "return { tag = 'aaa' }\n";
constexpr const char* kLibHelper = "return { bonus = 5 }\n";
constexpr const char* kLibProbeScript =
    "local aaa = og.use('aaa')\n"
    "local helper = og.use('helper')\n"
    "og.log('libpack', aaa.tag, helper.bonus)\n";

std::filesystem::path make_scratch_lib_pack()
{
    std::string templ =
        (std::filesystem::temp_directory_path() / "og_libpack_XXXXXX")
            .string();
    char* made = ::mkdtemp(templ.data());
    if (made == nullptr)
        return {};
    const std::filesystem::path root(made);
    std::error_code ec;
    std::filesystem::create_directories(root / "lib", ec);
    std::filesystem::create_directories(root / "scripts", ec);
    if (ec)
        return {};
    const auto put = [&](const std::filesystem::path& p,
                         const std::string& bytes) {
        std::ofstream out(p, std::ios::binary);
        out << bytes;
    };
    put(root / "lib" / "aaa.lua", kLibAaa);
    put(root / "lib" / "helper.lua", kLibHelper);
    put(root / "lib" / "notes.txt", "not lua; must be ignored\n");
    put(root / "lib" / "empty.lua", "");  // unreadable/empty: warn + skip
    put(root / "scripts" / "probe.lua", kLibProbeScript);
    std::filesystem::create_directories(root / "families", ec);
    put(root / "families" / "tuned.lua",
        "og.pack{ id = 'org.test.libpack' }\n"
        "og.family('living', { id = 'libpack:tuned', wire_id = 'auto',\n"
        "                      name = 'TUNED', tuning = { cap = 11 } })\n");
    return root;
}

}  // namespace

// One mount drives the whole class-pack resources contract: lib/*.lua (and
// only *.lua with content) registers under deterministic packs/<id>/lib/
// chunk names, the pack's script og.use-binds the exports when the shared
// VM rebuilds, the declared tuning reaches the gameplay store, the MP
// transfer manifest carries the lib files (they are pack CONTENT — the
// same walk that ships scripts ships lib), and unmount+refresh removes all
// of it.
TEST(ClasspackLibE2e, mount_registers_loads_transfers_and_unmounts)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;

    const std::filesystem::path root = make_scratch_lib_pack();
    ASSERT_FALSE(root.empty()) << "scratch pack creation failed";
    ASSERT_TRUE(og::resources::mount(root.string().c_str(),
                                     "packs/org.test.libpack", 1));
    og::resources::refresh_pack_scripts();

    // Registration: exactly the two real modules, filename-lexicographic,
    // with the virtual-tree chunk names the loader will report.
    std::vector<const og::script::PackLibModule*> mine;
    for (const og::script::PackLibModule& m : og::script::pack_lib_modules())
    {
        if (m.pack_id == "org.test.libpack")
            mine.push_back(&m);
    }
    ASSERT_EQ(mine.size(), 2u)
        << "notes.txt and empty.lua must not have registered";
    EXPECT_EQ(mine[0]->name, "aaa");
    EXPECT_EQ(mine[0]->chunk_name, "packs/org.test.libpack/lib/aaa.lua");
    EXPECT_EQ(mine[1]->name, "helper");
    EXPECT_EQ(mine[1]->source, kLibHelper);

    // Load: the rebuilt shared VM ran the modules and the pack script.
    const std::vector<std::string>& log =
        og::script::active_world_scripts().host().log();
    bool saw_probe = false;
    for (const std::string& line : log)
        saw_probe = saw_probe || line == "libpack\taaa\t5";
    EXPECT_TRUE(saw_probe)
        << "probe.lua must have read both lib exports through og.use";

    // Tuning: the declaration's `tuning` map reached the gameplay store
    // through the same install pass.
    const int tuned_id = og::families::resolve_family_string_id(
        Order::Living, "libpack:tuned");
    ASSERT_GE(tuned_id, 0);
    const og::script::TuningMap* tuned =
        og::script::family_tuning(Order::Living, tuned_id);
    ASSERT_NE(tuned, nullptr);
    ASSERT_EQ(tuned->size(), 1u);
    EXPECT_EQ((*tuned)[0].key, "cap");
    EXPECT_EQ((*tuned)[0].value.integer, 11);

    // Transfer: the host-side manifest walk ships lib/ (and families/) as
    // ordinary pack content. Tuning rides INSIDE the declaration — it is
    // load-time pack data, never wire state.
    bool found_pack = false;
    for (const og::sim::HostedPack& hp :
         og::resources::build_transferable_packs())
    {
        if (hp.manifest.pack_id != "org.test.libpack")
            continue;
        found_pack = true;
        std::vector<std::string> paths;
        for (const auto& f : hp.manifest.files)
            paths.push_back(f.path);
        EXPECT_NE(paths.end(),
                  std::find(paths.begin(), paths.end(), "lib/aaa.lua"));
        EXPECT_NE(paths.end(),
                  std::find(paths.begin(), paths.end(), "lib/helper.lua"));
        EXPECT_NE(paths.end(),
                  std::find(paths.begin(), paths.end(), "scripts/probe.lua"));
        EXPECT_NE(paths.end(),
                  std::find(paths.begin(), paths.end(),
                            "families/tuned.lua"));
    }
    EXPECT_TRUE(found_pack)
        << "the mounted scratch pack must be transferable";

    // Unmount: modules, scripts and tuning all follow the mount out.
    ASSERT_TRUE(og::resources::unmount(root.string().c_str()));
    og::resources::refresh_pack_scripts();
    for (const og::script::PackLibModule& m : og::script::pack_lib_modules())
        EXPECT_NE(m.pack_id, "org.test.libpack");
    EXPECT_EQ(og::script::family_tuning(Order::Living, tuned_id), nullptr)
        << "an unmounted pack must leave no tuning behind";

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

// ---------------------------------------------------------------------------
// packs/<id>/families/ — many files, one pack
// ---------------------------------------------------------------------------

namespace {

// A scratch pack whose families/ holds two declaration files in sorted
// order, a non-Lua note and a subdirectory that must both be ignored.
// bb.lua re-declares aa.lua's slot with one field, proving the documented
// precedence: later files overwrite exactly the fields they declare.
std::filesystem::path make_scratch_split_pack(bool second_family,
                                              bool broken_family_file)
{
    std::string templ =
        (std::filesystem::temp_directory_path() / "og_split_XXXXXX")
            .string();
    char* made = ::mkdtemp(templ.data());
    if (made == nullptr)
        return {};
    const std::filesystem::path root(made);
    std::error_code ec;
    std::filesystem::create_directories(root / "families" / "nested", ec);
    if (ec)
        return {};
    const auto put = [&](const std::filesystem::path& p,
                         const std::string& bytes) {
        std::ofstream out(p, std::ios::binary);
        out << bytes;
    };
    put(root / "families" / "aa.lua",
        "og.pack{ id = 'org.test.splitpack' }\n"
        "og.family('living', { id = 'splitpack:alpha', wire_id = 30,\n"
        "                      name = 'ALPHA', costs = { hire = 111 },\n"
        "                      tuning = { split_key = 7 } })\n");
    if (second_family)
        put(root / "families" / "bb.lua",
            broken_family_file
                ? "og.family('living', { id = 'splitpack:alpha',\n"
                  "                      wire_id = 30, nmae = 'BETA' })\n"
                : "og.family('living', { id = 'splitpack:alpha',\n"
                  "                      wire_id = 30,\n"
                  "                      costs = { hire = 222 },\n"
                  "                      tuning = { split_key = 9 } })\n");
    put(root / "families" / "notes.txt", "not lua; must be ignored\n");
    return root;
}

class SplitPackMount {
public:
    explicit SplitPackMount(const std::filesystem::path& root) : root_(root)
    {
        mounted_ = og::resources::mount(root.string().c_str(),
                                        "packs/org.test.splitpack", 1);
        if (mounted_)
            og::resources::refresh_pack_scripts();
    }
    ~SplitPackMount()
    {
        if (mounted_) {
            (void)og::resources::unmount(root_.string().c_str());
            og::resources::refresh_pack_scripts();
        }
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
    }
    [[nodiscard]] bool ok() const { return mounted_; }

private:
    std::filesystem::path root_;
    bool mounted_ = false;
};

}  // namespace

// The two families/ files declare into one pack in sorted filename order,
// so bb.lua's sparse re-declaration of aa.lua's WIRE slot overwrites
// exactly the data field it declares (costs.hire) while undeclared fields
// (name) keep aa.lua's values — and the tuning map follows the
// install-always-replaces rule (bb.lua's map wins whole). notes.txt and the
// nested directory are skipped.
TEST(ClasspackSplitLayout, many_files_install_as_one_pack)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;
    const std::filesystem::path root = make_scratch_split_pack(
        /*second_family=*/true, /*broken_family_file=*/false);
    ASSERT_FALSE(root.empty());
    SplitPackMount mount(root);
    ASSERT_TRUE(mount.ok());

    const int alpha_id = og::families::resolve_family_string_id(
        Order::Living, "splitpack:alpha");
    ASSERT_GE(alpha_id, 0) << "families/*.lua entries must install";

    EXPECT_EQ(alpha_id, 30) << "wire_id pins the slot across both files";
    const FamilyDescriptor* alpha = get_family_descriptor(alpha_id);
    ASSERT_NE(alpha, nullptr);
    EXPECT_STREQ(alpha->name, "ALPHA") << "aa.lua's undeclared-in-bb "
                                          "fields must survive";
    EXPECT_EQ(alpha->hiring_cost, 222)
        << "bb.lua loads after aa.lua (sorted) and overwrites the one "
           "field it declares";

    const og::script::TuningMap* tuned =
        og::script::family_tuning(Order::Living, alpha_id);
    ASSERT_NE(tuned, nullptr) << "tuning from a families/ file must reach "
                                 "the gameplay store";
    ASSERT_EQ(tuned->size(), 1u);
    EXPECT_EQ((*tuned)[0].key, "split_key");
    EXPECT_EQ((*tuned)[0].value.integer, 9)
        << "an installed entry always installs its tuning map, so the "
           "later file's map replaces the earlier one whole";
}

// One file is a complete pack.
TEST(ClasspackSplitLayout, a_single_family_file_installs)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;
    const std::filesystem::path root = make_scratch_split_pack(
        /*second_family=*/false, /*broken_family_file=*/false);
    ASSERT_FALSE(root.empty());
    SplitPackMount mount(root);
    ASSERT_TRUE(mount.ok());

    const int alpha_id = og::families::resolve_family_string_id(
        Order::Living, "splitpack:alpha");
    ASSERT_GE(alpha_id, 0);
    EXPECT_EQ(get_family_descriptor(alpha_id)->hiring_cost, 111)
        << "nothing overwrote aa.lua";
}

// One unusable families/ file rejects the WHOLE pack — including the
// entries its well-formed neighbour declared. All or nothing: a pack that
// half-installed would be a game whose families depend on load order.
TEST(ClasspackSplitLayout, bad_family_file_rejects_the_whole_pack)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;
    const std::filesystem::path root = make_scratch_split_pack(
        /*second_family=*/true, /*broken_family_file=*/true);
    ASSERT_FALSE(root.empty());
    SplitPackMount mount(root);
    ASSERT_TRUE(mount.ok());

    EXPECT_LT(og::families::resolve_family_string_id(Order::Living,
                                                     "splitpack:alpha"),
              0);
    EXPECT_EQ(og::script::family_tuning(Order::Living, 30), nullptr)
        << "no tuning may leak from a rejected pack";
}

// ---------------------------------------------------------------------------
// Hostile data, straight into the installer
// ---------------------------------------------------------------------------
//
// install_classpack_data takes a ClasspackData from anywhere — a
// declaration, or C++ (tools/concept_mapgen builds one directly) — and the
// declaration itself arrives over the network from another player's machine
// (src/gameplay/pack_transfer.cpp). So these are shapes a peer can hand this
// process, asserted against the uniform contract: a bad entry is SKIPPED,
// never obeyed and never fatal, the rest of the pack installs, and nothing
// reads out of bounds or is left half-written.

// ---------------------------------------------------------------------------
// Install: asking for more than the registries have
// ---------------------------------------------------------------------------

// Wire ids are one byte, but the auto counter is not: it runs 21, 22, ...
// per order and simply walks off the end of the 256-slot registry. The
// install-slot lookup is the only thing standing between a pack that
// declares more families than the engine can hold and an out-of-bounds
// registry write, so exercise it on EVERY order — each has its own
// installer with its own copy of the guard.
TEST(ClasspackInstallErrors, an_oversized_pack_stops_at_every_registry_end)
{
    ModSlotGuard guard;

    constexpr int kFirstModId = 21;
    constexpr int kFits = NUM_FAMILY_SLOTS - kFirstModId;
    // Weapons start one higher (kFirstAutoWeaponId), so one fewer fits.
    constexpr int kWeaponFits = NUM_FAMILY_SLOTS - kFirstAutoWeaponId;
    constexpr int kOverflow = 8;

    ClasspackData data;
    data.pack = "mod";
    for (int i = 0; i < kFits + kOverflow; i++) {
        const std::string suffix = "_" + std::to_string(i);
        {
            og::data::ClasspackLivingEntry e;
            e.id = "mod:bulk_living" + suffix;
            e.costs = hire_only(1);
            data.living.push_back(std::move(e));
        }
        {
            og::data::ClasspackWeaponEntry e;
            e.id = "mod:bulk_weapon" + suffix;
            e.init_lifetime = 1;
            data.weapons.push_back(std::move(e));
        }
        {
            og::data::ClasspackEffectEntry e;
            e.id = "mod:bulk_effect" + suffix;
            e.loops_animation = true;
            data.effects.push_back(std::move(e));
        }
        {
            og::data::ClasspackTreasureEntry e;
            e.id = "mod:bulk_treasure" + suffix;
            e.init_frame = 1;
            data.treasures.push_back(std::move(e));
        }
        {
            og::data::ClasspackGeneratorEntry e;
            e.id = "mod:bulk_generator" + suffix;
            e.has_lifetime = true;
            data.generators.push_back(std::move(e));
        }
    }

    EXPECT_EQ(og::resources::install_classpack_data(std::move(data)),
              4 * kFits + kWeaponFits)
        << "each order installs exactly its free slots and rejects the rest";

    // Per order: the last id that fits is populated, the first past the end
    // is not, and nothing wrapped around onto a core pin.
    const std::tuple<Order, const char*, int> orders[] = {
        {Order::Living, "mod:bulk_living_", kFits},
        {Order::Weapon, "mod:bulk_weapon_", kWeaponFits},
        {Order::FX, "mod:bulk_effect_", kFits},
        {Order::Treasure, "mod:bulk_treasure_", kFits},
        {Order::Generator, "mod:bulk_generator_", kFits},
    };
    for (const auto& [order, prefix, fits] : orders) {
        const std::string last = prefix + std::to_string(fits - 1);
        const std::string past = prefix + std::to_string(fits);
        EXPECT_EQ(og::families::resolve_family_string_id(order, last.c_str()),
                  NUM_FAMILY_SLOTS - 1)
            << last;
        EXPECT_EQ(og::families::resolve_family_string_id(order, past.c_str()),
                  -1)
            << past;
    }

    const FamilyDescriptor* soldier = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(soldier, nullptr);
    EXPECT_STREQ(soldier->name, "SOLDIER") << "core pin untouched";
}

// init_bit_flags is a list of NAMES. One unknown name must keep the whole
// mask the descriptor already had rather than folding a partial mask — a
// partial fold would silently drop, say, BIT_IMMORTAL off a family and turn
// an immortal boss mortal. The rest of the entry still installs: an
// unrecognised flag is a forward-compatibility miss, not a corrupt pack.
TEST(ClasspackInstallErrors, an_unknown_bit_flag_name_keeps_the_whole_mask)
{
    ModSlotGuard guard;
    CorePinGuard pin(FAMILY_GHOST);

    // Pin onto a core family so there is a non-zero mask to preserve.
    const FamilyDescriptor* ghost_before =
        get_family_descriptor(FAMILY_GHOST);
    ASSERT_NE(ghost_before, nullptr);
    const std::int32_t mask_before = ghost_before->init_bit_flags;
    ASSERT_NE(mask_before, 0) << "the ghost is the family with flags to lose";

    ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id = "mod:bad_flags";
    e.wire_id = std::to_string(FAMILY_GHOST);
    e.costs = hire_only(77);
    // FLYING is real and would fold if the loop folded partially.
    e.init_bit_flags =
        std::vector<std::string>{"FLYING", "NOT_A_REAL_FLAG"};
    data.living.push_back(std::move(e));

    EXPECT_EQ(og::resources::install_classpack_data(std::move(data)), 1)
        << "an unknown flag name does not sink the entry";

    const FamilyDescriptor* after = get_family_descriptor(FAMILY_GHOST);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->hiring_cost, 77) << "the good fields still applied";
    EXPECT_EQ(after->init_bit_flags, mask_before)
        << "an unknown flag name must keep the mask whole, not fold a prefix";
}

// An entry with no `id:` at all still resolves a slot, and the slot keeps
// whatever declared id it already had. Nothing may write a null name.
TEST(ClasspackInstallErrors, an_entry_without_a_declared_id_keeps_the_slot_id)
{
    ModSlotGuard guard;
    CorePinGuard pin(FAMILY_SOLDIER);

    const FamilyDescriptor* before = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(before, nullptr);
    const char* declared_before = before->declared_id;

    ClasspackData data;
    data.pack = "mod";
    og::data::ClasspackLivingEntry e;
    e.id.clear();      // no id declared
    e.wire_id = "0";   // but pinned onto the soldier slot
    e.costs = hire_only(4242);
    data.living.push_back(std::move(e));

    EXPECT_EQ(og::resources::install_classpack_data(std::move(data)), 1);

    const FamilyDescriptor* after = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->hiring_cost, 4242) << "declared field applied";
    EXPECT_EQ(after->declared_id, declared_before)
        << "an id-less entry must not clear the slot's string id";
}

// `hp` is the one tuning number every non-living order shares: it is what a
// pack-declared door, mine, chest or spawner can take before it breaks. Each
// order copies it out of its own entry struct, so a missing assignment in any
// one of the four leaves that order's mod families on the core row's value
// (0) and makes them indestructible. The sibling field checked beside each hp
// is what proves the copy is a field-by-field patch, not a wholesale
// overwrite.
TEST(ClasspackInstall, declared_hp_reaches_every_non_living_order)
{
    ModSlotGuard guard;

    ClasspackData data;
    declare_or_die(
        "og.family('weapon', { id = 'mod:plank', wire_id = 'auto',\n"
        "                      hp = 7, init_lifetime = 33 })\n"
        "og.family('weapon', { id = 'mod:twig', wire_id = 'auto',\n"
        "                      init_lifetime = 44 })\n"
        "og.family('effect', { id = 'mod:ember', wire_id = 'auto',\n"
        "                      hp = 9, loops_animation = true })\n"
        "og.family('treasure', { id = 'mod:urn', wire_id = 'auto',\n"
        "                        hp = 11, init_frame = 2 })\n"
        "og.family('generator', { id = 'mod:kiln', wire_id = 'auto',\n"
        "                         hp = 13, editor_label = 'KILN' })\n",
        data);
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 5);

    const WeaponFamilyDescriptor* w =
        get_weapon_family_descriptor(kFirstAutoWeaponId);
    ASSERT_NE(w, nullptr);
    EXPECT_EQ(7.0f, w->hp);
    EXPECT_EQ(33, w->init_lifetime) << "the sibling field lands too";

    const EffectFamilyDescriptor* e = get_effect_family_descriptor(21);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(9.0f, e->hp);
    EXPECT_TRUE(e->loops_animation);

    const TreasureFamilyDescriptor* t = get_treasure_family_descriptor(21);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(11.0f, t->hp);
    EXPECT_EQ(2, t->init_frame);

    const GeneratorFamilyDescriptor* g = get_generator_family_descriptor(21);
    ASSERT_NE(g, nullptr);
    EXPECT_EQ(13.0f, g->hp);
    EXPECT_STREQ("KILN", g->editor_label);

    // Paired control: the sibling weapon declares no hp and keeps the core
    // row's value instead of being zeroed by the patch.
    const WeaponFamilyDescriptor* quiet =
        get_weapon_family_descriptor(kFirstAutoWeaponId + 1);
    ASSERT_NE(quiet, nullptr);
    EXPECT_EQ(0.0f, quiet->hp) << "absent hp keeps the copied core row";
    EXPECT_EQ(44, quiet->init_lifetime);

    // The loader carries a declared hp into the entity tables every spawned
    // walker reads its hitpoints from (gloader install_pack_entity); the
    // undeclared sibling keeps the zero a pack slot starts from.
    const loader ld;
    EXPECT_EQ(7.0f, ld.hitpoints[static_cast<std::size_t>(
                        loader::slot_for(Order::Weapon, kFirstAutoWeaponId))]);
    EXPECT_EQ(9.0f, ld.hitpoints[static_cast<std::size_t>(
                        loader::slot_for(Order::FX, 21))]);
    EXPECT_EQ(11.0f, ld.hitpoints[static_cast<std::size_t>(
                         loader::slot_for(Order::Treasure, 21))]);
    EXPECT_EQ(13.0f, ld.hitpoints[static_cast<std::size_t>(
                         loader::slot_for(Order::Generator, 21))]);
    EXPECT_EQ(0.0f, ld.hitpoints[static_cast<std::size_t>(
                        loader::slot_for(Order::Weapon, kFirstAutoWeaponId + 1))])
        << "an undeclared hp leaves the loader row at zero";
}

// ---------------------------------------------------------------------------
// A pack's own hit points for the door, on both settings of Gameplay Fixes
// ---------------------------------------------------------------------------
//
// Gameplay Fixes BN, a door has 7,500 hit points: with the setting on a door
// is created with 7,500, with it off with the classic 5,000. The maintainer
// ruled on 2026-11-30 that a pack (a mod) that declares its own hit points for
// the door's family keeps them, in two messages: "let's allow mods to
// override" and "oh, as in: this should be transparent to the mod; it should
// "just work"". So a declared `hp` is the door's on both settings, with or
// without art of the pack's own, and a pack that declares none changes
// nothing. Each case goes through the real install path (the declaration
// pass, then install_classpack_data), builds a loader after the install (as a
// mount's reload does), and creates the door the way a level's door is
// created: GameWorld::add_ob on a world wired to that loader, the setting
// written on the world first.

namespace {

// The hit points and the maximum a created walker has.
struct CreatedHitpoints {
    float hp = -1.0f;
    float max = -1.0f;
};

// Creates one walker of `order` and `family` with GameWorld::add_ob on a fresh
// world wired to `ldr`, the Gameplay Fixes setting `fixes` written on the
// world first, and reads its hit points and its maximum.
CreatedHitpoints created_with(loader& ldr, Order order, int family, short fixes)
{
    TestGameWorld tw;
    GameWorld& world = tw.world();
    wire_world_to(ldr, world);
    world.gameplay_fixes = fixes;
    EXPECT_EQ(fixes, og::sim::session_gameplay_fixes())
        << "the staging: the simulation reads this world's setting";
    const walker* const w = world.add_ob(order, family);
    if (w == nullptr) {
        ADD_FAILURE() << "the staging: order " << static_cast<int>(order)
                      << ", family " << family << " was not created";
        return {};
    }
    return {w->stats()->hitpoints(), w->stats()->max_hitpoints()};
}

// Declares one override of the door's own family, by its wire id (18) and its
// id (core:door), with `keys` added, and installs it. fire_sound = 42 marks
// the install: the door's slot holds that sound only if the declaration
// landed (a door never fires, so the sound changes nothing a test reads).
void install_door_override(const std::string& keys)
{
    ClasspackData data;
    declare_or_die("og.family('weapon', { id = 'core:door', wire_id = 18,\n"
                   "                      fire_sound = 42" +
                       keys + " })\n",
                   data, "doormod");
    ASSERT_EQ(1, og::resources::install_classpack_data(std::move(data)));
    const WeaponFamilyDescriptor* door =
        get_weapon_family_descriptor(FAMILY_DOOR);
    ASSERT_NE(nullptr, door);
    ASSERT_EQ(42, door->fire_sound)
        << "the staging: the declaration landed on the door's slot";
    ASSERT_STREQ("core:door", door->declared_id);
}

} // namespace

// A pack declares hit points for the door: 4,000 (under the classic 5,000),
// 9,000 (over Gameplay Fixes BN's 7,500) and exactly 5,000, each once with no
// art of the pack's own and once with its own door art (sprite = 'door.png').
// A created door has the declared hit points, and the same maximum, with the
// setting on and with it off.
TEST(ClasspackInstall, a_door_has_the_hit_points_its_pack_declares_on_both_settings)
{
    const std::pair<const char*, const char*> forms[] = {
        {"hp alone", ""},
        {"hp and the pack's own door art", ", sprite = 'door.png'"},
    };
    for (const int declared : {4000, 9000, 5000}) {
        for (const auto& [form, art] : forms) {
            SCOPED_TRACE(std::to_string(declared) + " declared, " + form);
            ModSlotGuard mods;
            RegistrySnapshotGuard pins;
            ASSERT_NO_FATAL_FAILURE(install_door_override(
                ", hp = " + std::to_string(declared) + art));
            const WeaponFamilyDescriptor* d =
                get_weapon_family_descriptor(FAMILY_DOOR);
            ASSERT_FLOAT_EQ(static_cast<float>(declared), d->hp)
                << "the staging: the descriptor holds the declaration";
            if (art[0] != '\0') {
                ASSERT_STREQ("door.png", d->pix_filename)
                    << "the staging: the pack's own art";
            } else {
                ASSERT_EQ(nullptr, d->pix_filename)
                    << "the staging: no art of the pack's own";
            }
            loader ldr{EntityFactory{}};
            for (const short fixes : {short{0}, short{1}}) {
                SCOPED_TRACE(fixes ? "Gameplay Fixes on" : "Gameplay Fixes off");
                const CreatedHitpoints door =
                    created_with(ldr, Order::Weapon, FAMILY_DOOR, fixes);
                EXPECT_FLOAT_EQ(static_cast<float>(declared), door.hp)
                    << "the door's hit points";
                EXPECT_FLOAT_EQ(static_cast<float>(declared), door.max)
                    << "the door's maximum";
            }
        }
    }
}

// A pack overrides the door's family and declares no hit points: the key left
// out, or hp = 0 (the declaration's "keep the engine's"), each with and
// without its own door art. A created door has Gameplay Fixes BN's 7,500 with
// the setting on and the classic 5,000 with it off, as with no pack: a pack
// that says nothing about hp changes nothing.
TEST(ClasspackInstall, a_door_whose_pack_declares_no_hit_points_has_7500_with_the_setting_on_and_5000_off)
{
    const std::pair<const char*, const char*> forms[] = {
        {"no hp key", ""},
        {"hp = 0", ", hp = 0"},
        {"no hp key, the pack's own door art", ", sprite = 'door.png'"},
        {"hp = 0, the pack's own door art", ", hp = 0, sprite = 'door.png'"},
    };
    for (const auto& [form, keys] : forms) {
        SCOPED_TRACE(form);
        ModSlotGuard mods;
        RegistrySnapshotGuard pins;
        ASSERT_NO_FATAL_FAILURE(install_door_override(keys));
        ASSERT_FLOAT_EQ(0.0f, get_weapon_family_descriptor(FAMILY_DOOR)->hp)
            << "the staging: no hit points declared";
        loader ldr{EntityFactory{}};
        for (const short fixes : {short{0}, short{1}}) {
            SCOPED_TRACE(fixes ? "Gameplay Fixes on" : "Gameplay Fixes off");
            const float want = fixes ? 7500.0f : 5000.0f;
            const CreatedHitpoints door =
                created_with(ldr, Order::Weapon, FAMILY_DOOR, fixes);
            EXPECT_FLOAT_EQ(want, door.hp) << "the door's hit points";
            EXPECT_FLOAT_EQ(want, door.max) << "the door's maximum";
        }
    }
}

// "Declared" is a fact the loader records, not a comparison of values: a pack
// that declares exactly the classic 5,000 for the door keeps 5,000 with the
// setting on, and one that declares exactly Gameplay Fixes BN's 7,500 keeps
// 7,500 with it off.
TEST(ClasspackInstall, a_door_declared_at_5000_or_7500_keeps_it_whatever_the_setting)
{
    for (const int declared : {5000, 7500}) {
        SCOPED_TRACE(std::to_string(declared) + " declared");
        ModSlotGuard mods;
        RegistrySnapshotGuard pins;
        ASSERT_NO_FATAL_FAILURE(
            install_door_override(", hp = " + std::to_string(declared)));
        ASSERT_FLOAT_EQ(static_cast<float>(declared),
                        get_weapon_family_descriptor(FAMILY_DOOR)->hp)
            << "the staging: the descriptor holds the declaration";
        loader ldr{EntityFactory{}};
        for (const short fixes : {short{0}, short{1}}) {
            SCOPED_TRACE(fixes ? "Gameplay Fixes on" : "Gameplay Fixes off");
            const CreatedHitpoints door =
                created_with(ldr, Order::Weapon, FAMILY_DOOR, fixes);
            EXPECT_FLOAT_EQ(static_cast<float>(declared), door.hp)
                << "the door's hit points";
            EXPECT_FLOAT_EQ(static_cast<float>(declared), door.max)
                << "the door's maximum";
        }
    }
}

// A pack's declared hit points install whether or not the pack ships art of
// its own: an override of the door (6,000) and of the grown tree (80; the
// classic row's is 50), neither with a sprite, gives a created door and tree
// those hit points on both settings. Only the hit points: each slot's art and
// animation table stay the core's, byte for byte, as a loader built before
// the install holds them.
TEST(ClasspackInstall, declared_hit_points_install_without_art_and_leave_the_slots_art_as_it_was)
{
    ModSlotGuard mods;
    RegistrySnapshotGuard pins;
    const loader stock{EntityFactory{}};

    ClasspackData data;
    declare_or_die(
        "og.family('weapon', { id = 'core:door', wire_id = 18, hp = 6000 })\n"
        "og.family('weapon', { id = 'core:tree', wire_id = 4, hp = 80 })\n",
        data, "doormod");
    ASSERT_EQ(2, og::resources::install_classpack_data(std::move(data)));

    struct Case {
        int family;
        float declared;
        float classic;
    };
    const Case cases[] = {{FAMILY_DOOR, 6000.0f, 5000.0f},
                          {FAMILY_TREE, 80.0f, 50.0f}};
    for (const Case& c : cases) {
        const WeaponFamilyDescriptor* d = get_weapon_family_descriptor(c.family);
        ASSERT_NE(nullptr, d);
        ASSERT_FLOAT_EQ(c.declared, d->hp)
            << "the staging: family " << c.family << "'s declaration landed";
        ASSERT_EQ(nullptr, d->pix_filename)
            << "the staging: no art of the pack's own";
        ASSERT_FLOAT_EQ(c.classic,
                        stock.hitpoints[static_cast<std::size_t>(
                            loader::slot_for(Order::Weapon, c.family))])
            << "the staging: the core row";
    }

    loader ldr{EntityFactory{}};
    for (const Case& c : cases) {
        SCOPED_TRACE("family " + std::to_string(c.family));
        for (const short fixes : {short{0}, short{1}}) {
            SCOPED_TRACE(fixes ? "Gameplay Fixes on" : "Gameplay Fixes off");
            const CreatedHitpoints made =
                created_with(ldr, Order::Weapon, c.family, fixes);
            EXPECT_FLOAT_EQ(c.declared, made.hp) << "the declared hit points";
            EXPECT_FLOAT_EQ(c.declared, made.max) << "and the same maximum";
        }
        const auto slot = static_cast<std::size_t>(
            loader::slot_for(Order::Weapon, c.family));
        const PixieData& was = stock.graphics[slot];
        const PixieData& now = ldr.graphics[slot];
        ASSERT_TRUE(was.valid());
        ASSERT_TRUE(now.valid());
        ASSERT_EQ(was.frames, now.frames);
        ASSERT_EQ(was.w, now.w);
        ASSERT_EQ(was.h, now.h);
        const std::size_t bytes =
            static_cast<std::size_t>(was.w) * was.h * was.frames;
        EXPECT_TRUE(std::equal(was.data.get(), was.data.get() + bytes,
                               now.data.get()))
            << "the core's art, byte for byte";
        ASSERT_NE(nullptr, stock.animations[slot]);
        EXPECT_EQ(stock.animations[slot], ldr.animations[slot])
            << "the core's animation table";
        EXPECT_EQ(stock.animation_counts[slot], ldr.animation_counts[slot]);
    }
}

// The shipped declarations of hit points for a non-living family are the
// core pack's bone wall (40, weapon wire id 20) and war banner (120, wire id
// 21), each with art of its own. With the committed core pack installed as
// the game installs it, a created bone wall and war banner have those hit
// points, and the same maximum, on both settings, and a door (the core pack
// declares no hit points for it) has 7,500 with the setting on and 5,000
// with it off.
TEST(ClasspackInstall, the_shipped_bone_wall_and_war_banner_keep_their_hit_points_on_both_settings)
{
    ModSlotGuard mods;
    RegistrySnapshotGuard pins;
    ClasspackData data;
    load_committed_core_pack(data);
    if (::testing::Test::HasFatalFailure())
        return;
    ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 78);

    struct Case {
        int family;
        const char* id;
        const char* sprite;
        float hp;
    };
    const Case shipped[] = {{20, "core:bone_wall", "bonewall.png", 40.0f},
                            {21, "core:war_banner", "banner.png", 120.0f}};
    for (const Case& c : shipped) {
        const WeaponFamilyDescriptor* d = get_weapon_family_descriptor(c.family);
        ASSERT_NE(nullptr, d);
        ASSERT_STREQ(c.id, d->declared_id);
        ASSERT_FLOAT_EQ(c.hp, d->hp) << "the staging: " << c.id << "'s declaration";
        ASSERT_STREQ(c.sprite, d->pix_filename) << "the staging: its own art";
    }
    ASSERT_FLOAT_EQ(0.0f, get_weapon_family_descriptor(FAMILY_DOOR)->hp)
        << "the staging: the core pack declares no hit points for the door";

    loader ldr{EntityFactory{}};
    for (const short fixes : {short{0}, short{1}}) {
        SCOPED_TRACE(fixes ? "Gameplay Fixes on" : "Gameplay Fixes off");
        for (const Case& c : shipped) {
            const CreatedHitpoints made =
                created_with(ldr, Order::Weapon, c.family, fixes);
            EXPECT_FLOAT_EQ(c.hp, made.hp) << c.id << "'s hit points";
            EXPECT_FLOAT_EQ(c.hp, made.max) << c.id << "'s maximum";
        }
        const float door_want = fixes ? 7500.0f : 5000.0f;
        const CreatedHitpoints door =
            created_with(ldr, Order::Weapon, FAMILY_DOOR, fixes);
        EXPECT_FLOAT_EQ(door_want, door.hp) << "the door's hit points";
        EXPECT_FLOAT_EQ(door_want, door.max) << "the door's maximum";
    }
}

// The game keeps its loaders across a change of packs and rebuilds their
// tables with reload_graphics(). The record of which hit points a pack
// declared is rebuilt with the table: one loader built while a pack declares
// 6,000 for the door creates doors with 6,000 on both settings, and once that
// pack is gone and the same loader has reloaded, its doors have Gameplay Fixes
// BN's 7,500 with the setting on and the classic 5,000 with it off again.
TEST(ClasspackInstall, a_reloaded_loader_forgets_the_door_hit_points_of_a_pack_that_is_gone)
{
    std::unique_ptr<loader> ldr;
    {
        ModSlotGuard mods;
        RegistrySnapshotGuard pins;
        ASSERT_NO_FATAL_FAILURE(install_door_override(", hp = 6000"));
        ASSERT_FLOAT_EQ(6000.0f, get_weapon_family_descriptor(FAMILY_DOOR)->hp)
            << "the staging: the descriptor holds the declaration";
        ldr = std::make_unique<loader>(EntityFactory{});
        for (const short fixes : {short{0}, short{1}}) {
            SCOPED_TRACE(fixes ? "pack mounted, Gameplay Fixes on"
                               : "pack mounted, Gameplay Fixes off");
            const CreatedHitpoints door =
                created_with(*ldr, Order::Weapon, FAMILY_DOOR, fixes);
            EXPECT_FLOAT_EQ(6000.0f, door.hp) << "the declared hit points";
            EXPECT_FLOAT_EQ(6000.0f, door.max) << "and the same maximum";
        }
    }
    ASSERT_FLOAT_EQ(0.0f, get_weapon_family_descriptor(FAMILY_DOOR)->hp)
        << "the staging: the pack is gone, the door's family declares nothing";
    ASSERT_FLOAT_EQ(6000.0f,
                    ldr->hitpoints[static_cast<std::size_t>(
                        loader::slot_for(Order::Weapon, FAMILY_DOOR))])
        << "the staging: until it reloads the loader still holds the pack's";

    ldr->reload_graphics();
    ASSERT_FLOAT_EQ(5000.0f,
                    ldr->hitpoints[static_cast<std::size_t>(
                        loader::slot_for(Order::Weapon, FAMILY_DOOR))])
        << "the staging: the reload wrote the family table's row again";
    for (const short fixes : {short{0}, short{1}}) {
        SCOPED_TRACE(fixes ? "pack gone, reloaded, Gameplay Fixes on"
                           : "pack gone, reloaded, Gameplay Fixes off");
        const float want = fixes ? 7500.0f : 5000.0f;
        const CreatedHitpoints door =
            created_with(*ldr, Order::Weapon, FAMILY_DOOR, fixes);
        EXPECT_FLOAT_EQ(want, door.hp) << "the door's hit points";
        EXPECT_FLOAT_EQ(want, door.max) << "the door's maximum";
    }
}

namespace {

// A pack whose families/ and scripts/ directories each hold one zero-byte
// .lua beside one real one. A zero-byte file is what a truncated download or
// an interrupted editor save leaves behind.
std::filesystem::path make_scratch_empty_chunk_pack()
{
    std::string templ =
        (std::filesystem::temp_directory_path() / "og_emptychunk_XXXXXX")
            .string();
    char* made = ::mkdtemp(templ.data());
    if (made == nullptr)
        return {};
    const std::filesystem::path root(made);
    std::error_code ec;
    std::filesystem::create_directories(root / "families", ec);
    std::filesystem::create_directories(root / "scripts", ec);
    if (ec)
        return {};
    const auto put = [&](const std::filesystem::path& p,
                         const std::string& bytes) {
        std::ofstream out(p, std::ios::binary);
        out << bytes;
    };
    // "aaa" sorts before "good": the walk meets the empty file FIRST, so a
    // missing skip would abort or mis-register before the good one is seen.
    put(root / "families" / "aaa.lua", "");
    put(root / "families" / "good.lua",
        "og.pack{ id = 'org.test.emptychunk' }\n"
        "og.family('living', { id = 'emptychunk:sole', wire_id = 31,\n"
        "                      name = 'SOLE' })\n");
    put(root / "scripts" / "aaa.lua", "");
    put(root / "scripts" / "good.lua", "-- intentionally inert\n");
    return root;
}

}  // namespace

// A zero-byte pack chunk is skipped, not registered: registering it would put
// an empty source into the coverage inventory (a chunk with no lines that can
// never be covered) and, for families/, hand the declaration pass a file that
// declares nothing. The good neighbour behind it must still install — that is
// what makes this a skip rather than an abort.
TEST(ClasspackSplitLayout, zero_byte_chunks_are_skipped_and_the_rest_installs)
{
    ModSlotGuard guard;
    TuningStoreGuard tuning_guard;
    const std::filesystem::path root = make_scratch_empty_chunk_pack();
    ASSERT_FALSE(root.empty());

    struct Mount {
        std::filesystem::path root;
        bool ok = false;
        ~Mount()
        {
            if (ok) {
                (void)og::resources::unmount(root.string().c_str());
                og::resources::refresh_pack_scripts();
            }
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    } mount{root,
            og::resources::mount(root.string().c_str(),
                                 "packs/org.test.emptychunk", 1)};
    ASSERT_TRUE(mount.ok);
    og::resources::refresh_pack_scripts();

    std::vector<std::string> family_chunks;
    for (const og::script::PackScript& c : og::script::pack_family_chunks())
        if (c.pack_id == "org.test.emptychunk")
            family_chunks.push_back(c.chunk_name);
    ASSERT_EQ(1u, family_chunks.size())
        << "families/aaa.lua is empty and must not be registered";
    EXPECT_EQ("packs/org.test.emptychunk/families/good.lua",
              family_chunks[0]);

    std::vector<std::string> scripts;
    for (const og::script::PackScript& c : og::script::pack_scripts())
        if (c.pack_id == "org.test.emptychunk")
            scripts.push_back(c.chunk_name);
    ASSERT_EQ(1u, scripts.size())
        << "scripts/aaa.lua is empty and must not be registered";
    EXPECT_EQ("packs/org.test.emptychunk/scripts/good.lua", scripts[0]);

    // The skip is a skip: the family declared behind the empty file is live.
    const int sole = og::families::resolve_family_string_id(
        Order::Living, "emptychunk:sole");
    EXPECT_EQ(31, sole);
    ASSERT_NE(nullptr, get_family_descriptor(31));
    EXPECT_STREQ("SOLE", get_family_descriptor(31)->name);
}
