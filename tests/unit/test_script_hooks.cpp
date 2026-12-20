/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <gtest/gtest.h>

#include <openglad/core/combat_math.h>
#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/timed_effects.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/families/classpack_data.h>
#include <openglad/gameplay/script/family_decl.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/packs.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "family_registry_dump.h"
#include "unit_pack_store_guard.h"

using namespace og::script;

namespace {

class ScriptHooksTest : public ::testing::Test {
protected:
    // Declared first so it outlives the clears below: the shipped pack
    // scripts, family chunks and tuning this fixture wipes are what the
    // next test in a --gtest_shuffle order expects to find.
    og::test::ScopedPackStoreState pack_store_restore_;

    void SetUp() override
    {
        init_all_registries();
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
    }
    void TearDown() override
    {
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
    }
};

}  // namespace

TEST_F(ScriptHooksTest, lua_hook_is_the_only_family_behavior)
{
    register_pack_script(
        {"test.pack", "hooks.lua",
         "og.register_hooks('living', 'core:soldier', {\n"
         "  do_special = function(self)\n"
         "    og.log('special fired', self == nil)\n"
         "    return true\n"
         "  end,\n"
         "})\n"});

    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);

    // No world context → dispatch goes through the shared UI instance.
    auto result = hooks::do_special(fd, nullptr);
    ASSERT_TRUE(result.has_value()) << "script hook should have run";
    EXPECT_TRUE(*result);

    WorldScripts& ws = active_world_scripts();
    ASSERT_TRUE(ws.host().errors().empty())
        << ws.host().errors().front().message;
    ASSERT_FALSE(ws.host().log().empty());
    EXPECT_EQ("special fired\ttrue", ws.host().log().back());
    EXPECT_TRUE(ws.has_hook(Order::Living, FAMILY_SOLDIER,
                            FamilyHook::DoSpecial));
    EXPECT_FALSE(ws.has_hook(Order::Living, FAMILY_ELF,
                             FamilyHook::DoSpecial));
}

TEST_F(ScriptHooksTest, unknown_family_is_a_load_error)
{
    register_pack_script(
        {"test.pack", "bad_family.lua",
         "og.register_hooks('living', 'core:nosuchclass', "
         "{ do_special = function() return true end })\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_FALSE(ws.host().errors().empty());
    EXPECT_NE(std::string::npos,
              ws.host().errors().front().message.find("unknown living family"));
}

TEST_F(ScriptHooksTest, unknown_hook_name_is_a_load_error)
{
    register_pack_script(
        {"test.pack", "bad_hook.lua",
         "og.register_hooks('living', 'core:soldier', "
         "{ do_speshul = function() return true end })\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_FALSE(ws.host().errors().empty());
    const std::string& message = ws.host().errors().front().message;
    EXPECT_NE(std::string::npos, message.find("has no hook 'do_speshul'"));
    // The other half of a strict-key rule: the name the author meant.
    EXPECT_NE(std::string::npos, message.find("did you mean 'do_special'"));
}

TEST_F(ScriptHooksTest, erroring_hook_is_latched_loudly)
{
    // R9: a hook that errors behaves as absent for that dispatch. Pack
    // descriptors have no C++ fallback, so only the caller's engine default
    // runs in its place (for on_death, walker::death's stain), and the
    // failure must be traced, logged, and latched for tests to assert.
    register_pack_script(
        {"test.pack", "erroring.lua",
         "og.register_hooks('living', 'core:soldier', "
         "{ on_death = function(self) error('boom') return true end })\n"});
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);

    hooks::reset_hook_failures();
    ASSERT_EQ(0u, hooks::hook_failures().count);

    auto result = hooks::on_death(fd, nullptr);
    EXPECT_FALSE(result.has_value()) << "erroring hook = nothing ran";

    WorldScripts& ws = active_world_scripts();
    ASSERT_FALSE(ws.host().errors().empty());
    EXPECT_NE(std::string::npos,
              ws.host().errors().back().message.find("boom"));

    const auto& failure = hooks::hook_failures();
    EXPECT_EQ(1u, failure.count) << "the dispatch failure must be latched";
    EXPECT_EQ("hook:on_death", failure.where);
    EXPECT_NE(std::string::npos, failure.message.find("boom"));

    // Repeats keep counting even though the host folds the error record.
    (void)hooks::on_death(fd, nullptr);
    EXPECT_EQ(2u, hooks::hook_failures().count);

    hooks::reset_hook_failures();
    EXPECT_EQ(0u, hooks::hook_failures().count);
    EXPECT_TRUE(hooks::hook_failures().where.empty());
}

TEST_F(ScriptHooksTest, healthy_hook_leaves_the_failure_latch_clear)
{
    register_pack_script(
        {"test.pack", "healthy.lua",
         "og.register_hooks('living', 'core:soldier', "
         "{ on_death = function(self) return true end })\n"});
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    hooks::reset_hook_failures();
    auto result = hooks::on_death(fd, nullptr);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(*result);
    EXPECT_EQ(0u, hooks::hook_failures().count);
}

TEST_F(ScriptHooksTest, no_scripts_means_cpp_dispatch_untouched)
{
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    // No pack scripts registered: on_death (no C++ callback) yields nullopt
    // and no VM errors accumulate anywhere.
    auto result = hooks::on_death(fd, nullptr);
    EXPECT_FALSE(result.has_value());
}

TEST_F(ScriptHooksTest, order_alias_fx_and_effect_both_resolve)
{
    register_pack_script(
        {"test.pack", "fx.lua",
         "og.register_hooks('fx', 'core:boomerang', "
         "{ on_act = function(self) return true end })\n"
         "og.register_hooks('effect', 'core:chain', "
         "{ on_death = function(self) return true end })\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_TRUE(ws.host().errors().empty())
        << ws.host().errors().front().message;
    EXPECT_TRUE(ws.has_hook(Order::FX, 7 /*FAMILY_BOOMERANG*/,
                            FamilyHook::EffectOnAct));
    EXPECT_TRUE(ws.has_hook(Order::FX, 10 /*FAMILY_CHAIN*/,
                            FamilyHook::EffectOnDeath));
}

// ---------------------------------------------------------------------------
// specials = { charge=fn, ..., default=fn } — the do_special table form.
// Keys are the ids the family declares (core:soldier: charge,
// boomerang, whirlwind, disarm at slots 1..4).
// Contract: current_special() selects,
// a missing index falls to `default`, a table with neither is a successful
// no-op, and the selected function's result converts exactly like a plain
// do_special return.
// ---------------------------------------------------------------------------

namespace {

class SpecialsDispatchTest : public ::testing::Test {
protected:
    // Declared first so it outlives the clears below: the shipped pack
    // scripts, family chunks and tuning this fixture wipes are what the
    // next test in a --gtest_shuffle order expects to find.
    og::test::ScopedPackStoreState pack_store_restore_;

    SpecialsDispatchTest() : world(11)
    {
        init_all_registries();
        world.id = 92;
        world.entity_factory =
            [](Order order, std::int32_t family) -> std::unique_ptr<walker> {
            auto entity = std::make_unique<walker>();
            entity->set_order_family(order, static_cast<std::uint8_t>(family));
            entity->set_sizex(16);
            entity->set_sizey(16);
            entity->ani = nullptr;
            entity->ani_count = 0;
            return entity;
        };
        context.world = &world;
        context.sim_events = &events;
        previous_ = current_game;
        current_game = &context;
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
    }

    ~SpecialsDispatchTest() override
    {
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
        current_game = previous_;
    }

    void SetUp() override
    {
        self = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, self);
    }

    static void register_chunk(const std::string& source)
    {
        register_pack_script({"test.pack", "specials.lua", source});
    }

    // Sets the walker's special slot and dispatches through the same funnel
    // walker::special() uses.
    std::optional<SpecialResult> dispatch(int sp)
    {
        self->set_current_special(static_cast<char>(sp));
        const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
        EXPECT_NE(nullptr, fd);
        if (fd == nullptr)
            return std::nullopt;
        return hooks::do_special(fd, self);
    }

    const std::vector<std::string>& vm_log()
    {
        return world.scripts().host().log();
    }

    const std::vector<ScriptError>& vm_errors()
    {
        return world.scripts().host().errors();
    }

    GameWorld world;
    GameplayContext context{};
    og::sim::SimEventLog events;
    GameplayContext* previous_ = nullptr;
    walker* self = nullptr;
};

}  // namespace

TEST_F(SpecialsDispatchTest, table_selects_by_current_special)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('charge') return true end,\n"
        "    boomerang = function(self) og.log('boomerang') return false, 'TEST REFUSAL' end,\n"
        "  },\n"
        "})\n");
    auto r1 = dispatch(1);
    ASSERT_TRUE(r1.has_value()) << "slot 1 must dispatch";
    EXPECT_TRUE(*r1);
    ASSERT_FALSE(vm_log().empty());
    EXPECT_EQ("charge", vm_log().back());

    // A refused cast carries its own reason through the table dispatch.
    auto r2 = dispatch(2);
    ASSERT_TRUE(r2.has_value()) << "slot 2 must dispatch";
    EXPECT_FALSE(*r2);
    EXPECT_EQ("boomerang", vm_log().back());
    EXPECT_EQ("TEST REFUSAL", r2->reason());
    ASSERT_TRUE(vm_errors().empty()) << vm_errors().front().message;
}

TEST_F(SpecialsDispatchTest, missing_index_falls_to_default)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('one') return true end,\n"
        "    default = function(self) og.log('default') return false, 'TEST REFUSAL' end,\n"
        "  },\n"
        "})\n");
    auto r = dispatch(5);
    ASSERT_TRUE(r.has_value());
    EXPECT_FALSE(*r) << "default's own return value must come through";
    ASSERT_FALSE(vm_log().empty());
    EXPECT_EQ("default", vm_log().back());
}

TEST_F(SpecialsDispatchTest, unmatched_index_without_default_is_a_noop_true)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('one') return false, 'TEST REFUSAL' end,\n"
        "  },\n"
        "})\n");
    hooks::reset_hook_failures();
    auto r = dispatch(4);
    ASSERT_TRUE(r.has_value())
        << "the ladders fell through their if-chain and returned true; the "
           "dispatcher must consume the dispatch the same way";
    EXPECT_TRUE(*r);
    EXPECT_TRUE(vm_log().empty()) << "nothing may run: " << vm_log().back();
    EXPECT_TRUE(vm_errors().empty());
    EXPECT_EQ(0u, hooks::hook_failures().count);
}

TEST_F(SpecialsDispatchTest, selection_reads_the_slot_at_each_dispatch)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('first') return true end,\n"
        "    whirlwind = function(self) og.log('third') return true end,\n"
        "  },\n"
        "})\n");
    ASSERT_TRUE(dispatch(3).has_value());
    EXPECT_EQ("third", vm_log().back());
    ASSERT_TRUE(dispatch(1).has_value());
    EXPECT_EQ("first", vm_log().back());
}

TEST_F(SpecialsDispatchTest, plain_do_special_function_form_still_works)
{
    // The table form is sugar, not a replacement: a sibling family keeps
    // registering the classic function under the same dispatch funnel.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('table form') return true end,\n"
        "  },\n"
        "})\n"
        "og.register_hooks('living', 'core:elf', {\n"
        "  do_special = function(self) og.log('function form') return false, 'TEST REFUSAL' "
        "end,\n"
        "})\n");
    ASSERT_TRUE(dispatch(1).has_value());
    EXPECT_EQ("table form", vm_log().back());

    const FamilyDescriptor* elf = get_family_descriptor(FAMILY_ELF);
    ASSERT_NE(nullptr, elf);
    auto r = hooks::do_special(elf, nullptr);
    ASSERT_TRUE(r.has_value());
    EXPECT_FALSE(*r);
    EXPECT_EQ("function form", vm_log().back());
}

TEST_F(SpecialsDispatchTest, null_self_selects_the_default_entry)
{
    // Test-style dispatches (no walker) select slot 0, which no table maps:
    // a default runs, a default-less table no-ops.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('one') return true end,\n"
        "    default = function(self) og.log('default ran') return true "
        "end,\n"
        "  },\n"
        "})\n");
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    auto r = hooks::do_special(fd, nullptr);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(*r);
    EXPECT_EQ("default ran", vm_log().back());
}

TEST_F(SpecialsDispatchTest, registered_table_is_immune_to_later_mutation)
{
    // The registered contract is a private copy (R6 at the registration
    // boundary): post-registration edits of the caller's table must not
    // change dispatch.
    register_chunk(
        "local t = {\n"
        "  charge = function(self) og.log('original') return true end,\n"
        "}\n"
        "og.register_hooks('living', 'core:soldier', { specials = t })\n"
        "t.charge = function(self) og.log('mutated') return true end\n"
        "t.default = function(self) og.log('sneaked default') return true "
        "end\n");
    ASSERT_TRUE(dispatch(1).has_value());
    EXPECT_EQ("original", vm_log().back());
    auto r = dispatch(9);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(*r);
    EXPECT_EQ("original", vm_log().back())
        << "the sneaked default must not dispatch";
}

TEST_F(SpecialsDispatchTest, branch_falling_off_the_end_is_a_contract_error)
{
    // A missing return cannot silently decline without explaining why.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('no return') end,\n"
        "  },\n"
        "})\n");
    auto r = dispatch(1);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ("no return", vm_log().back());
    ASSERT_EQ(1u, vm_errors().size());
    EXPECT_EQ("hook:do_special", vm_errors().back().where);
}

TEST_F(SpecialsDispatchTest, erroring_branch_latches_like_any_hook_error)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) error('branch boom') end,\n"
        "  },\n"
        "})\n");
    hooks::reset_hook_failures();
    auto r = dispatch(1);
    EXPECT_FALSE(r.has_value()) << "erroring branch = nothing ran";
    EXPECT_EQ(1u, hooks::hook_failures().count);
    EXPECT_EQ("hook:do_special", hooks::hook_failures().where);
    EXPECT_NE(std::string::npos,
              hooks::hook_failures().message.find("branch boom"));
}

TEST_F(SpecialsDispatchTest, malformed_cast_results_are_errors_and_do_not_charge)
{
    const std::vector<std::string> bodies = {
        "return false", "return nil", "return 0", "return 'yes'",
        "return {}", "return false, 7", "return false, ''",
        "return false, '   '", "return false, 'NO\\nTARGET'",
        "return false, 'NO\\0TARGET'", "return false, string.char(127)",
        "return false, string.char(128)", "return false, string.rep('X', 25)",
        "error('cast broke')",
    };
    for (const std::string& body : bodies) {
        SCOPED_TRACE(body);
        clear_pack_scripts();
        register_chunk("og.register_hooks('living', 'core:soldier', {\n"
                       "  do_special = function(self)\n    " + body +
                       "\n  end,\n})\n");
        hooks::reset_hook_failures();
        self->set_current_special(1);
        self->stats()->set_magicpoints(500.0f);
        walker::SpecialFailure why = walker::SpecialFailure::None;
        std::string reason = "STALE REASON";
        EXPECT_FALSE(self->special(&why, &reason));
        EXPECT_EQ(walker::SpecialFailure::ScriptDeclined, why);
        EXPECT_EQ("SPECIAL SCRIPT ERROR", reason);
        EXPECT_EQ(500.0f, self->stats()->magicpoints());
        EXPECT_EQ(1u, hooks::hook_failures().count);
        EXPECT_EQ("hook:do_special", hooks::hook_failures().where);
        ASSERT_EQ(1u, vm_errors().size());
        EXPECT_EQ(0u, events.events().size());
    }

    clear_pack_scripts();
    register_chunk("og.register_hooks('living', 'core:soldier', {\n"
                   "  specials = {\n"
                   "    charge = function(self) return false end,\n"
                   "    boomerang = function(self) return false end,\n"
                   "  },\n})\n");
    EXPECT_FALSE(dispatch(1).has_value());
    EXPECT_FALSE(dispatch(2).has_value());
    ASSERT_EQ(2u, vm_errors().size());
    EXPECT_NE(std::string::npos, vm_errors()[0].message.find("specials.lua:3:"));
    EXPECT_NE(std::string::npos, vm_errors()[1].message.find("specials.lua:4:"));
}

TEST_F(SpecialsDispatchTest, nested_casts_preserve_each_reason_and_success_clears_it)
{
    register_chunk(R"LUA(
og.register_hooks('living', 'core:soldier', {
  specials = {
    charge = function(self)
      return false, "INNER REFUSAL"
    end,
    boomerang = function(self)
      self:set_current_special(1)
      local ok, reason = self:special()
      self:set_current_special(2)
      return ok, reason
    end,
    whirlwind = function(self)
      self:set_current_special(1)
      self:special()
      self:set_current_special(3)
      return false, "OUTER REFUSAL"
    end,
    disarm = function(self)
      return true
    end,
  },
})
)LUA");
    self->stats()->set_magicpoints(500.0f);
    self->stats()->set_special_cost(4, 20);
    walker::SpecialFailure why = walker::SpecialFailure::None;
    std::string reason;
    self->set_current_special(2);
    ASSERT_FALSE(self->special(&why, &reason));
    EXPECT_EQ("INNER REFUSAL", reason);
    EXPECT_EQ(500.0f, self->stats()->magicpoints());
    self->set_current_special(3);
    ASSERT_FALSE(self->special(&why, &reason));
    EXPECT_EQ("OUTER REFUSAL", reason);
    EXPECT_EQ(500.0f, self->stats()->magicpoints());
    self->set_current_special(4);
    ASSERT_TRUE(self->special(&why, &reason));
    EXPECT_EQ(walker::SpecialFailure::None, why);
    EXPECT_EQ("", reason);
    EXPECT_EQ(480.0f, self->stats()->magicpoints());
    EXPECT_EQ(0u, events.events().size());
    EXPECT_TRUE(vm_errors().empty());
}

TEST_F(SpecialsDispatchTest, cast_reason_length_boundary_and_null_descriptor)
{
    register_chunk("og.register_hooks('living', 'core:soldier', {\n"
                   "  do_special = function(self)\n"
                   "    return false, string.rep('X', 24)\n"
                   "  end,\n})\n");
    const auto result = dispatch(1);
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->succeeded());
    EXPECT_EQ(std::string(24, 'X'), result->reason());
    EXPECT_TRUE(vm_errors().empty());

    EXPECT_THROW(SpecialResult::failure(""), std::invalid_argument);

    std::string error_reason = "STALE";
    EXPECT_FALSE(hooks::do_special(nullptr, self, &error_reason).has_value());
    EXPECT_EQ("", error_reason);
}

TEST_F(SpecialsDispatchTest, cross_chunk_collision_reports_and_last_wins)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('table form') return true end,\n"
        "  },\n"
        "})\n"
        "og.register_hooks('living', 'core:soldier', {\n"
        "  do_special = function(self) og.log('function form') return true "
        "end,\n"
        "})\n");
    ASSERT_TRUE(dispatch(1).has_value());
    EXPECT_EQ("function form", vm_log().back())
        << "last registration must win the shared do_special slot";
    ASSERT_FALSE(vm_errors().empty())
        << "the collision must be reported, not silent";
    EXPECT_NE(std::string::npos,
              vm_errors().back().message.find("duplicate hook registration"));
}

// The mirror of cross_chunk_collision_reports_and_last_wins: the SPECIALS
// table arriving second onto a do_special slot an earlier chunk already
// filled. Same rule (report it, last registration wins), and it has to be
// reported from this side too — a pack whose two chunks fight over one
// family's special must not resolve silently in filename order.
TEST_F(SpecialsDispatchTest, a_specials_table_over_a_taken_slot_reports_and_wins)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  do_special = function(self) og.log('function form') return true "
        "end,\n"
        "})\n"
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = {\n"
        "    charge = function(self) og.log('table form') return true end,\n"
        "  },\n"
        "})\n");
    ASSERT_TRUE(dispatch(1).has_value());
    ASSERT_FALSE(vm_log().empty());
    EXPECT_EQ("table form", vm_log().back())
        << "the later specials table must win the shared do_special slot";
    ASSERT_FALSE(vm_errors().empty())
        << "the collision must be reported, not silent";
    EXPECT_NE(std::string::npos,
              vm_errors().back().message.find(
                  "duplicate hook registration: living 'core:soldier' hook "
                  "'specials'"))
        << vm_errors().back().message;
}

TEST_F(SpecialsDispatchTest, both_forms_in_one_call_is_a_load_error)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  do_special = function(self) return true end,\n"
        "  specials = { charge = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    EXPECT_NE(std::string::npos,
              vm_errors().front().message.find("not both in one call"));
}

TEST_F(SpecialsDispatchTest, empty_specials_table_is_a_load_error)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', { specials = {} })\n");
    ASSERT_FALSE(vm_errors().empty());
    EXPECT_NE(std::string::npos,
              vm_errors().front().message.find("'specials' table is empty"));
}

TEST_F(SpecialsDispatchTest, bad_specials_key_is_a_load_error)
{
    // Neither a string nor an integer: nothing to resolve and nothing to
    // suggest, so the error just states the two forms that exist.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = { [1.5] = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    EXPECT_NE(std::string::npos,
              vm_errors().front().message.find(
                  "keys must be a declared special id or 'default'"));
}

TEST_F(SpecialsDispatchTest, a_slot_number_key_is_a_load_error)
{
    // The id form is the only spelling. A slot number bound a handler to a
    // position in the YAML list, so the error names the key and the ids
    // that would have worked.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = { [1] = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    const std::string& msg = vm_errors().front().message;
    EXPECT_NE(std::string::npos, msg.find("key [1] is a slot number")) << msg;
    EXPECT_NE(std::string::npos,
              msg.find("specials keys are the family's declared special ids, "
                       "or 'default'"))
        << msg;
    EXPECT_NE(std::string::npos, msg.find("living family 'core:soldier'"))
        << msg;
    EXPECT_NE(std::string::npos,
              msg.find("declared ids: charge, boomerang, whirlwind, disarm"))
        << "the message must list what would have worked: " << msg;
}

TEST_F(SpecialsDispatchTest, non_function_specials_entry_is_a_load_error)
{
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = { charge = 5 },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    EXPECT_NE(std::string::npos,
              vm_errors().front().message.find("entries must be functions"));
}

TEST_F(SpecialsDispatchTest, specials_on_a_non_living_order_is_a_load_error)
{
    register_chunk(
        "og.register_hooks('weapon', 'core:knife', {\n"
        "  specials = { charge = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    EXPECT_NE(std::string::npos,
              vm_errors().front().message.find("living-order key"));
}

// ---------------------------------------------------------------------------
// Specials keyed by declared id. A declaration gives each special an `id`;
// a script keys its handler by that id and the engine resolves it to the
// slot at registration — so the two reference each other by name and a typo
// on either side is a load error instead of a handler bound to the wrong
// special. The slot number that used to work here is refused.
// ---------------------------------------------------------------------------

namespace {

// A living family with declared special ids, installed into a free wire
// slot so it cannot disturb the core registry the other tests read.
constexpr int kIdFamilyWireId = 64;

class SpecialsByIdTest : public SpecialsDispatchTest {
protected:
    void SetUp() override
    {
        og::data::ClasspackData data;
        og::script::clear_pack_family_chunks();
        // Not `packs/idtest/...`: that prefix would declare these bytes to
        // the pack-Lua coverage inventory (pack_scripts.h) as content of a
        // pack that does not exist.
        og::script::register_pack_family_chunk(
            {"idtest", "idtest/families/warlock.lua",
             "og.family('living', { id = 'idtest:warlock', wire_id = 64,\n"
             "  name = 'WARLOCK',\n"
             "  specials = {\n"
             "    { id = 'flare_burst', name = 'FLARE BURST', mp_cost = 5 },\n"
             "    { id = 'hex', name = 'HEX', mp_cost = 9 } } })\n"});
        const og::script::DeclareResult declared =
            og::script::declare_pack_families("idtest", data);
        og::script::clear_pack_family_chunks();
        ASSERT_TRUE(declared.ok) << declared.error;
        ASSERT_EQ(og::resources::install_classpack_data(std::move(data)), 1);
        self = world.add_ob(Order::Living, kIdFamilyWireId);
        ASSERT_NE(nullptr, self);
    }

    std::optional<SpecialResult> dispatch_warlock(int sp)
    {
        self->set_current_special(static_cast<char>(sp));
        const FamilyDescriptor* fd =
            get_family_descriptor(kIdFamilyWireId);
        EXPECT_NE(nullptr, fd);
        if (fd == nullptr)
            return std::nullopt;
        return hooks::do_special(fd, self);
    }
};

}  // namespace

TEST_F(SpecialsByIdTest, a_declared_id_keys_its_own_slot)
{
    register_chunk(
        "og.register_hooks('living', 'v2test:warlock', {\n"
        "  specials = {\n"
        "    hex = function(self) og.log('hex') return true end,\n"
        "    flare_burst = function(self) og.log('flare') return true end,\n"
        "  },\n"
        "})\n");
    auto r1 = dispatch_warlock(1);
    ASSERT_TRUE(r1.has_value()) << "flare_burst is slot 1";
    ASSERT_FALSE(vm_log().empty());
    EXPECT_EQ("flare", vm_log().back());
    auto r2 = dispatch_warlock(2);
    ASSERT_TRUE(r2.has_value()) << "hex is slot 2";
    EXPECT_EQ("hex", vm_log().back());
    // The unmapped slot still falls through to the charging no-op: id keys
    // change how a handler is named, nothing about dispatch.
    auto r3 = dispatch_warlock(3);
    ASSERT_TRUE(r3.has_value());
    EXPECT_TRUE(*r3);
    ASSERT_TRUE(vm_errors().empty()) << vm_errors().front().message;
}

TEST_F(SpecialsByIdTest, misspelled_id_is_a_load_error_naming_the_real_ids)
{
    register_chunk(
        "og.register_hooks('living', 'v2test:warlock', {\n"
        "  specials = { flare_brust = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    const std::string& msg = vm_errors().front().message;
    EXPECT_NE(std::string::npos, msg.find("flare_brust")) << msg;
    EXPECT_NE(std::string::npos, msg.find("v2test:warlock")) << msg;
    EXPECT_NE(std::string::npos, msg.find("flare_burst, hex"))
        << "the message must list what the family does declare: " << msg;
}

TEST_F(SpecialsByIdTest, a_slot_number_beside_its_id_is_still_a_load_error)
{
    // The table that used to be the ambiguous case — a slot and the id of
    // that same slot — now fails on the slot alone, before anything is
    // stored, so the well-spelled sibling entry does not register either.
    register_chunk(
        "og.register_hooks('living', 'v2test:warlock', {\n"
        "  specials = {\n"
        "    [1] = function(self) return true end,\n"
        "    flare_burst = function(self) return false, 'TEST REFUSAL' end,\n"
        "  },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    const std::string& msg = vm_errors().front().message;
    EXPECT_NE(std::string::npos, msg.find("key [1] is a slot number")) << msg;
    EXPECT_NE(std::string::npos,
              msg.find("declared ids: flare_burst, hex"))
        << msg;
    EXPECT_FALSE(dispatch_warlock(1).has_value())
        << "a refused registration registers nothing";
}

TEST_F(SpecialsDispatchTest, an_id_key_on_a_family_that_declares_none_says_so)
{
    // core:#19 has no castable slot and so declares no id; the error has
    // to say that rather than list an empty set.
    register_chunk(
        "og.register_hooks('living', 'core:#19', {\n"
        "  specials = { flutter = function(self) return true end },\n"
        "})\n");
    ASSERT_FALSE(vm_errors().empty());
    const std::string& msg = vm_errors().front().message;
    EXPECT_NE(std::string::npos, msg.find("declares no special ids")) << msg;
}

TEST_F(SpecialsDispatchTest, the_shipped_core_pack_declares_its_special_ids)
{
    // The join the migrated corpus depends on: soldier.lua keys its four
    // handlers by the ids living-00-soldier.yaml declares.
    register_chunk(
        "og.register_hooks('living', 'core:soldier', {\n"
        "  specials = { charge = function(self) return true end },\n"
        "})\n");
    ASSERT_TRUE(vm_errors().empty()) << vm_errors().front().message;
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    EXPECT_STREQ("charge", fd->special_ids[1]);
    EXPECT_STREQ("boomerang", fd->special_ids[2]);
    EXPECT_STREQ("whirlwind", fd->special_ids[3]);
    EXPECT_STREQ("disarm", fd->special_ids[4]);
    EXPECT_EQ(nullptr, fd->special_ids[0]);
    EXPECT_EQ(nullptr, fd->special_ids[5]);
}

TEST_F(SpecialsByIdTest, castable_slot_with_no_handler_warns_after_load)
{
    // HEX is castable (a name and a cost under 5000) and this table
    // handles neither it nor `default`, so casting it would spend 9 MP and
    // do nothing. That is still what happens — it is just no longer silent.
    register_chunk(
        "og.register_hooks('living', 'v2test:warlock', {\n"
        "  specials = { flare_burst = function(self) return true end },\n"
        "})\n");
    testing::internal::CaptureStderr();
    (void)world.scripts();
    const std::string said = testing::internal::GetCapturedStderr();
    EXPECT_NE(std::string::npos, said.find("HEX")) << said;
    EXPECT_NE(std::string::npos, said.find("spend 9 MP and do nothing"))
        << said;
    EXPECT_EQ(std::string::npos, said.find("FLARE BURST"))
        << "a handled slot is not worth a word: " << said;
}

TEST_F(SpecialsByIdTest, a_default_answers_for_every_castable_slot)
{
    register_chunk(
        "og.register_hooks('living', 'v2test:warlock', {\n"
        "  specials = { default = function(self) return true end },\n"
        "})\n");
    testing::internal::CaptureStderr();
    (void)world.scripts();
    const std::string said = testing::internal::GetCapturedStderr();
    EXPECT_EQ(std::string::npos, said.find("has no handler")) << said;
}

// ---------------------------------------------------------------------------
// og.* binding rows (wave-4 surface: animation tables, statistics commands,
// score/progression/exit flow, CTF flag touch)
// ---------------------------------------------------------------------------

namespace {

// Runs Lua against a real GameWorld. Chunks execute inside a generator
// customize_spawn hook, which hands the script two live walker handles
// (`gen`, `spawn`) without needing a full world tick.
class ScriptBindingTest : public ::testing::Test {
protected:
    // Declared first so it outlives the clears below: the shipped pack
    // scripts, family chunks and tuning this fixture wipes are what the
    // next test in a --gtest_shuffle order expects to find.
    og::test::ScopedPackStoreState pack_store_restore_;

    ScriptBindingTest() : world(11)
    {
        init_all_registries();
        world.id = 91;
        world.entity_factory =
            [](Order order, std::int32_t family) -> std::unique_ptr<walker> {
            auto entity = std::make_unique<walker>();
            entity->set_order_family(order, static_cast<std::uint8_t>(family));
            entity->set_sizex(16);
            entity->set_sizey(16);
            entity->ani = nullptr;
            entity->ani_count = 0;
            return entity;
        };
        context.world = &world;
        context.sim_events = &events;
        previous_ = current_game;
        current_game = &context;
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
    }

    ~ScriptBindingTest() override
    {
        clear_pack_scripts();
        clear_pack_family_chunks();
        clear_lua_declared_families();
        current_game = previous_;
    }

    void SetUp() override
    {
        generator = world.add_ob(Order::Generator, 0 /*FAMILY_TENT*/);
        spawn = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, generator);
        ASSERT_NE(nullptr, spawn);
    }

    void run(const std::string& body)
    {
        register_pack_script(
            {"test.pack", "bind.lua",
             "og.register_hooks('generator', 'core:tent', {\n"
             "  customize_spawn = function(gen, spawn)\n" +
                 body + "\n  end,\n})\n"});
        ASSERT_TRUE(hooks::generator_customize_spawn(0, generator, spawn))
            << "customize_spawn hook did not run";
        const auto& errs = world.scripts().host().errors();
        ASSERT_TRUE(errs.empty()) << errs.front().message;
    }

    const std::vector<std::string>& vm_log()
    {
        return world.scripts().host().log();
    }

    const std::vector<og::sim::Event>& sim_events() const
    {
        return events.events();
    }

    GameWorld world;
    GameplayContext context{};
    og::sim::SimEventLog events;
    GameplayContext* previous_ = nullptr;
    walker* generator = nullptr;
    walker* spawn = nullptr;
};

}  // namespace

TEST_F(ScriptBindingTest, ani_frame_and_ani_row_read_the_animation_table)
{
    static const signed char kRow0[] = {5, 6, 7, -1};
    static const signed char kEmptyRow[] = {-1};
    static const signed char kUnterminated[130] = {};  // no -1 within the cap
    static const signed char* const kTable[] = {kRow0, kEmptyRow, nullptr,
                                                kUnterminated};
    spawn->ani = kTable;
    spawn->ani_count = 4;

    run("og.log('frame', og.ani_frame(spawn, 0, 0), og.ani_frame(spawn, 0, 2))\n"
        // An empty row still answers index 0 with the -1 the C++ would have
        // handed set_frame.
        "og.log('sentinel', og.ani_frame(spawn, 1, 0))\n"
        "og.log('nil', og.ani_frame(spawn, 0, 4) == nil,\n"
        "              og.ani_frame(spawn, 2, 0) == nil,\n"
        "              og.ani_frame(spawn, 3, 0) == nil,\n"
        "              og.ani_frame(spawn, 4, 0) == nil,\n"
        "              og.ani_frame(spawn, -1, 0) == nil)\n"
        "local r = og.ani_row(spawn, 0)\n"
        "og.log('row', #r, r[1], r[2], r[3])\n"
        "og.log('empty', #og.ani_row(spawn, 1))\n"
        "og.log('nilrow', og.ani_row(spawn, 2) == nil,\n"
        "                 og.ani_row(spawn, 3) == nil,\n"
        "                 og.ani_row(spawn, 4) == nil)\n");

    ASSERT_EQ(6u, vm_log().size());
    EXPECT_EQ("frame\t5\t7", vm_log()[0]);
    EXPECT_EQ("sentinel\t-1", vm_log()[1]);
    // Past the sentinel, a null row, a malformed row, past ani_count, and a
    // negative row all read back nil.
    EXPECT_EQ("nil\ttrue\ttrue\ttrue\ttrue\ttrue", vm_log()[2]);
    EXPECT_EQ("row\t3\t5\t6\t7", vm_log()[3]);
    EXPECT_EQ("empty\t0", vm_log()[4]);
    EXPECT_EQ("nilrow\ttrue\ttrue\ttrue", vm_log()[5]);
}

TEST_F(ScriptBindingTest, ani_accessors_are_nil_without_a_table)
{
    // Mirrors the C++ `if (self->ani)` guard: no table ⇒ nothing to read.
    ASSERT_EQ(nullptr, spawn->ani);
    run("og.log('none', og.ani_frame(spawn, 0, 0) == nil, "
        "og.ani_row(spawn, 0) == nil)\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("none\ttrue\ttrue", vm_log()[0]);
}

TEST_F(ScriptBindingTest, ani_count_zero_keeps_legacy_direct_indexing)
{
    // ani_count == 0 marks a walker that assigned `ani` directly (the walker
    // ani_count invariant); rows are then indexed without an upper bound.
    static const signed char kRow[] = {3, -1};
    static const signed char* const kTable[] = {kRow, kRow, kRow};
    spawn->ani = kTable;
    spawn->ani_count = 0;
    run("og.log('legacy', og.ani_frame(spawn, 2, 0))\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("legacy\t3", vm_log()[0]);
}

TEST_F(ScriptBindingTest, s_force_fright_merges_into_a_forced_walk)
{
    // statistics::force_fright: a forced COMMAND_WALK already at the front is
    // refreshed (max count, new direction), not prepended to.
    run("spawn:s_force_command(og.C.COMMAND_WALK, 5, 1, 0)\n"
        "spawn:s_force_fright(100, 7, 0)\n");
    auto& cmds = spawn->stats()->commands;
    ASSERT_EQ(1u, cmds.size()) << "fright must merge, not stack";
    EXPECT_EQ(COMMAND_WALK, cmds.front().commandtype);
    EXPECT_EQ(100, cmds.front().commandcount);
    EXPECT_EQ(1, cmds.front().com1) << "delta clamped to the unit step";
    EXPECT_EQ(0, cmds.front().com2);
    EXPECT_TRUE(cmds.front().forced);
}

TEST_F(ScriptBindingTest, s_do_command_runs_and_drains_the_queue)
{
    // COMMAND_UNCHARM is the queue's no-op branch: it exercises the run +
    // decrement + pop path without moving anything.
    run("spawn:s_add_command(og.C.COMMAND_UNCHARM, 2, 0, 0)\n"
        "og.log('step', spawn:s_do_command(), spawn:s_has_commands())\n"
        "og.log('step', spawn:s_do_command(), spawn:s_has_commands())\n");
    ASSERT_EQ(2u, vm_log().size());
    EXPECT_EQ("step\t1\ttrue", vm_log()[0]);
    EXPECT_EQ("step\t1\tfalse", vm_log()[1]);
    EXPECT_TRUE(spawn->stats()->commands.empty());
}

TEST_F(ScriptBindingTest, scare_radius_matches_combat_math)
{
    run("og.log('r', og.scare_radius(1), og.scare_radius(5), "
        "og.scare_radius(30))\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("r\t" + std::to_string(og::combat::scare_radius(1)) + "\t" +
                  std::to_string(og::combat::scare_radius(5)) + "\t" +
                  std::to_string(og::combat::scare_radius(30)),
              vm_log()[0]);
    // Pin the cap so the binding cannot drift from the C++ helper.
    EXPECT_EQ("r\t60\t100\t250", vm_log()[0]);
}

// og.timer_seconds is the engine's one ticks-to-seconds rule (the HUD's
// countdowns), so a rest's refusal ("GLIMMER IN 12S") reads as the HUD would.
TEST_F(ScriptBindingTest, timer_seconds_matches_the_hud_rule)
{
    run("og.log('s', og.timer_seconds(0), og.timer_seconds(5), "
        "og.timer_seconds(6), og.timer_seconds(179), og.timer_seconds(360))\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("s\t" + std::to_string(og::sim::timer_seconds(0)) + "\t" +
                  std::to_string(og::sim::timer_seconds(5)) + "\t" +
                  std::to_string(og::sim::timer_seconds(6)) + "\t" +
                  std::to_string(og::sim::timer_seconds(179)) + "\t" +
                  std::to_string(og::sim::timer_seconds(360)),
              vm_log()[0]);
    // Rounded to the nearest: half a second (6 ticks) rounds up.
    EXPECT_EQ("s\t0\t0\t1\t15\t30", vm_log()[0]);
}

TEST_F(ScriptBindingTest, award_score_credits_the_team_and_emits_score_change)
{
    run("og.award_score(1, 250)\n"
        "og.award_score(1, 50)\n"
        "og.award_score(9, 999)\n");  // out of range: silently ignored
    EXPECT_EQ(300u, world.m_score[1]);
    EXPECT_EQ(0u, world.m_score[0]);

    std::vector<og::sim::Event> scores;
    for (const auto& e : sim_events())
        if (e.kind == og::sim::EventKind::ScoreChange)
            scores.push_back(e);
    ASSERT_EQ(2u, scores.size()) << "one event per accepted credit";
    EXPECT_EQ(1u, scores[0].a);
    EXPECT_EQ(250u, scores[0].b);
    EXPECT_EQ(1u, scores[1].a);
    EXPECT_EQ(50u, scores[1].b);
}

// #503: set_owner refuses a link that would close an owner loop. spawn is
// owned by gen and a third walker by spawn; gen:set_owner(spawn) would close
// a two-link loop and gen:set_owner(third) a three-link one: each raises a
// script error naming both walkers and makes no link. A self-link, nil and an
// ordinary link stay legal.
// Break: the refusal's `if (up == w)` -> `if (false)`.
TEST_F(ScriptBindingTest, set_owner_refuses_a_link_that_would_close_an_owner_loop)
{
    run("local third = og.add_ob('living', 0)\n"
        "spawn:set_owner(gen)\n"
        "third:set_owner(spawn)\n"
        "local ok2, e2 = pcall(function()\n"
        "  gen:set_owner(spawn)\n"
        "end)\n"
        "local ok3, e3 = pcall(function()\n"
        "  gen:set_owner(third)\n"
        "end)\n"
        "og.log('two', ok2, e2)\n"
        "og.log('three', ok3, e3)\n"
        "og.log('third', og.entity_id(third))\n"
        "third:set_owner(third)\n"
        "og.log('self', og.entity_id(third:owner()))\n"
        "third:set_owner(nil)\n"
        "og.log('nil', third:owner() == nil)\n"
        "third:set_owner(spawn)\n"
        "og.log('legal', og.entity_id(third:owner()))\n");
    ASSERT_EQ(6u, vm_log().size());
    const std::string gen_id = std::to_string(generator->entity_id());
    const std::string spawn_id = std::to_string(spawn->entity_id());
    const std::string third_line = vm_log()[2];
    ASSERT_EQ(0u, third_line.rfind("third\t", 0)) << third_line;
    const std::string third_id = third_line.substr(6);

    EXPECT_EQ(0u, vm_log()[0].rfind("two\tfalse\t", 0)) << vm_log()[0];
    EXPECT_NE(std::string::npos,
              vm_log()[0].find("set_owner: walker " + gen_id + " is on walker " + spawn_id +
                               "'s owner chain, so the link would close an owner loop"))
        << vm_log()[0];
    EXPECT_EQ(0u, vm_log()[1].rfind("three\tfalse\t", 0)) << vm_log()[1];
    EXPECT_NE(std::string::npos,
              vm_log()[1].find("set_owner: walker " + gen_id + " is on walker " + third_id +
                               "'s owner chain, so the link would close an owner loop"))
        << vm_log()[1];
    EXPECT_EQ("self\t" + third_id, vm_log()[3]) << "a self-link stays legal";
    EXPECT_EQ("nil\ttrue", vm_log()[4]);
    EXPECT_EQ("legal\t" + spawn_id, vm_log()[5]);

    EXPECT_EQ(nullptr, generator->owner()) << "no refused link was made";
    EXPECT_EQ(generator, spawn->owner());
}

// #503: before set_owner walks up the new owner's chain it cuts a loop that
// is already there (a snapshot can bring one in), so the walk ends. gen owns
// spawn and spawn owns gen, built here as a snapshot would leave them, and a
// third walker takes gen as its owner from Lua: the link is made, spawn's
// link back to gen, the one that closes the loop, is cut, gen keeps its own,
// and one log line names spawn and gen.
// Without the cut the walk never ends, so the call runs on a worker thread
// under a ten-second ceiling. If it is still running then, the test cuts the
// loop itself so the walk ends and the test reports instead of hanging.
// Break: in m_set_owner, delete `owner->cut_owner_loop();`.
TEST_F(ScriptBindingTest, set_owner_cuts_a_loop_above_the_new_owner_and_makes_the_link)
{
    walker* const third = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, third);
    generator->set_owner(spawn);
    spawn->set_owner(generator);
    const std::string body =
        "og.find_by_id(" + std::to_string(third->entity_id()) + "):set_owner(gen)\n";

    testing::internal::CaptureStderr();
    std::promise<void> done;
    std::future<void> finished = done.get_future();
    GameplayContext* const context_here = current_game;  // thread_local: the worker sets its own
    std::thread worker([&] {
        current_game = context_here;
        run(body);
        done.set_value();
    });
    const bool ended = finished.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    if (!ended)
        spawn->set_owner(nullptr);  // the cut the call did not make, so the worker's walk ends
    worker.join();
    const std::string said = testing::internal::GetCapturedStderr();

    EXPECT_TRUE(ended) << "set_owner's walk up gen's chain never ended: the loop above it was not cut";
    EXPECT_EQ(generator, third->owner()) << "the link is made";
    EXPECT_EQ(nullptr, spawn->owner()) << "spawn's link back to gen closes the loop and is cut";
    EXPECT_EQ(spawn, generator->owner()) << "gen's own link is kept";
    std::size_t lines = 0;
    for (std::size_t at = said.find("closed an owner loop"); at != std::string::npos;
         at = said.find("closed an owner loop", at + 1))
        ++lines;
    EXPECT_EQ(1u, lines) << said;
    EXPECT_NE(std::string::npos,
              said.find("walker " + std::to_string(spawn->entity_id()) + " to walker " +
                        std::to_string(generator->entity_id())))
        << said;
}

TEST_F(ScriptBindingTest, exit_flow_bindings_read_and_write_progression)
{
    world.type = GameWorld::TYPE_CAN_EXIT_WHENEVER;
    world.current_scenario = 5;
    world.completed_levels.insert(3);

    run("og.log('flags', og.world_can_exit_whenever(), og.level_completed(3), "
        "og.level_completed(4), og.current_scenario())\n"
        "og.set_withdraw_request(3)\n"
        "og.emit_exit_confirmation('Withdraw to Keep?', 3, 1)\n"
        "og.emit_withdraw_to_level(3)\n");

    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("flags\ttrue\ttrue\tfalse\t5", vm_log()[0]);
    EXPECT_TRUE(world.withdraw_requested);
    EXPECT_EQ(3, world.withdraw_level);

    ASSERT_EQ(2u, sim_events().size());
    EXPECT_EQ(og::sim::EventKind::RequestExitConfirmation,
              sim_events()[0].kind);
    EXPECT_EQ("Withdraw to Keep?", sim_events()[0].text);
    EXPECT_EQ(3u, sim_events()[0].a);
    EXPECT_EQ(1u, sim_events()[0].b);
    EXPECT_EQ(og::sim::EventKind::WithdrawToLevel, sim_events()[1].kind);
    EXPECT_EQ(3u, sim_events()[1].a);
    EXPECT_EQ(0u, sim_events()[1].b);
}

// #230: og.emit_notification's optional third argument addresses one seat.
// A walker resolves to whoever controls it; an integer is taken as a global
// player index; nil/omitted/negative stays the broadcast sentinel.
TEST_F(ScriptBindingTest, emit_notification_addresses_a_single_seat)
{
    spawn->set_user(4);

    run("og.emit_notification('broadcast')\n"
        "og.emit_notification('timed', 12)\n"
        "og.emit_notification('to walker', 0, spawn)\n"
        "og.emit_notification('to index', 0, 2)\n"
        "og.emit_notification('negative', 0, -5)\n"
        "og.emit_notification('explicit nil', 0, nil)\n");

    ASSERT_EQ(6u, sim_events().size());
    for (const auto& e : sim_events())
        EXPECT_EQ(og::sim::EventKind::Notification, e.kind);

    EXPECT_EQ("broadcast", sim_events()[0].text);
    EXPECT_EQ(-1, sim_events()[0].target_player);
    EXPECT_EQ(0u, sim_events()[0].a);

    EXPECT_EQ("timed", sim_events()[1].text);
    EXPECT_EQ(12u, sim_events()[1].a);
    EXPECT_EQ(-1, sim_events()[1].target_player);

    EXPECT_EQ("to walker", sim_events()[2].text);
    EXPECT_EQ(4, sim_events()[2].target_player)
        << "a walker argument addresses the player controlling it";

    EXPECT_EQ("to index", sim_events()[3].text);
    EXPECT_EQ(2, sim_events()[3].target_player);

    EXPECT_EQ("negative", sim_events()[4].text);
    EXPECT_EQ(-1, sim_events()[4].target_player)
        << "any negative index collapses to the broadcast sentinel";

    EXPECT_EQ("explicit nil", sim_events()[5].text);
    EXPECT_EQ(-1, sim_events()[5].target_player);
}

// A seat number leaves the binding as a signed int32 and is narrowed again by
// every display consumer, so an index past the global seat cap must not be
// allowed to survive and alias onto a real seat (65536 & 0xffff == 0). The
// binding is where the range is known, so the binding clamps.
TEST_F(ScriptBindingTest, emit_notification_refuses_a_seat_that_cannot_exist)
{
    run("og.emit_notification('last seat', 0, 15)\n"
        "og.emit_notification('one past the cap', 0, 16)\n"
        "og.emit_notification('u16 max', 0, 65535)\n"
        "og.emit_notification('wraps to zero', 0, 65536)\n");

    ASSERT_EQ(4u, sim_events().size());

    EXPECT_EQ("last seat", sim_events()[0].text);
    EXPECT_EQ(15, sim_events()[0].target_player)
        << "seat 15 is the highest index kMaxGlobalPlayers allows";

    EXPECT_EQ("one past the cap", sim_events()[1].text);
    EXPECT_EQ(-1, sim_events()[1].target_player);

    EXPECT_EQ("u16 max", sim_events()[2].text);
    EXPECT_EQ(-1, sim_events()[2].target_player);

    EXPECT_EQ("wraps to zero", sim_events()[3].text);
    EXPECT_EQ(-1, sim_events()[3].target_player)
        << "an index that narrows to seat 0 must broadcast, not steal seat 0";
}

// An unowned walker (user() == -1) as the target keeps the line a broadcast,
// which is what the treasure emitters rely on for AI-eaten pickups.
TEST_F(ScriptBindingTest, emit_notification_to_an_unowned_walker_broadcasts)
{
    ASSERT_EQ(-1, static_cast<int>(spawn->user()));
    run("og.emit_notification('unowned', 0, spawn)\n");
    ASSERT_EQ(1u, sim_events().size());
    EXPECT_EQ(-1, sim_events()[0].target_player);
}

TEST_F(ScriptBindingTest, scenario_title_reports_none_without_a_provider)
{
    ASSERT_FALSE(static_cast<bool>(world.scenario_title_provider));
    run("og.log('t', og.scenario_title('scen1'))\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("t\tnone", vm_log()[0]);
}

TEST_F(ScriptBindingTest, scenario_title_uses_the_installed_provider)
{
    world.scenario_title_provider = [](const char* filename) {
        return std::string("Title of ") + filename;
    };
    run("og.log('t', og.scenario_title('scen7'))\n");
    ASSERT_EQ(1u, vm_log().size());
    EXPECT_EQ("t\tTitle of scen7", vm_log()[0]);
}

TEST_F(ScriptBindingTest, walker_field_rows_round_trip_through_the_members)
{
    spawn->set_worldz(3.0f);

    run("spawn:set_death_called(1)\n"
        "spawn:set_fire_frequency(4)\n"
        "spawn:set_default_weapon(3)\n"
        "spawn:set_speed_bonus(2)\n"
        "spawn:set_cycle(2)\n"
        "spawn:set_summoned(true)\n"
        "spawn:set_save_all_protected(true)\n"
        // og.trunc keeps float-valued rows out of Lua's float formatting so
        // the expectation is exact on every platform.
        "og.log('ints', spawn:death_called(),\n"
        "               spawn:default_weapon(), spawn:cycle())\n"
        "og.log('floats', og.trunc(spawn:worldz()),\n"
        "                 og.trunc(spawn:fire_frequency()),\n"
        "                 og.trunc(spawn:speed_bonus()))\n"
        "og.log('bools', spawn:summoned(), spawn:save_all_protected())\n");

    ASSERT_EQ(3u, vm_log().size());
    EXPECT_EQ("ints\t1\t3\t2", vm_log()[0]);
    EXPECT_EQ("floats\t3\t4\t2", vm_log()[1]);
    EXPECT_EQ("bools\ttrue\ttrue", vm_log()[2]);

    // The setters landed on the real members, not on a Lua-side shadow.
    EXPECT_EQ(1, spawn->death_called());
    EXPECT_FLOAT_EQ(4.0f, spawn->fire_frequency());
    EXPECT_EQ(3, spawn->default_weapon());
    EXPECT_EQ(2, spawn->cycle());
    EXPECT_FLOAT_EQ(2.0f, spawn->speed_bonus());
    EXPECT_TRUE(spawn->summoned());
    EXPECT_TRUE(spawn->save_all_protected());
}

TEST_F(ScriptBindingTest, statistics_rows_round_trip_through_the_members)
{
    ASSERT_NE(nullptr, spawn->stats());
    spawn->stats()->set_controller(generator);

    run("spawn:s_set_max_magicpoints(40)\n"
        "spawn:s_set_armor(6)\n"
        "spawn:s_set_magic_per_round(3)\n"
        "spawn:s_set_heal_per_round(2)\n"
        "spawn:s_set_weapon_cost(9)\n"
        "spawn:s_set_frozen_delay(11)\n"
        "spawn:s_set_current_distance(21)\n"
        "spawn:s_set_last_distance(22)\n"
        "spawn:s_set_max_heal_delay(31)\n"
        "spawn:s_set_current_heal_delay(32)\n"
        "spawn:s_set_max_magic_delay(41)\n"
        "spawn:s_set_current_magic_delay(42)\n"
        "spawn:s_set_special_cost(1, 77)\n"
        "og.log('ints', spawn:s_weapon_cost(), spawn:s_frozen_delay(),\n"
        "               spawn:s_current_distance(), spawn:s_last_distance(),\n"
        "               spawn:s_max_heal_delay(), spawn:s_current_heal_delay(),\n"
        "               spawn:s_max_magic_delay(), spawn:s_current_magic_delay(),\n"
        "               spawn:s_special_cost(1))\n"
        "og.log('floats', og.trunc(spawn:s_max_magicpoints()),\n"
        "                 og.trunc(spawn:s_armor()),\n"
        "                 og.trunc(spawn:s_magic_per_round()),\n"
        "                 og.trunc(spawn:s_heal_per_round()))\n"
        // The controller row hands back a live handle to the controlling
        // walker, not a copy or a stale id.
        "og.log('controller', spawn:s_controller() == gen)\n");

    ASSERT_EQ(3u, vm_log().size());
    EXPECT_EQ("ints\t9\t11\t21\t22\t31\t32\t41\t42\t77", vm_log()[0]);
    EXPECT_EQ("floats\t40\t6\t3\t2", vm_log()[1]);
    EXPECT_EQ("controller\ttrue", vm_log()[2]);

    statistics* st = spawn->stats();
    ASSERT_NE(nullptr, st);
    EXPECT_FLOAT_EQ(40.0f, st->max_magicpoints());
    EXPECT_FLOAT_EQ(6.0f, st->armor());
    EXPECT_EQ(9, st->weapon_cost());
    EXPECT_EQ(77, st->special_cost(1));
}

TEST_F(ScriptBindingTest, special_cost_rows_reject_an_out_of_range_index)
{
    // The bounds check is the whole point of the pair: NUM_SPECIALS-sized
    // array, index straight from a pack script.
    register_pack_script(
        {"test.pack", "bind.lua",
         "og.register_hooks('generator', 'core:tent', {\n"
         "  customize_spawn = function(gen, spawn)\n"
         "    local ok = pcall(function() spawn:s_special_cost(-1) end)\n"
         "    og.log('get', ok)\n"
         "    ok = pcall(function() spawn:s_set_special_cost(99, 1) end)\n"
         "    og.log('set', ok)\n"
         "  end,\n})\n"});
    ASSERT_TRUE(hooks::generator_customize_spawn(0, generator, spawn));
    ASSERT_TRUE(world.scripts().host().errors().empty());
    ASSERT_EQ(2u, vm_log().size());
    EXPECT_EQ("get\tfalse", vm_log()[0]) << "negative index must raise";
    EXPECT_EQ("set\tfalse", vm_log()[1]) << "index past NUM_SPECIALS must raise";
}

TEST_F(ScriptBindingTest, guy_rows_round_trip_and_myguy_moves_between_walkers)
{
    spawn->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
    ASSERT_NE(nullptr, spawn->myguy);
    spawn->myguy->level = 4;

    run("spawn:g_set_strength(11)\n"
        "spawn:g_set_dexterity(12)\n"
        "spawn:g_set_constitution(13)\n"
        "spawn:g_set_intelligence(14)\n"
        "spawn:g_set_armor(15)\n"
        "spawn:g_set_total_hits(16)\n"
        "spawn:g_set_scen_hits(17)\n"
        "og.log('guy', spawn:g_strength(), spawn:g_dexterity(),\n"
        "              spawn:g_constitution(), spawn:g_intelligence(),\n"
        "              spawn:g_armor(), spawn:g_level(),\n"
        "              spawn:g_total_hits(), spawn:g_scen_hits())\n"
        // slime.lua's split path: the record follows the new body, and the
        // old one is left without one.
        "spawn:move_myguy_to(gen)\n"
        "og.log('moved', spawn:has_guy(), gen:has_guy())\n"
        "gen:clear_myguy()\n"
        "og.log('cleared', gen:has_guy())\n");

    ASSERT_EQ(3u, vm_log().size());
    EXPECT_EQ("guy\t11\t12\t13\t14\t15\t4\t16\t17", vm_log()[0]);
    EXPECT_EQ("moved\tfalse\ttrue", vm_log()[1]);
    EXPECT_EQ("cleared\tfalse", vm_log()[2]);
    EXPECT_EQ(nullptr, spawn->myguy);
    EXPECT_EQ(nullptr, generator->myguy);
}

TEST_F(ScriptBindingTest, world_query_rows_read_the_live_world)
{
    world.id = 91;
    world.game_ended = 0;

    // og.freeze_duration forwards arg 1 as level, arg 2 as constitution and
    // draws from THIS world's generator, so the oracle is the same call on a
    // twin seeded identically. The row runs FIRST in the chunk so no other
    // binding can move the stream underneath it.
    constexpr std::uint32_t kSeed = 0xF00Du;
    og::sim::SimRandom probe(kSeed);
    const std::int32_t want = compute_freeze_duration(10, 3, probe);
    world.rng_.state_ = kSeed;

    run("og.log('freeze', og.freeze_duration(10, 3))\n"
        "local w = og.add_weap_ob('weapon', 0)\n"
        "og.log('weap', w ~= nil, w:order() == og.C.ORDER_WEAPON)\n"
        "og.log('world', og.level_id(), og.level_tick(), og.game_ended())\n"
        "og.log('foes', og.remaining_foes(spawn))\n"
        // walker:collide(other) records the collision partner.
        "og.log('collide', spawn:collide(gen), spawn:collide_ob() == gen)\n"
        "og.log('alive', og.is_alive(spawn), tostring(spawn))\n");

    ASSERT_EQ(6u, vm_log().size());
    EXPECT_EQ("freeze\t" + std::to_string(want), vm_log()[0])
        << "the binding must forward (level, constitution) in that order and "
           "draw from the world's own generator";
    EXPECT_EQ("weap\ttrue\ttrue", vm_log()[1]);
    EXPECT_EQ("world\t91\t0\tfalse", vm_log()[2]);
    // The binding must forward to GameWorld::remaining_foes for THIS walker.
    EXPECT_EQ("foes\t" + std::to_string(world.remaining_foes(spawn)),
              vm_log()[3]);
    EXPECT_EQ("collide\ttrue\ttrue", vm_log()[4]);
    EXPECT_EQ("alive\ttrue\tentity#" + std::to_string(spawn->entity_id()),
              vm_log()[5])
        << "__tostring must be address-free (entity id, never a pointer)";
    EXPECT_EQ(generator, spawn->collide_ob());
}

TEST_F(ScriptBindingTest, host_is_reachable_through_a_const_world_scripts)
{
    run("og.log('hello')\n");
    const og::script::WorldScripts& scripts = world.scripts();
    EXPECT_TRUE(scripts.host().errors().empty());
    ASSERT_EQ(1u, scripts.host().log().size());
    EXPECT_EQ("hello", scripts.host().log()[0]);
}

// ---------------------------------------------------------------------------
// Unclaimed families, the register_hooks error vocabulary, and level_up's
// guy argument.
// ---------------------------------------------------------------------------

// A walker can carry a family byte no installed pack claims — a level saved
// against a mod that is no longer mounted is the ordinary way it happens, and
// `family()` is a signed char so every wire id past 127 reads back negative
// too. get_*_family_descriptor answers nullptr for all of those, and what a
// player must see is an inert entity: it does nothing, and nothing reports a
// SCRIPT failure for it (an absent mod is not a broken script).
TEST_F(ScriptHooksTest, an_unclaimed_family_has_no_behavior)
{
    // Everything a pack could claim is installed by the binary's main();
    // the top mod slot is claimed by nothing.
    constexpr int kUnclaimed = NUM_FAMILY_SLOTS - 1;
    const FamilyDescriptor* none = get_family_descriptor(kUnclaimed);
    const WeaponFamilyDescriptor* no_weapon =
        get_weapon_family_descriptor(kUnclaimed);
    const EffectFamilyDescriptor* no_effect =
        get_effect_family_descriptor(kUnclaimed);
    const TreasureFamilyDescriptor* no_treasure =
        get_treasure_family_descriptor(kUnclaimed);
    ASSERT_EQ(nullptr, none);
    ASSERT_EQ(nullptr, no_weapon);
    ASSERT_EQ(nullptr, no_effect);
    ASSERT_EQ(nullptr, no_treasure);

    hooks::reset_hook_failures();

    // The optional-returning half: "nothing answered", not "answered false".
    EXPECT_FALSE(hooks::do_special(none, nullptr).has_value());
    EXPECT_FALSE(hooks::check_special_ai(none, nullptr).has_value());
    EXPECT_FALSE(hooks::on_death(none, nullptr).has_value());
    EXPECT_FALSE(hooks::on_fire_weapon(none, nullptr, nullptr).has_value());
    EXPECT_FALSE(hooks::handle_teleport(none, nullptr).has_value());
    EXPECT_FALSE(hooks::on_ani_complete(none, nullptr).has_value());
    EXPECT_FALSE(hooks::weapon_on_death(no_weapon, nullptr).has_value());
    EXPECT_FALSE(hooks::weapon_on_animate(no_weapon, nullptr).has_value());
    EXPECT_FALSE(hooks::effect_on_act(no_effect, nullptr).has_value());
    EXPECT_FALSE(hooks::effect_on_death(no_effect, nullptr).has_value());
    EXPECT_FALSE(
        hooks::treasure_on_eat(no_treasure, nullptr, nullptr).has_value());

    // The bool-returning half: "no handler ran".
    EXPECT_FALSE(hooks::hit_response(none, nullptr, nullptr));
    EXPECT_FALSE(hooks::set_difficulty(none, nullptr, 3));
    EXPECT_FALSE(hooks::level_up(none, nullptr, 1));
    EXPECT_FALSE(hooks::on_act_living(none, nullptr));
    EXPECT_FALSE(hooks::on_act_override(none, nullptr));
    EXPECT_FALSE(hooks::on_shoved(none, nullptr));
    EXPECT_FALSE(hooks::on_create(none, nullptr));
    EXPECT_FALSE(hooks::customize_weapon(none, nullptr, nullptr));
    EXPECT_FALSE(hooks::on_melee_hit(none, nullptr, nullptr));
    EXPECT_FALSE(hooks::weapon_on_hit_target(no_weapon, nullptr, nullptr,
                                             nullptr));

    // An unclaimed family is not a script failure: nothing is latched for a
    // test or a log to blame a pack for.
    EXPECT_EQ(0u, hooks::hook_failures().count);
    EXPECT_TRUE(hooks::hook_failures().where.empty());

    // Control: the SAME calls against a claimed family with a registered Lua
    // hook are answered. Without this arm every expectation above is one an
    // empty dispatcher would also satisfy.
    register_pack_script(
        {"test.pack", "claimed.lua",
         "og.register_hooks('living', 'core:soldier', {\n"
         "  do_special = function(self) return true end,\n"
         "  on_shoved = function(self) end,\n"
         "})\n"
         "og.register_hooks('weapon', 'core:knife', {\n"
         "  on_death = function(self) return true end,\n"
         "})\n"
         "og.register_hooks('fx', 'core:boomerang', {\n"
         "  on_act = function(self) return true end,\n"
         "})\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_TRUE(ws.host().errors().empty()) << ws.host().errors().front().message;

    const FamilyDescriptor* soldier = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, soldier);
    const auto answered = hooks::do_special(soldier, nullptr);
    ASSERT_TRUE(answered.has_value());
    EXPECT_TRUE(*answered);
    EXPECT_TRUE(hooks::on_shoved(soldier, nullptr));

    const WeaponFamilyDescriptor* knife =
        get_weapon_family_descriptor(FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    const auto knife_death = hooks::weapon_on_death(knife, nullptr);
    ASSERT_TRUE(knife_death.has_value());
    EXPECT_TRUE(*knife_death);

    const EffectFamilyDescriptor* boomerang =
        get_effect_family_descriptor(FAMILY_BOOMERANG);
    ASSERT_NE(nullptr, boomerang);
    const auto fx_act = hooks::effect_on_act(boomerang, nullptr);
    ASSERT_TRUE(fx_act.has_value());
    EXPECT_TRUE(*fx_act);

    EXPECT_EQ(0u, hooks::hook_failures().count);
}

// Every way a pack can spell og.register_hooks wrong, and the exact sentence
// the pack author reads for each. A refused call must register NOTHING: a
// half-applied hook table is a family whose behavior depends on key order.
TEST_F(ScriptHooksTest, register_hooks_load_error_vocabulary)
{
    register_pack_script({"test.pack", "a.lua",
                          "og.register_hooks('lifing', 'core:soldier', "
                          "{ on_death = function() return true end })\n"});
    register_pack_script({"test.pack", "b.lua",
                          "og.register_hooks('living', 'core:soldier', "
                          "{ [7] = function() return true end })\n"});
    register_pack_script({"test.pack", "c.lua",
                          "og.register_hooks('living', 'core:soldier', "
                          "{ do_special = 5 })\n"});
    register_pack_script({"test.pack", "d.lua",
                          "og.register_hooks('living', 'core:soldier', "
                          "{ specials = 5 })\n"});
    register_pack_script({"test.pack", "e.lua",
                          "og.register_hooks('living', 'core:soldier', {})\n"});

    WorldScripts& ws = active_world_scripts();
    const std::vector<ScriptError>& errs = ws.host().errors();
    ASSERT_EQ(5u, errs.size()) << "one load error per refused call";
    EXPECT_NE(std::string::npos,
              errs[0].message.find(
                  "og.register_hooks: unknown order 'lifing'"))
        << errs[0].message;
    EXPECT_NE(std::string::npos,
              errs[1].message.find(
                  "a hook table's keys are hook names (got a number key for "
                  "living 'core:soldier')"))
        << errs[1].message;
    EXPECT_NE(std::string::npos,
              errs[2].message.find(
                  "og.register_hooks: 'do_special' must be a function"))
        << errs[2].message;
    EXPECT_NE(std::string::npos,
              errs[3].message.find(
                  "og.register_hooks: 'specials' must be a table"))
        << errs[3].message;
    EXPECT_NE(std::string::npos,
              errs[4].message.find(
                  "og.register_hooks: no valid hooks for living "
                  "'core:soldier' (check names)"))
        << errs[4].message;

    // Nothing survived any of the five: the family is exactly as unclaimed
    // as it was before the pack loaded.
    EXPECT_FALSE(ws.has_hook(Order::Living, FAMILY_SOLDIER,
                             FamilyHook::DoSpecial));
    EXPECT_FALSE(ws.has_hook(Order::Living, FAMILY_SOLDIER,
                             FamilyHook::OnDeath));
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    EXPECT_FALSE(hooks::do_special(fd, nullptr).has_value());
    EXPECT_FALSE(hooks::on_death(fd, nullptr).has_value());

    // Control: the sixth spelling is the correct one, and it registers.
    register_pack_script({"test.pack", "f.lua",
                          "og.register_hooks('living', 'core:soldier', "
                          "{ do_special = function() return true end })\n"});
    WorldScripts& rebuilt = active_world_scripts();
    EXPECT_TRUE(rebuilt.has_hook(Order::Living, FAMILY_SOLDIER,
                                 FamilyHook::DoSpecial));
    const auto answered =
        hooks::do_special(get_family_descriptor(FAMILY_SOLDIER), nullptr);
    ASSERT_TRUE(answered.has_value());
    EXPECT_TRUE(*answered);
}

// on_melee_hit is dispatched from the melee path with (self, target). It
// reports "a handler ran" — and when the handler errors it must report the
// opposite, with the failure latched under this hook's own name so a test or
// a log names the right hook.
TEST_F(ScriptHooksTest, on_melee_hit_reports_ran_and_latches_its_own_failures)
{
    register_pack_script(
        {"test.pack", "melee.lua",
         "og.register_hooks('living', 'core:soldier', {\n"
         "  on_melee_hit = function(self, target)\n"
         "    og.log('melee', self == nil, target == nil)\n"
         "  end,\n"
         "})\n"
         "og.register_hooks('living', 'core:orc', {\n"
         "  on_melee_hit = function(self, target) error('claws') end,\n"
         "})\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_TRUE(ws.host().errors().empty())
        << ws.host().errors().front().message;
    hooks::reset_hook_failures();

    const FamilyDescriptor* soldier = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, soldier);
    EXPECT_TRUE(hooks::on_melee_hit(soldier, nullptr, nullptr));
    ASSERT_FALSE(ws.host().log().empty());
    EXPECT_EQ("melee\ttrue\ttrue", ws.host().log().back());
    EXPECT_EQ(0u, hooks::hook_failures().count);

    const FamilyDescriptor* orc = get_family_descriptor(FAMILY_ORC);
    ASSERT_NE(nullptr, orc);
    EXPECT_FALSE(hooks::on_melee_hit(orc, nullptr, nullptr))
        << "an erroring hook counts as absent for that dispatch";
    EXPECT_EQ(1u, hooks::hook_failures().count);
    EXPECT_EQ("hook:on_melee_hit", hooks::hook_failures().where);
    EXPECT_NE(std::string::npos,
              hooks::hook_failures().message.find("claws"));
}

// A guy handle is dispatch-scoped: level_up hands the script the promoted
// fighter's record for the duration of the call and no longer. A hook that
// stashes it and reads it on the NEXT promotion must be told so by name
// instead of reading a freed record.
TEST_F(ScriptHooksTest, level_up_guy_handle_is_dispatch_scoped)
{
    register_pack_script(
        {"test.pack", "levelup.lua",
         "local stashed = nil\n"
         "og.register_hooks('living', 'core:soldier', {\n"
         "  level_up = function(g, diff)\n"
         "    og.log('guy', g == nil and 'nil' or 'live', diff)\n"
         "    if stashed ~= nil then stashed:g_level() end\n"
         "    stashed = g\n"
         "  end,\n"
         "})\n"});
    WorldScripts& ws = active_world_scripts();
    ASSERT_TRUE(ws.host().errors().empty())
        << ws.host().errors().front().message;
    const FamilyDescriptor* fd = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, fd);
    hooks::reset_hook_failures();

    // A live record on the first dispatch; the second dispatch reads the
    // stashed handle from the first and is refused by name.
    guy promoted(FAMILY_SOLDIER);
    EXPECT_TRUE(hooks::level_up(fd, &promoted, 1));
    ASSERT_FALSE(ws.host().log().empty());
    EXPECT_EQ("guy\tlive\t1", ws.host().log().back());
    EXPECT_EQ(0u, hooks::hook_failures().count);

    EXPECT_FALSE(hooks::level_up(fd, &promoted, 2))
        << "reading a stale guy handle must fail the dispatch";
    EXPECT_EQ(1u, hooks::hook_failures().count);
    EXPECT_EQ("hook:level_up", hooks::hook_failures().where);
    EXPECT_NE(std::string::npos,
              hooks::hook_failures().message.find("stale guy handle"));
}

// ---------------------------------------------------------------------------
// The bind pass refuses an id-less og.family. The declaration pass already
// refuses one, so the only way a chunk reaches the bind pass without an id is
// by answering the two passes differently: og.family_id is a deferred,
// userdata placeholder while declaring and a plain number when binding
// (test_classpack_lua_decl.cpp, family_id_defers_during_a_declaration), and
// a chunk can branch on that. The bind pass then names the missing id with
// the declaration pass's own diagnostic instead of binding into a void.
// ---------------------------------------------------------------------------

namespace {

std::string bind_errors_after_install(const std::string& pack,
                                      const std::string& chunk,
                                      std::size_t* declared)
{
    og::data::ClasspackData data;
    register_pack_family_chunk({pack, pack + "/families/shifty.lua", chunk});
    const DeclareResult declared_result = declare_pack_families(pack, data);
    EXPECT_TRUE(declared_result.ok) << declared_result.error;
    *declared = data.living.size();
    EXPECT_EQ(1, og::resources::install_classpack_data(std::move(data)));
    // The chunk stays registered: the world VM replays it for behavior.
    GameWorld world(12);
    std::string all;
    for (const ScriptError& e : world.scripts().host().errors()) {
        all += e.message;
        all += '\n';
    }
    return all;
}

}  // namespace

TEST_F(ScriptHooksTest, bind_pass_refuses_a_declaration_that_drops_its_id)
{
    std::size_t declared = 0;
    const std::string errors = bind_errors_after_install(
        "fdshifty",
        "local declaring =\n"
        "  type(og.family_id('living', 'core:soldier')) == 'userdata'\n"
        "og.family('living', { id = declaring and 'fdshifty:shifty' or nil,\n"
        "                      name = 'SHIFTY' })\n",
        &declared);
    EXPECT_EQ(1u, declared) << "the declaration pass saw the id";
    EXPECT_NE(std::string::npos,
              errors.find("og.family living: a declaration needs an id "
                          "(id = \"<pack>:<family>\")"))
        << "the bind pass must name the dropped id; errors: " << errors;
}

// Control: the same chunk shape with the id in both passes binds clean.
TEST_F(ScriptHooksTest, bind_pass_accepts_a_declaration_that_keeps_its_id)
{
    std::size_t declared = 0;
    const std::string errors = bind_errors_after_install(
        "fdsteady",
        "local declaring =\n"
        "  type(og.family_id('living', 'core:soldier')) == 'userdata'\n"
        "og.family('living', { id = 'fdsteady:shifty', name = 'SHIFTY' })\n",
        &declared);
    EXPECT_EQ(1u, declared);
    EXPECT_EQ("", errors) << "a stable id binds without a load error";
}

// ---------------------------------------------------------------------------
// The bind pass refuses a specials list the declaration pass never saw. The
// same placeholder branch that can drop a declaration's id can hand the bind
// pass a different specials list; an entry the bind pass cannot join to a
// declared special (no id, or not a table at all) used to be skipped without
// a word, so the pack installed and the special simply had no cast at play
// time. It now fails the load naming the chunk (the position prefix), the
// family and the entry. Control: the same shape answering both passes alike
// binds its cast onto the declared slot.
// ---------------------------------------------------------------------------

namespace {

struct SpecialsBind {
    std::size_t declared = 0;
    // Every load error's first line (the stored message continues with a
    // Lua traceback), one per entry.
    std::string errors;
    bool cast_bound = false;
    bool ai_bound = false;
    std::string slot1_id;
    bool slot2_empty = false;
};

// `bind_list` is the Lua expression the BIND pass hands og.family as
// `specials`; the declaration pass always sees the one well-formed entry.
SpecialsBind bind_specials_after_install(const std::string& pack,
                                         const std::string& bind_list)
{
    const std::string chunk =
        "local declaring =\n"
        "  type(og.family_id('living', 'core:soldier')) == 'userdata'\n"
        "local function zap(self)\n"
        "  return true\n"
        "end\n"
        "local list = " + bind_list + "\n"
        "if declaring then\n"
        "  list = { { id = 'zap', name = 'ZAP', mp_cost = 5, cast = zap } }\n"
        "end\n"
        "og.family('living', { id = '" + pack + ":shifty', name = 'SHIFTY',\n"
        "                      specials = list })\n";
    SpecialsBind out;
    og::data::ClasspackData data;
    register_pack_family_chunk({pack, pack + "/families/shifty.lua", chunk});
    const DeclareResult declared_result = declare_pack_families(pack, data);
    EXPECT_TRUE(declared_result.ok) << declared_result.error;
    out.declared = data.living.size();
    EXPECT_EQ(1, og::resources::install_classpack_data(std::move(data)));
    const int family_id = og::families::resolve_family_string_id(
        Order::Living, (pack + ":shifty").c_str());
    EXPECT_GE(family_id, 0) << "the data half installs either way";
    const FamilyDescriptor* fd = get_family_descriptor(family_id);
    if (fd != nullptr) {
        out.slot1_id = fd->special_ids[1] != nullptr ? fd->special_ids[1] : "";
        out.slot2_empty = fd->special_ids[2] == nullptr;
    }
    GameWorld world(12);
    for (const ScriptError& e : world.scripts().host().errors()) {
        out.errors += e.message.substr(0, e.message.find('\n'));
        out.errors += '\n';
    }
    out.cast_bound = world.scripts().has_hook(Order::Living, family_id,
                                              FamilyHook::DoSpecial);
    out.ai_bound = world.scripts().has_hook(Order::Living, family_id,
                                            FamilyHook::CheckSpecialAi);
    return out;
}

constexpr const char* kSpecialsDivergence =
    "[string \"fdspec%s/families/shifty.lua\"]:10: og.family living "
    "'fdspec%s:shifty': "
    "specials entry 1 has no id in the bind pass — the declaration pass "
    "never saw this specials list, so the chunk declares different "
    "specials in its two passes\n";

std::string divergence_message(const char* pack_suffix)
{
    char buf[512];
    std::snprintf(buf, sizeof buf, kSpecialsDivergence, pack_suffix,
                  pack_suffix);
    return buf;
}

}  // namespace

TEST_F(ScriptHooksTest, bind_pass_refuses_a_specials_entry_that_drops_its_id)
{
    const SpecialsBind r = bind_specials_after_install(
        "fdspecnoid",
        "{ { name = 'ZAP', mp_cost = 5, cast = zap } }");
    EXPECT_EQ(1u, r.declared) << "the declaration pass saw the special";
    EXPECT_EQ("zap", r.slot1_id) << "the data half installed slot 1";
    EXPECT_EQ(divergence_message("noid"), r.errors)
        << "the bind pass must name the divergent specials entry";
    EXPECT_FALSE(r.cast_bound) << "no cast may bind from a refused list";
    EXPECT_FALSE(r.ai_bound);
}

TEST_F(ScriptHooksTest, bind_pass_refuses_a_specials_entry_that_is_no_table)
{
    const SpecialsBind r = bind_specials_after_install("fdspecbare",
                                                       "{ 'zap' }");
    EXPECT_EQ(1u, r.declared);
    EXPECT_EQ("zap", r.slot1_id);
    EXPECT_EQ(divergence_message("bare"), r.errors)
        << "a bare string is not a declared special either";
    EXPECT_FALSE(r.cast_bound);
    EXPECT_FALSE(r.ai_bound);
}

// Control: both passes hand og.family the same list, so the cast binds onto
// the one declared slot and nothing else is declared.
TEST_F(ScriptHooksTest, bind_pass_binds_a_specials_list_both_passes_agree_on)
{
    const SpecialsBind r = bind_specials_after_install(
        "fdspecsame",
        "{ { id = 'zap', name = 'ZAP', mp_cost = 5, cast = zap } }");
    EXPECT_EQ(1u, r.declared);
    EXPECT_EQ("zap", r.slot1_id);
    EXPECT_TRUE(r.slot2_empty) << "exactly one special was declared";
    EXPECT_EQ("", r.errors) << "an agreeing specials list binds clean";
    EXPECT_TRUE(r.cast_bound) << "the zap cast must bind";
    EXPECT_FALSE(r.ai_bound) << "no entry declared an ai";
}

// ---------------------------------------------------------------------------
// A pack written while a level could hold stacked floors may declare a
// weapon's cylinder height (`sizez`) and whether it drops through floors
// (`can_drop_floors`). Levels have no floors now: the two keys are still
// accepted, so such a pack loads, and nothing reads them, so the weapon the
// pack installs is the weapon it installs without them, field for field.
// Break: drop "sizez" from the weapon's accepted keys in family_decl.cpp
// (the declaration is refused as an unknown key: red).
// ---------------------------------------------------------------------------

TEST_F(ScriptHooksTest, a_weapon_declaring_the_retired_height_keys_loads_and_they_change_nothing)
{
    const auto install = [](const std::string& keys) {
        init_all_registries();
        og::data::ClasspackData data;
        register_pack_family_chunk(
            {"gldz", "gldz/families/oldbolt.lua",
             "og.family('weapon', { id = 'gldz:oldbolt', name = 'OLDBOLT'" + keys + " })\n"});
        const DeclareResult declared = declare_pack_families("gldz", data);
        clear_pack_family_chunks();
        EXPECT_TRUE(declared.ok) << declared.error;
        EXPECT_EQ(1u, data.weapons.size());
        EXPECT_EQ(1, og::resources::install_classpack_data(std::move(data)));
        EXPECT_GE(og::families::resolve_family_string_id(Order::Weapon, "gldz:oldbolt"), 0)
            << "the pack weapon must be installed";
        return og::testing::dump_installed_families();
    };

    const std::string with_keys = install(",\n  sizez = 12, can_drop_floors = true");
    ASSERT_FALSE(HasFailure()) << "a pack declaring the retired keys loads";
    const std::string without_keys = install("");
    ASSERT_FALSE(HasFailure());
    ASSERT_NE(std::string::npos, with_keys.find("OLDBOLT"))
        << "the dump holds the pack weapon, so the comparison below sees it";
    EXPECT_EQ(without_keys, with_keys)
        << "the retired keys change nothing in the installed registry";
}
