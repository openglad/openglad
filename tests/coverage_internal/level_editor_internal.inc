#include <SDL3/SDL.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>

void level_picker_testing_input_reset();
void level_picker_testing_click(int x, int y);
std::uint64_t level_picker_testing_entered_count();
std::uint64_t level_picker_testing_action_count();
std::vector<std::string>& level_editor_testing_prompt_queue_ref();
void picker_testing_yes_or_no_queue_clear();
int picker_testing_yes_or_no_queue_remaining();

namespace
{
bool level_editor_wait_for_counter(std::uint64_t (*counter)(),
                                   std::uint64_t baseline)
{
    const std::uint64_t deadline =
        static_cast<std::uint64_t>(og::input_native::ticks_ms()) + 5000u;
    while (counter() <= baseline)
    {
        if (static_cast<std::uint64_t>(og::input_native::ticks_ms()) >= deadline)
        {
            level_picker_testing_click(-1, -1);
            return false;
        }
        og::input_native::sleep_ms(1);
    }
    return true;
}

bool level_editor_click_picker_action(int x, int y)
{
    const std::uint64_t action_before =
        level_picker_testing_action_count();
    level_picker_testing_click(x, y);
    return level_editor_wait_for_counter(
        level_picker_testing_action_count, action_before);
}

struct LevelEditorDialogDismissState
{
    std::atomic<bool> stop{false};
};

bool level_editor_push_dialog_dismissal_event()
{
    SDL_Event down{};
    down.type = SDL_EVENT_KEY_DOWN;
    down.key.key = SDLK_SPACE;
    down.key.down = true;
    if (!SDL_PushEvent(&down))
        return false;

    SDL_Event up = down;
    up.type = SDL_EVENT_KEY_UP;
    up.key.down = false;
    return SDL_PushEvent(&up);
}

int level_editor_stream_dialog_dismissal_events(
    LevelEditorDialogDismissState& state)
{
    // timed_dialog() clears pre-existing input. Keep producing real key events
    // until the main thread reports that the blocking action returned, so a
    // scheduler pause cannot let the complete train arrive before that clear.
    // The generous deadline remains a harness fail-safe; timed_dialog itself
    // has a three-second product timeout once entered.
    const std::uint64_t deadline =
        static_cast<std::uint64_t>(og::input_native::ticks_ms()) + 30000u;
    while (!state.stop.load(std::memory_order_acquire))
    {
        if (static_cast<std::uint64_t>(og::input_native::ticks_ms()) >= deadline)
            return 1;
        if (!level_editor_push_dialog_dismissal_event())
            return 1;
        og::input_native::sleep_ms(5);
    }
    return 0;
}

void level_editor_clear_dialog_dismissal_events()
{
    SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);
    clear_keyboard();
    clear_key_press_event();
    clear_text_input_event();
}

int level_editor_picker_driver(void* data)
{
    auto* state = static_cast<LevelEditorDialogDismissState*>(data);
    og::runtime::ensure_thread_session();
    bool ok = level_editor_wait_for_counter(
        level_picker_testing_entered_count, 0);
    if (ok)
        ok = level_editor_click_picker_action(225, 15);
    if (!ok || state == nullptr)
        return 1;
    return level_editor_stream_dialog_dismissal_events(*state);
}

int level_editor_dialog_dismiss_driver(void* data)
{
    auto* state = static_cast<LevelEditorDialogDismissState*>(data);
    og::runtime::ensure_thread_session();
    if (state == nullptr)
        return 1;
    return level_editor_stream_dialog_dismissal_events(*state);
}

// A dismiss stream that stays silent until a timed_dialog has announced itself
// open. Flows that pass through the campaign browser need this: a SPACE that
// arrived while the browser was up could activate its highlighted button. The
// driver answers 1 when no dialog ever opened before the main thread stopped
// it, so a flow can also prove that no dialog was shown.
struct LevelEditorGatedDismissState
{
    LevelEditorDialogDismissState dismiss;
};

int level_editor_gated_dismiss_driver(void* data)
{
    auto* gated = static_cast<LevelEditorGatedDismissState*>(data);
    og::runtime::ensure_thread_session();
    if (gated == nullptr)
        return 1;
    const std::uint64_t deadline =
        static_cast<std::uint64_t>(og::input_native::ticks_ms()) + 30000u;
    while (!trace_contains("dialog", "timed_dialog_open"))
    {
        if (gated->dismiss.stop.load(std::memory_order_acquire))
            return 1;
        if (static_cast<std::uint64_t>(og::input_native::ticks_ms()) >= deadline)
            return 1;
        og::input_native::sleep_ms(1);
    }
    return level_editor_stream_dialog_dismissal_events(gated->dismiss);
}

class LevelEditorTestingThread
{
public:
    LevelEditorTestingThread(
        SDL_Thread* thread, LevelEditorDialogDismissState& state)
        : thread_(thread), state_(state) {}

    ~LevelEditorTestingThread()
    {
        (void)stop_and_join();
    }

    bool valid() const { return thread_ != nullptr; }

    int stop_and_join()
    {
        state_.stop.store(true, std::memory_order_release);
        if (thread_ == nullptr)
            return result_;
        SDL_WaitThread(thread_, &result_);
        thread_ = nullptr;
        return result_;
    }

private:
    SDL_Thread* thread_;
    LevelEditorDialogDismissState& state_;
    int result_ = 1;
};

class LevelEditorTestingStateGuard
{
public:
    LevelEditorTestingStateGuard()
        : state_(eds()), saved_state_(state_), mouse_(query_mouse_no_poll()),
          saved_mouse_(mouse_)
    {
        trace_clear();
    }

    ~LevelEditorTestingStateGuard()
    {
        state_ = std::move(saved_state_);
        mouse_ = saved_mouse_;
        trace_clear();
    }

private:
    LevelEditorState& state_;
    LevelEditorState saved_state_;
    MouseState& mouse_;
    MouseState saved_mouse_;
};

class LevelEditorTestingMountGuard
{
public:
    LevelEditorTestingMountGuard() : initially_mounted_(get_mounted_campaign()) {}

    ~LevelEditorTestingMountGuard()
    {
        if (get_mounted_campaign() != initially_mounted_)
            (void)switch_to(initially_mounted_);
    }

    bool switch_to(const std::string& campaign_id)
    {
        const std::string mounted = get_mounted_campaign();
        if (mounted == campaign_id)
            return true;

        CampaignPackageIoError error = CampaignPackageIoError::None;
        if (campaign_id.empty())
        {
            if (!mounted.empty())
                error = unmount_campaign_package_with_error(mounted);
        }
        else
        {
            // mount_campaign_package_with_error performs the checked switch
            // from a different currently mounted package itself.
            error = mount_campaign_package_with_error(campaign_id);
        }
        return error == CampaignPackageIoError::None &&
               get_mounted_campaign() == campaign_id;
    }

    bool restore() { return switch_to(initially_mounted_); }
    const std::string& initially_mounted() const { return initially_mounted_; }

private:
    std::string initially_mounted_;
};

class LevelEditorTestingKeyGuard
{
public:
    LevelEditorTestingKeyGuard()
        : session_(*og::runtime::current_session),
          saved_keystates_(session_.keystates_)
    {
        keys_.fill(false);
        session_.keystates_ = keys_.data();
    }

    ~LevelEditorTestingKeyGuard()
    {
        session_.keystates_ = saved_keystates_;
    }

    void set(int key, bool down)
    {
        if (key >= 0 && key < static_cast<int>(keys_.size()))
            keys_[static_cast<std::size_t>(key)] = down;
    }

private:
    og::runtime::SessionState& session_;
    const bool* saved_keystates_;
    std::array<bool, SDL_SCANCODE_COUNT> keys_{};
};

class LevelEditorTestingPromptGuard
{
public:
    LevelEditorTestingPromptGuard()
        : queue_(level_editor_testing_prompt_queue_ref()), saved_(queue_)
    {
        queue_.clear();
    }

    ~LevelEditorTestingPromptGuard()
    {
        queue_ = std::move(saved_);
    }

private:
    std::vector<std::string>& queue_;
    std::vector<std::string> saved_;
};

class LevelEditorTestingYesNoGuard
{
public:
    LevelEditorTestingYesNoGuard()
    {
        picker_testing_yes_or_no_queue_clear();
    }

    ~LevelEditorTestingYesNoGuard()
    {
        picker_testing_yes_or_no_queue_clear();
    }
};

class LevelEditorTestingMouseEventGuard
{
public:
    LevelEditorTestingMouseEventGuard()
    {
        SDL_FlushEvents(
            SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP);
    }

    ~LevelEditorTestingMouseEventGuard()
    {
        SDL_FlushEvents(
            SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP);
    }
};
} // namespace

int level_editor_test_mouse_release_workflows()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor internal check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorTestingKeyGuard key_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingMouseEventGuard mouse_event_guard;

    check(mount_guard.switch_to("gladiator"));
    LevelEditorData data;
    check(data.loadCampaign("gladiator"));
    check(data.loadLevel(1));
    data.level->delete_objects();
    data.level->create_new_grid();
    data.level->set_draw_pos(0, 0);
    eds().current_level = 0;
    eds().rowsdown = 0;
    eds().decor_mode = false;
    backgrounds().assign(
        kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    object_pane().clear();
    object_pane().push_back({Order::Living, FAMILY_SOLDIER});

    screen* scr = og::runtime::current_session->myscreen_;
    check(scr != nullptr && scr->viewob[0] != nullptr);
    if (scr != nullptr && scr->viewob[0] != nullptr)
    {
        MouseState& mouse = query_mouse_no_poll();
        data.myradar.start(data.level.get());
        const auto queue_left_release = [&mouse](int x, int y) {
            mouse.x = static_cast<float>(x);
            mouse.y = static_cast<float>(y);
            mouse.left = true;
            SDL_Event release{};
            release.type = SDL_EVENT_MOUSE_BUTTON_UP;
            release.button.button = SDL_BUTTON_LEFT;
            release.button.down = false;
            release.button.x = static_cast<float>(x);
            release.button.y = static_cast<float>(y);
            const bool queued = SDL_PushEvent(&release);
            if (!queued)
                mouse.left = false;
            return queued;
        };

        // The menu helpers wait for a genuine release before acting. Queue
        // that release and assert each helper's distinct menu contract.
        SimpleButton release_button("Release", 180, 150, 40, 12);
        std::list<std::pair<SimpleButton*, std::set<SimpleButton*>>>
            release_menu;
        const bool submenu_release_queued = queue_left_release(181, 151);
        check(submenu_release_queued);
        if (submenu_release_queued)
        {
            check(activate_sub_menu_button(
                181, 151, release_menu, release_button, true));
            check(!mouse.left);
        }

        data.current_menu.push_back(
            std::make_pair(
                &release_button, std::set<SimpleButton*>{&release_button}));
        const bool choice_release_queued = queue_left_release(181, 151);
        check(choice_release_queued);
        if (choice_release_queued)
        {
            check(activate_menu_choice(
                181, 151, data, release_button, true));
            check(!mouse.left);
            check(data.current_menu.empty());
        }
        else
            data.current_menu.clear();

        data.current_menu.push_back(
            std::make_pair(
                &release_button, std::set<SimpleButton*>{&release_button}));
        const bool toggle_release_queued = queue_left_release(181, 151);
        check(toggle_release_queued);
        if (toggle_release_queued)
        {
            check(activate_menu_toggle_choice(
                181, 151, data, release_button, true));
            check(!mouse.left);
            check(data.current_menu.size() == 1);
        }
        data.current_menu.clear();

        const int world_x = GRID_SIZE * 8;
        const int world_y = GRID_SIZE * 8;
        const int screen_x =
            world_x - data.level->level_visuals().topx + scr->viewob[0]->xloc;
        const int screen_y =
            world_y - data.level->level_visuals().topy + scr->viewob[0]->yloc;
        bool done = false;

        walker* target =
            data.level->add_ob(Order::Living, FAMILY_ORC);
        check(target != nullptr);
        if (target != nullptr)
        {
            target->setxy(world_x, world_y);
            target->set_team_num(3);
            target->stats()->set_level(4);
            target->stats()->name = "Before release rename";
            const std::size_t original_count =
                data.level->world().oblist.size();

            // The R+click workflow renames the exact collided object and
            // removes its temporary collision probe.
            level_editor_testing_prompt_queue_push("After release rename");
            key_guard.set(KEYSTATE_r, true);
            eds().levelchanged = 0;
            data.mode = Mode::Select;
            data.object_brush.snap_to_grid = true;
            data.mouse_up(
                screen_x, screen_y, screen_x, screen_y, done);
            key_guard.set(KEYSTATE_r, false);
            check(data.level->world().oblist.size() == original_count);
            const bool target_present_after_rename = std::any_of(
                data.level->world().oblist.begin(),
                data.level->world().oblist.end(),
                [target](const auto& candidate) {
                    return candidate.get() == target;
                });
            check(target_present_after_rename);
            if (target_present_after_rename)
            {
                check(target->stats()->name == "After release rename");
                check(eds().levelchanged == 1);
                if (!data.level->world().oblist.empty())
                    check(data.level->world().oblist.front().get() == target);

                // Ctrl+click toggles the same object by identity/geometry:
                // selected -> absent -> selected, without touching the world.
                data.selection.clear();
                data.selection.push_back(SelectionInfo(target));
                key_guard.set(KEYSTATE_LCTRL, true);
                data.mouse_up(
                    screen_x, screen_y, screen_x, screen_y, done);
                check(data.selection.empty());
                check(data.level->world().oblist.size() == original_count);
                data.mouse_up(
                    screen_x, screen_y, screen_x, screen_y, done);
                check(data.selection.size() == 1);
                if (!data.selection.empty())
                {
                    check(data.selection.front().target == target);
                    check(data.selection.front().valid);
                }
                key_guard.set(KEYSTATE_LCTRL, false);

                // A plain click (no Ctrl) replaces the whole selection with
                // exactly the clicked object: Ctrl+click a second object to
                // grow the selection to two, then plain-click the target.
                walker* other =
                    data.level->add_ob(Order::Living, FAMILY_SOLDIER);
                check(other != nullptr);
                if (other != nullptr)
                {
                    const int other_world_x = GRID_SIZE * 14;
                    const int other_world_y = GRID_SIZE * 8;
                    other->setxy(other_world_x, other_world_y);
                    const int other_screen_x = other_world_x -
                        data.level->level_visuals().topx +
                        scr->viewob[0]->xloc;
                    const int other_screen_y = other_world_y -
                        data.level->level_visuals().topy +
                        scr->viewob[0]->yloc;
                    key_guard.set(KEYSTATE_LCTRL, true);
                    data.mouse_up(other_screen_x, other_screen_y,
                                  other_screen_x, other_screen_y, done);
                    key_guard.set(KEYSTATE_LCTRL, false);
                    check(data.selection.size() == 2);
                    data.mouse_up(
                        screen_x, screen_y, screen_x, screen_y, done);
                    check(data.selection.size() == 1);
                    if (!data.selection.empty())
                        check(data.selection.front().target == target);
                    data.level->remove_ob(other);
                }
                check(data.level->world().oblist.size() == original_count);

                // A snapped placement colliding with the authored object is
                // rejected atomically: no duplicate remains in the level.
                data.mode = Mode::Object;
                data.object_brush.order = Order::Living;
                data.object_brush.family = FAMILY_SOLDIER;
                data.object_brush.team = 2;
                data.object_brush.level = 5;
                data.object_brush.snap_to_grid = true;
                data.object_brush.picking = false;
                eds().levelchanged = 0;
                data.mouse_up(
                    screen_x, screen_y, screen_x, screen_y, done);
                check(data.level->world().oblist.size() == original_count);
                const bool target_present_after_collision = std::any_of(
                    data.level->world().oblist.begin(),
                    data.level->world().oblist.end(),
                    [target](const auto& candidate) {
                        return candidate.get() == target;
                    });
                check(target_present_after_collision);
                if (target_present_after_collision)
                {
                    if (!data.level->world().oblist.empty())
                        check(data.level->world().oblist.front().get() == target);
                    check(target->family() == FAMILY_ORC);
                    check(target->stats()->name == "After release rename");
                    check(eds().levelchanged == 1);

                    // Pick mode consumes itself and copies every authored brush
                    // field from the collided object.
                    data.object_brush.picking = true;
                    data.pickerButton.set_colors_active();
                    data.mouse_up(
                        screen_x, screen_y, screen_x, screen_y, done);
                    check(!data.object_brush.picking);
                    check(data.object_brush.order == Order::Living);
                    check(data.object_brush.family == FAMILY_ORC);
                    check(data.object_brush.team == 3);
                    check(data.object_brush.level == 4);
                    check(data.level->world().oblist.size() == original_count);
                    if (!data.level->world().oblist.empty())
                        check(
                            data.level->world().oblist.front().get() == target);
                }
            }
        }

        // Free (grid-snapping off) placement: the editor holds the click open
        // until the button comes back up, then stamps exactly one walker at
        // the RAW pointer position. Snapping it to the grid here (or stamping
        // a second copy while it waits) would make fine placement impossible.
        {
            data.mode = Mode::Object;
            data.object_brush.order = Order::Living;
            data.object_brush.family = FAMILY_SOLDIER;
            data.object_brush.team = 1;
            data.object_brush.level = 3;
            data.object_brush.picking = false;
            data.object_brush.snap_to_grid = false;
            eds().levelchanged = 0;
            const std::size_t before_free_place =
                data.level->world().oblist.size();
            const int free_x = screen_x + 5;
            const int free_y = screen_y + 5;
            const bool free_release_queued =
                queue_left_release(free_x, free_y);
            check(free_release_queued);
            if (free_release_queued)
            {
                data.mouse_up(free_x, free_y, free_x, free_y, done);
                check(data.level->world().oblist.size() ==
                      before_free_place + 1);
                // The wait ended because the release arrived, not because the
                // 36-tick fail-safe expired.
                check(!mouse.left);
                check(eds().levelchanged == 1);
                walker* placed =
                    data.level->world().oblist.empty()
                        ? nullptr
                        : data.level->world().oblist.back().get();
                check(placed != nullptr && placed != target);
                if (placed != nullptr && placed != target)
                {
                    check(placed->xpos() == world_x + 5);
                    check(placed->ypos() == world_y + 5);
                    check(placed->family() == FAMILY_SOLDIER);
                    check(placed->team_num() == 1);
                    data.level->remove_ob(placed);
                }
                check(data.level->world().oblist.size() ==
                      before_free_place);
            }
        }

        // A level added above takes its own objects: the soldier snapped onto
        // the cell of the entry level's orc is placed there, and the entry
        // level keeps exactly what it had.
        {
            const std::size_t entry_before = data.level->world().oblist.size();
            check(data.add_level_above());
            GameWorld& upper = data.edited_level();
            data.mode = Mode::Object;
            data.object_brush.order = Order::Living;
            data.object_brush.family = FAMILY_SOLDIER;
            data.object_brush.snap_to_grid = true;
            data.object_brush.picking = false;
            data.mouse_up(screen_x, screen_y, screen_x, screen_y, done);
            check(upper.oblist.size() == 1);
            check(data.level->world().oblist.size() == entry_before);
            check(!upper.oblist.empty() &&
                  data.get_object(world_x, world_y) == upper.oblist.front().get());
            // The Delete button takes the selected object out of the level
            // it sits in.
            if (!upper.oblist.empty())
            {
                data.selection.clear();
                data.selection.push_back(SelectionInfo(upper.oblist.front().get()));
                data.activate_mode_button(&data.deleteButton);
                check(upper.oblist.empty());
                check(data.selection.empty());
                check(data.level->world().oblist.size() == entry_before);
            }
            check(data.remove_top_level());
            check(&data.edited_level() == &data.level->world());
            check(data.get_object(world_x, world_y) == target);
        }

        // Out-of-grid writes and reads are strict no-ops/fallbacks.
        const unsigned char tile_before = data.get_terrain(0, 0);
        data.set_terrain(-1, -1, PIX_WATER1);
        check(data.get_terrain(0, 0) == tile_before);
        check(data.get_decor(-1, -1) == DECOR_NONE);

        // A stale decor stride is never read or written. The writer drops it
        // and creates a correctly-sized plane; the explicit cleanup path
        // likewise frees a stale plane.
        GameWorld& world = data.level->world();
        PixieData& decor = world.decor;
        decor = PixieData(
            1, 1, 1, new unsigned char[1]{DECOR_TORCH1});
        check(data.get_decor(0, 0) == DECOR_NONE);
        check(data.set_decor(0, 0, DECOR_TORCH2));
        check(decor.valid());
        check(decor.w == world.grid.w && decor.h == world.grid.h);
        check(data.get_decor(0, 0) == DECOR_TORCH2);
        decor = PixieData(
            1, 1, 1, new unsigned char[1]{DECOR_BRAZIER});
        data.drop_mismatched_decor_planes();
        check(!decor.valid());

        // The cursor suppression test uses the real started radar bounds in
        // both paint modes and leaves the authored object list unchanged.
        mouse.x = static_cast<float>(
            scr->viewob[0]->endx - data.myradar.xview - 3);
        mouse.y = static_cast<float>(
            scr->viewob[0]->endy - data.myradar.yview - 3);
        const int radar_x = static_cast<int>(mouse.x);
        const int radar_y = static_cast<int>(mouse.y);
        const Sint32 draw_x_before_radar =
            data.level->level_visuals().topx;
        const Sint32 draw_y_before_radar =
            data.level->level_visuals().topy;
        bool radar_done = false;
        data.mode = Mode::Terrain;
        data.mouse_up(
            radar_x, radar_y, radar_x, radar_y, radar_done);
        check(!radar_done);
        check(data.level->level_visuals().topx ==
              draw_x_before_radar);
        check(data.level->level_visuals().topy ==
              draw_y_before_radar);
        const std::size_t before_panel =
            data.level->world().oblist.size();
        check(data.display_panel(scr) == 1);
        check(data.level->world().oblist.size() == before_panel);
        data.mode = Mode::Object;
        data.object_brush.order = Order::Living;
        data.object_brush.family = FAMILY_SOLDIER;
        check(data.display_panel(scr) == 1);
        check(data.level->world().oblist.size() == before_panel);
    }

    check(level_editor_testing_prompt_queue_ref().empty());
    check(mount_guard.restore());
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? 0 : -failed_check;
}

// A save the editor could not complete must SAY so and must NOT clear the
// dirty flag: clearing it would throw the player's unsaved work away at the
// next exit without ever writing it. Every save path fails deterministically
// once the campaign package is unmounted (saveLevel's repack_campaign("") and
// saveCampaign's remount both refuse an empty campaign id). Each refusal sits
// beside the SAME menu click succeeding while the package is mounted, so an
// editor that could never save anything would fail this too. All writes land in
// an isolated helper campaign — an editor save with "gladiator" mounted would
// leave a per-PID write-dir copy shadowing the shipped package for the rest of
// the binary.
int level_editor_test_save_failure_reporting()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor save-failure check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorTestingYesNoGuard yes_no_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingMouseEventGuard mouse_event_guard;

    const std::string helper_id = "coverage.save_failure";
    delete_campaign(helper_id);
    check(create_new_campaign(helper_id));
    check(mount_guard.switch_to(helper_id));

    LevelEditorData data;
    check(data.loadCampaign(helper_id));
    check(data.campaign->id == helper_id);

    // The menu clicks below redraw the editor, which reads the tile palette
    // and the object pane; give them the same content level_editor() builds on
    // entry (an empty palette divides by zero in the tile-preview picker).
    data.level->world().id = 1;
    data.level->delete_objects();
    data.level->create_new_grid();
    data.level->set_draw_pos(0, 0);
    data.myradar.start(data.level.get());
    backgrounds().assign(
        kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    eds().maxrows = static_cast<std::int32_t>(backgrounds().size() / 4);
    eds().rowsdown = 0;
    eds().current_level = 0;
    eds().decor_mode = false;
    object_pane().clear();
    object_pane().push_back({Order::Living, FAMILY_SOLDIER});
    data.mode = Mode::Terrain;
    data.reset_mode_buttons();
    data.update_menu_buttons();

    LevelEditorDialogDismissState dismiss_state;
    LevelEditorTestingThread dismiss_driver(
        SDL_CreateThread(
            level_editor_dialog_dismiss_driver,
            "level_editor_save_failure_dialogs", &dismiss_state),
        dismiss_state);
    check(dismiss_driver.valid());
    if (dismiss_driver.valid())
    {
        MouseState& menu_mouse = query_mouse_no_poll();
        menu_mouse.left = false;
        menu_mouse.right = false;
        const auto click_button = [&](SimpleButton& button) {
            bool menu_done = false;
            const int x = button.area.x + 1;
            const int y = button.area.y + 1;
            data.mouse_up(x, y, x, y, menu_done);
            check(!menu_done);
        };
        const auto open_file_campaign_menu = [&] {
            data.current_menu.clear();
            click_button(data.fileButton);
            click_button(data.fileCampaignButton);
        };
        const auto open_file_level_menu = [&] {
            data.current_menu.clear();
            click_button(data.fileButton);
            click_button(data.fileLevelButton);
        };
        // Positive control, mounted: the very same menu path reports success
        // and clears the flag.
        eds().campaignchanged = 1;
        trace_clear();
        open_file_campaign_menu();
        click_button(data.fileCampaignSaveButton);
        check(eds().campaignchanged == 0);
        check(trace_contains("dialog", "timed_dialog_open Campaign saved."));
        check(!trace_contains(
            "dialog", "timed_dialog_open Failed to save campaign."));

        // The level half of the same control, still mounted: File > Level >
        // Save reports "Level saved." and clears the level's dirty flag. The
        // write lands in the isolated helper campaign.
        eds().levelchanged = 1;
        trace_clear();
        open_file_level_menu();
        click_button(data.fileLevelSaveButton);
        check(eds().levelchanged == 0);
        check(trace_contains("dialog", "timed_dialog_open Level saved."));
        check(!trace_contains("dialog", "timed_dialog_open Save failed."));

        // Save As onto the mounted helper id succeeds while mounted.
        check(data.saveCampaignAs(helper_id));
        check(get_mounted_campaign() == helper_id);

        // Unmount the package. Nothing else changes.
        check(mount_guard.switch_to(""));
        check(get_mounted_campaign().empty());

        // Direct calls first: both report the remount refusal.
        eds().levelchanged = 1;
        eds().campaignchanged = 1;
        check(!data.saveCampaign());
        check(get_mounted_campaign().empty());
        check(eds().campaignchanged == 1);
        // Save As repacks the package but cannot remount it either: the same
        // refusal, never a false success.
        check(!data.saveCampaignAs(helper_id));
        check(get_mounted_campaign().empty());
        check(!data.saveLevel());
        check(eds().levelchanged == 1);

        // File > Level > Save: the message the player sees is "Save failed."
        // and the level stays dirty.
        eds().levelchanged = 1;
        trace_clear();
        open_file_level_menu();
        click_button(data.fileLevelSaveButton);
        check(eds().levelchanged == 1);
        check(trace_contains("dialog", "timed_dialog_open Save failed."));
        check(!trace_contains("dialog", "timed_dialog_open Level saved."));

        // File > Campaign > Save: a different message, same guarantee.
        eds().campaignchanged = 1;
        trace_clear();
        open_file_campaign_menu();
        click_button(data.fileCampaignSaveButton);
        check(eds().campaignchanged == 1);
        check(trace_contains(
            "dialog", "timed_dialog_open Failed to save campaign."));
        check(!trace_contains("dialog", "timed_dialog_open Campaign saved."));

        check(dismiss_driver.stop_and_join() == 0);
    }

    check(mount_guard.restore());
    delete_campaign(helper_id);
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? 0 : -failed_check;
}

// The editor holds a mission and writes it as a whole: Save writes every
// level, a level taken out loses its files at the next save, Save As copies
// the mission under fresh numbers, an interior level opened on its own or a
// broken link opens with the link dropped and named, and the campaign check
// reads the exits of every level of a mission. All writes land in an
// isolated helper campaign. Returns 0, or minus the first failing check.
int level_editor_test_mission_save_flows()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor mission check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorTestingYesNoGuard yes_no_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingMouseEventGuard mouse_event_guard;

    const std::string helper_id = "coverage.mission_save";
    delete_campaign(helper_id);
    check(create_new_campaign(helper_id));
    check(mount_guard.switch_to(helper_id));

    const auto has_file = [](int number) {
        const std::vector<int> all = list_all_level_numbers();
        return std::find(all.begin(), all.end(), number) != all.end();
    };
    const auto is_playable = [](int number) {
        const std::list<int> playable = list_levels();
        return std::find(playable.begin(), playable.end(), number) != playable.end();
    };
    const auto add_pad = [](GameWorld& level, int cell, int destination) {
        walker* pad = level.add_ob(Order::Treasure, FAMILY_EXIT);
        if (pad == nullptr)
            return false;
        pad->setxy(GRID_SIZE * cell, GRID_SIZE * cell);
        pad->stats()->set_level(destination);
        return true;
    };
    // The destination of the first exit pad of a level, wherever it sits.
    const auto pad_destination = [](const GameWorld& level) {
        for (const auto* list : {&level.oblist, &level.fxlist})
        {
            for (const auto& uptr : *list)
            {
                if (uptr->query_order() == Order::Treasure && uptr->family() == FAMILY_EXIT)
                    return static_cast<int>(uptr->stats()->level());
            }
        }
        return -1;
    };
    const auto tile = [](const GameWorld& level, int x, int y) {
        return static_cast<int>(
            level.grid.data[static_cast<std::size_t>(y * level.grid.w + x)]);
    };

    LevelEditorData data;
    check(data.loadCampaign(helper_id));
    check(data.loadLevel(1));
    backgrounds().assign(
        kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    eds().maxrows = static_cast<std::int32_t>(backgrounds().size() / 4);
    eds().rowsdown = 0;
    eds().decor_mode = false;
    object_pane().clear();
    object_pane().push_back({Order::Living, FAMILY_SOLDIER});
    data.level->set_draw_pos(0, 0);
    data.mode = Mode::Terrain;
    data.reset_mode_buttons();
    data.update_menu_buttons();
    data.restart_minimap();

    MouseState& menu_mouse = query_mouse_no_poll();
    menu_mouse.left = false;
    menu_mouse.right = false;
    const auto click_button = [&](SimpleButton& button) {
        bool menu_done = false;
        const int x = button.area.x + 1;
        const int y = button.area.y + 1;
        data.mouse_up(x, y, x, y, menu_done);
        check(!menu_done);
    };
    const auto open_file_level_menu = [&] {
        data.current_menu.clear();
        click_button(data.fileButton);
        click_button(data.fileLevelButton);
    };
    const auto drive_level_picker = [&](SimpleButton& choice) {
        level_picker_testing_input_reset();
        LevelEditorDialogDismissState dismiss_state;
        LevelEditorTestingThread driver(
            SDL_CreateThread(
                level_editor_picker_driver,
                "level_editor_mission_picker", &dismiss_state),
            dismiss_state);
        if (!driver.valid())
            return false;
        open_file_level_menu();
        click_button(choice);
        const int thread_result = driver.stop_and_join();
        level_editor_clear_dialog_dismissal_events();
        return thread_result == 0;
    };

    // A mission of three levels: the entry level 1 and two interior levels
    // stacked above it, each painted apart. The top one holds a soldier, the
    // middle one a pad out of the mission to level 3, and the entry level a
    // pad into the middle one.
    GameWorld& entry = data.level->world();
    data.set_terrain(1, 1, PIX_WATER1);
    check(data.add_level_above());
    GameWorld& middle = data.edited_level();
    const int middle_id = middle.id;
    check(middle_id == 1011);   // the shipped style: 1000 + 10 * entry + 1
    data.set_terrain(2, 2, PIX_GLASS);
    check(add_pad(middle, 4, 3));
    check(add_pad(entry, 5, middle_id));
    check(data.add_level_above());
    GameWorld& top = data.edited_level();
    const int top_id = top.id;
    check(top_id == 1012);
    data.set_terrain(3, 3, PIX_LAVA1);
    walker* soldier = top.add_ob(Order::Living, FAMILY_SOLDIER);
    check(soldier != nullptr);
    if (soldier != nullptr)
        soldier->setxy(GRID_SIZE * 6, GRID_SIZE * 6);
    // An interior level's title and description are its own.
    const std::list<std::string> entry_description = data.level->description;
    level_editor_testing_prompt_queue_push("Top room");
    data.current_menu.clear();
    click_button(data.levelButton);
    click_button(data.levelProfileButton);
    click_button(data.levelProfileTitleButton);
    check(top.title == "Top room");
    check(entry.title != "Top room");
    level_editor_testing_prompt_queue_push("Top notes");
    data.current_menu.clear();
    click_button(data.levelButton);
    click_button(data.levelProfileButton);
    click_button(data.levelProfileDescriptionButton);
    check(data.member_metadata.size() == 2 &&
          data.member_metadata[1].description == std::list<std::string>({"Top notes"}));
    check(data.level->description == entry_description);

    // Nothing of the interior levels is on disk before the save; after it
    // every level is, and the interior ones are no playable levels.
    check(!has_file(middle_id) && !has_file(top_id));
    check(data.saveLevel());
    check(has_file(1) && has_file(middle_id) && has_file(top_id));
    check(is_playable(1) && !is_playable(middle_id) && !is_playable(top_id));

    // A reload gives the same mission.
    check(data.loadLevel(1));
    {
        GameWorld& root = data.level->world();
        check(og::mission::level_count(root) == 3);
        GameWorld* reloaded_middle = og::mission::level_above(root);
        GameWorld* reloaded_top =
            reloaded_middle != nullptr ? og::mission::level_above(*reloaded_middle) : nullptr;
        check(reloaded_middle != nullptr && reloaded_top != nullptr);
        if (reloaded_middle != nullptr && reloaded_top != nullptr)
        {
            check(reloaded_middle->id == middle_id && reloaded_top->id == top_id);
            check((reloaded_middle->type & GameWorld::TYPE_INTERIOR) != 0 &&
                  (reloaded_top->type & GameWorld::TYPE_INTERIOR) != 0);
            check(tile(root, 1, 1) == PIX_WATER1);
            check(tile(*reloaded_middle, 2, 2) == PIX_GLASS);
            check(tile(*reloaded_top, 3, 3) == PIX_LAVA1);
            check(reloaded_top->oblist.size() == 1 &&
                  reloaded_top->oblist.front()->family() == FAMILY_SOLDIER);
            check(reloaded_top->title == "Top room");
            check(data.member_metadata.size() == 2 &&
                  data.member_metadata[1].description ==
                      std::list<std::string>({"Top notes"}));
            check(pad_destination(root) == middle_id);
            check(pad_destination(*reloaded_middle) == 3);
        }
        check(data.member_metadata.size() == 2 &&
              data.member_metadata[0].grid_file == og::data::level_grid_name(middle_id) &&
              data.member_metadata[1].grid_file == og::data::level_grid_name(top_id));
    }

    // The campaign check reads the exit out of the middle level, and the pad
    // that leads inside the mission is no exit: level 1 reaches level 3 only.
    {
        std::set<int> connected;
        std::list<std::string> problems;
        get_connected_level_exits(1, std::list<int>({1}), connected, problems);
        check(connected == std::set<int>({1, 3}));
        check(problems == std::list<std::string>({"Level 3 failed to load."}));
    }

    // The top level taken out keeps its files until the next save.
    eds().current_level = 2;
    check(data.edited_level().id == top_id);
    check(data.remove_top_level());
    check(og::mission::level_count(data.level->world()) == 2);
    check(has_file(top_id));
    // A load that fails (no level 4242) keeps the mission on screen, under
    // its own number, with the level taken out still to go: the save below
    // writes and deletes the files of mission 1, and no level 4242 appears.
    check(!data.loadLevel(4242));
    check(data.level->world().id == 1);
    check(og::mission::level_count(data.level->world()) == 2);
    check(data.removed_levels.size() == 1 && data.removed_levels.front().first == top_id);
    check(data.saveLevel());
    check(!has_file(top_id));
    check(!has_file(4242));
    check(has_file(1) && has_file(middle_id));
    check(data.loadLevel(1));
    check(og::mission::level_count(data.level->world()) == 2);

    // Save As copies the mission: the entry level takes the new number, the
    // interior level a fresh one, and the links and the pad into the mission
    // follow; the pad out of it still leads out. The source stays as it was.
    check(data.saveLevelAs(5));
    {
        GameWorld& copy = data.level->world();
        GameWorld* copy_middle = og::mission::level_above(copy);
        check(copy.id == 5);
        check(copy_middle != nullptr);
        if (copy_middle != nullptr)
        {
            check(copy_middle->id == 1051);
            check(copy.above_link.level_id == copy_middle->id);
            check(copy_middle->below_link.level_id == 5);
            check(pad_destination(copy) == copy_middle->id);
            check(pad_destination(*copy_middle) == 3);
        }
    }
    check(has_file(5) && has_file(1051) && is_playable(5) && !is_playable(1051));
    check(data.loadLevel(5));
    check(og::mission::level_count(data.level->world()) == 2);
    check(data.loadLevel(1));
    {
        GameWorld& source = data.level->world();
        GameWorld* source_middle = og::mission::level_above(source);
        check(og::mission::level_count(source) == 2);
        check(source_middle != nullptr && source_middle->id == middle_id);
        check(pad_destination(source) == middle_id);
    }

    // Save As onto an interior level's number is refused before any
    // question: the copy would put an entry level in place of the inside of
    // mission 5, which would not load any more. The "yes" queued for an
    // overwrite question is never read, and nothing is written.
    trace_clear();
    level_editor_testing_prompt_queue_push("1051");
    picker_testing_yes_or_no_queue_push(true);
    check(drive_level_picker(data.fileLevelSaveAsButton));
    check(trace_contains("popup",
                         "Save As: Level 1051 is an interior level of a mission. "
                         "Choose another number."));
    check(picker_testing_yes_or_no_queue_remaining() == 1);
    picker_testing_yes_or_no_queue_clear();
    check(data.level->world().id == 1);
    check(data.loadLevel(5));
    check(og::mission::level_count(data.level->world()) == 2);
    check(og::mission::level_above(data.level->world()) != nullptr &&
          og::mission::level_above(data.level->world())->id == 1051);

    check(data.loadLevel(1));
    eds().current_level = 1;
    check(data.add_level_above());
    // Save As refuses, before any question, a number of the mission being
    // edited (here one of a level not written yet, which the copy would be
    // written over before that level is saved) and a number above 32767 for
    // a level joined to others. Nothing is written and the mission stays as
    // it is.
    {
        const int unwritten = data.edited_level().id;
        check(unwritten == 1012 && !has_file(unwritten));
        const std::vector<std::pair<std::string, std::string>> refusals = {
            {"1012", "Save As: Level 1012 is a level of this mission. Choose another number."},
            {"40000", "Save As: A level joined to other levels needs a number from 1 to 32767. "
                      "Choose another number."},
        };
        for (const auto& [typed, why] : refusals)
        {
            trace_clear();
            level_editor_testing_prompt_queue_push(typed.c_str());
            picker_testing_yes_or_no_queue_push(true);
            check(drive_level_picker(data.fileLevelSaveAsButton));
            check(trace_contains("popup", why.c_str()));
            check(picker_testing_yes_or_no_queue_remaining() == 1);
            picker_testing_yes_or_no_queue_clear();
            check(data.level->world().id == 1);
            check(og::mission::level_count(data.level->world()) == 3);
        }
        check(!has_file(unwritten) && !has_file(40000));
    }
    // The save writes the new level under the number it was given.
    check(data.saveLevel());
    check(data.edited_level().id == 1012 && has_file(1012));
    check(data.loadLevel(1));
    check(og::mission::level_count(data.level->world()) == 3);

    // A mission carried into another campaign (File > Campaign > Load,
    // declining that campaign's first level, keeps it open) is copied in by
    // Save as Save As copies it: under its entry number, its interior level
    // under a number free there. The level taken out of it is a file of the
    // campaign it came from, so nothing of the other campaign is deleted,
    // and the campaign it came from is left as it is.
    {
        const std::string other_id = "coverage.mission_save_other";
        delete_campaign(other_id);
        check(create_new_campaign(other_id));
        // The other campaign holds a playable level 1012 of its own.
        check(mount_guard.switch_to(other_id));
        check(data.loadLevel(1));
        check(data.saveLevelAs(1012));
        check(has_file(1012) && is_playable(1012));
        // Mission 1 of the first campaign, its top level taken out.
        check(mount_guard.switch_to(helper_id));
        check(data.loadLevel(1));
        check(og::mission::level_count(data.level->world()) == 3);
        eds().current_level = 2;
        check(data.remove_top_level());
        // Carried over and saved there.
        check(mount_guard.switch_to(other_id));
        check(data.saveLevel());
        GameWorld* carried = og::mission::level_above(data.level->world());
        check(data.level->world().id == 1);
        check(carried != nullptr && carried->id == 1013);
        check(has_file(1) && has_file(1013) && !has_file(middle_id));
        check(has_file(1012) && is_playable(1012));
        check(data.loadLevel(1));
        check(og::mission::level_count(data.level->world()) == 2);
        // Saved again there, it is that campaign's mission now: the save
        // writes it in place.
        check(data.saveLevel());
        check(og::mission::level_above(data.level->world()) != nullptr &&
              og::mission::level_above(data.level->world())->id == 1013);
        // The first campaign still holds mission 1 as it was.
        check(mount_guard.switch_to(helper_id));
        check(has_file(middle_id) && has_file(1012));
        check(data.loadLevel(1));
        check(og::mission::level_count(data.level->world()) == 3);
        delete_campaign(other_id);
    }

    // An interior level opened on its own opens as an entry level with the
    // level it reaches; its link down to its entry level is dropped and
    // named, and saving it then asks first, because the save cuts that link.
    trace_clear();
    check(data.loadLevel(middle_id));
    check(trace_contains("popup", std::format(
        "Level {}: link below to level 1 dropped (not an interior level).", middle_id).c_str()));
    check(og::mission::level_count(data.level->world()) == 2);
    check(!data.level->world().below_link.present());
    check(data.saving_cuts_links);
    picker_testing_yes_or_no_queue_push(false);
    check(!data.saveLevel());
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    check(data.saving_cuts_links);
    // A new level there takes the place of that interior level only: the
    // level it reached belongs to mission 1 and keeps its files, and saving
    // over that number still asks first.
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    check(og::mission::level_count(data.level->world()) == 1);
    check(data.level->world().id == middle_id);
    check(data.removed_levels.empty());
    check(data.saving_cuts_links);
    check(data.loadLevel(1));
    check(og::mission::level_count(data.level->world()) == 3);
    check(!data.saving_cuts_links);

    // A link to a level that does not exist opens dropped, and named. (Save
    // As puts the new level at number 7 and leaves mission 1 as it is.)
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    check(og::mission::level_count(data.level->world()) == 1);
    check(data.member_metadata.empty() && eds().current_level == 0);
    data.level->world().above_link = GameWorld::StackLink{4242, 0, 0};
    check(data.saveLevelAs(7));
    check(has_file(middle_id) && has_file(1012));
    trace_clear();
    check(data.loadLevel(7));
    check(trace_contains("popup", "Level 7: link above to level 4242 dropped (missing level)."));
    check(!data.level->world().above_link.present());
    check(!data.saving_cuts_links);
    // A link whose other end names another level is dropped too.
    data.level->world().above_link = GameWorld::StackLink{static_cast<short>(middle_id), 0, 0};
    check(data.saveLevel());
    trace_clear();
    check(data.loadLevel(7));
    check(trace_contains("popup", std::format(
        "Level 7: link above to level {} dropped (its ends disagree).", middle_id).c_str()));

    // A mission holds at most 32 levels, and a level added needs a free
    // number.
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    {
        int added = 0;
        while (added < 40 && data.add_level_above())
            ++added;
        check(added == og::mission::kMaxLevels - 1);
        check(og::mission::level_count(data.level->world()) == og::mission::kMaxLevels);
        check(trace_contains("popup", "A mission holds at most 32 levels."));
        // A pad of its top level into an interior level of another mission
        // (level 5's) would make it 33 levels: the editor opens it with that
        // pad dropped, and names it.
        const auto top_of_full = [&data] {
            return og::mission::level_at(data.level->world(), og::mission::kMaxLevels - 1)->id;
        };
        check(add_pad(*og::mission::level_at(data.level->world(), og::mission::kMaxLevels - 1),
                      2, 1051));
        check(data.saveLevelAs(12));
        const int full_top = top_of_full();
        trace_clear();
        check(data.loadLevel(12));
        check(og::mission::level_count(data.level->world()) == og::mission::kMaxLevels);
        check(top_of_full() == full_top);
        check(trace_contains("popup", std::format(
            "Level {}: pad to level 1051 dropped (the mission would hold more than 32 levels).",
            full_top).c_str()));
        delete_level(12);
        check(!has_file(12) && !has_file(full_top) && has_file(1051));
        // Save As gives every interior level a free number: with every
        // number held it is refused, and nothing is written or renumbered.
        for (int number = 1; number <= kMaxLinkedLevelNumber; ++number)
            data.removed_levels.emplace_back(number, og::data::level_grid_name(number));
        check(!data.saveLevelAs(13));
        check(!has_file(13));
        check(data.level->world().id == 12 && top_of_full() == full_top);
        data.removed_levels.clear();
        int removed = 0;
        while (removed < 40 && data.remove_top_level())
            ++removed;
        check(removed == og::mission::kMaxLevels - 1);
        check(og::mission::level_count(data.level->world()) == 1);
    }
    data.removed_levels.clear();
    for (int number = 1; number <= kMaxLinkedLevelNumber; ++number)
        data.removed_levels.emplace_back(number, og::data::level_grid_name(number));
    check(!data.add_level_above());
    check(trace_contains("popup", "No level number is free."));
    check(og::mission::level_count(data.level->world()) == 1);
    // Every number a link can hold is free for a new level: with 1 to 31999
    // held, the level added above takes 32000.
    data.removed_levels.clear();
    for (int number = 1; number < 32000; ++number)
        data.removed_levels.emplace_back(number, og::data::level_grid_name(number));
    check(data.add_level_above());
    check(data.edited_level().id == 32000);
    check(og::mission::level_count(data.level->world()) == 2);
    check(data.remove_top_level());
    check(og::mission::level_count(data.level->world()) == 1);
    data.removed_levels.clear();
    check(free_interior_level_number(1, std::set<int>{}) == 1011);
    check(free_interior_level_number(1, std::set<int>{1011, 1012}) == 1013);
    {
        std::set<int> crowded;
        for (int k = 1; k <= 9; ++k)
            crowded.insert(1000 + 10 * 2 + k);
        crowded.insert(1000);
        check(free_interior_level_number(2, crowded) == 1001);
    }
    {
        // The search runs up to the highest number a link can hold, 32767.
        std::set<int> taken;
        for (int number = 1; number < 32000; ++number)
            taken.insert(number);
        check(free_interior_level_number(1, taken) == 32000);
        for (int number = 32000; number < kMaxLinkedLevelNumber; ++number)
            taken.insert(number);
        check(free_interior_level_number(1, taken) == kMaxLinkedLevelNumber);
        taken.insert(kMaxLinkedLevelNumber);
        check(!free_interior_level_number(1, taken).has_value());
    }

    // A new level in place of a mission's entry level replaces the mission:
    // the save that writes it deletes the files of the interior levels,
    // which no mission would reach any more.
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    check(data.saveLevelAs(8));
    check(data.add_level_above());
    const int interior_of_8 = data.edited_level().id;
    check(interior_of_8 == 1081);
    check(data.saveLevel());
    check(has_file(8) && has_file(interior_of_8));
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    check(og::mission::level_count(data.level->world()) == 1);
    check(data.level->world().id == 8);
    check(has_file(interior_of_8));
    check(data.saveLevel());
    check(has_file(8) && !has_file(interior_of_8));
    check(data.loadLevel(8));
    check(og::mission::level_count(data.level->world()) == 1);

    // A level numbered from 32000 to 32015 is a level like any other: it is
    // written under its own number, it can have a level above it, the
    // mission it is the entry level of saves and loads whole, and Save As
    // copies that mission under another such number.
    constexpr int kHighEntry = 32001;
    constexpr int kHighCopy = 32000;
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    data.level->world().id = kHighEntry;
    check(data.saveLevel());
    check(data.level->world().id == kHighEntry && has_file(kHighEntry));
    check(data.add_level_above());
    const int above_high = data.edited_level().id;
    check(above_high != kHighEntry && og::mission::level_count(data.level->world()) == 2);
    check(data.saveLevel());
    check(data.level->world().id == kHighEntry && has_file(kHighEntry) && has_file(above_high));
    check(data.loadLevel(kHighEntry));
    check(og::mission::level_count(data.level->world()) == 2);
    {
        GameWorld* above = og::mission::level_above(data.level->world());
        check(above != nullptr && above->id == above_high &&
              above->below_link.level_id == kHighEntry);
    }
    trace_clear();
    level_editor_testing_prompt_queue_push(std::to_string(kHighCopy).c_str());
    check(drive_level_picker(data.fileLevelSaveAsButton));
    check(data.level->world().id == kHighCopy && has_file(kHighCopy));
    check(og::mission::level_count(data.level->world()) == 2);
    {
        GameWorld* above = og::mission::level_above(data.level->world());
        check(above != nullptr && above->id != above_high && has_file(above->id) &&
              above->below_link.level_id == kHighCopy);
    }
    delete_level(kHighCopy);
    delete_level(kHighEntry);
    check(!has_file(kHighCopy) && !has_file(kHighEntry) && !has_file(above_high));

    // A lone level numbered above 32767 cannot have a level above it, whose
    // link would name it.
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    data.level->world().id = 40000;
    trace_clear();
    check(!data.add_level_above());
    check(trace_contains("popup", "Add Level: Level 40000 cannot have a level above it: give it "
                                  "a number from 1 to 32767 first (Save As)."));
    check(og::mission::level_count(data.level->world()) == 1);
    eds().levelchanged = 0;

    // delete_level takes the interior levels of its mission with it, but not
    // one another mission reaches: level 6's pad leads into 1051.
    eds().levelchanged = 0;
    open_file_level_menu();
    click_button(data.fileLevelNewButton);
    data.level->world().id = 6;
    check(add_pad(data.level->world(), 2, 1051));
    check(data.saveLevel());
    delete_level(7);
    check(!has_file(7) && has_file(middle_id));
    delete_level(5);
    check(!has_file(5) && has_file(1051));
    delete_level(6);
    check(!has_file(6) && !has_file(1051));
    delete_level(1);
    check(!has_file(1) && !has_file(middle_id) && !has_file(1012));

    check(level_editor_testing_prompt_queue_ref().empty());
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    check(mount_guard.restore());
    delete_campaign(helper_id);
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? 0 : -failed_check;
}

// An old level file of several floors does not load in the editor: File >
// Load of such a level (here a version-10 file the editor wrote, its floor
// count made 2 in the package) fails as the load of any unreadable level
// does, and the editor keeps the level it held, under its own number, with
// nothing of the file. The caller reads the loader's message and the
// editor's "Failed to load level." from the log. Returns 0, or minus the
// first failing check.
int level_editor_test_an_old_file_of_several_floors_does_not_load()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor old-floors check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorTestingYesNoGuard yes_no_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingMouseEventGuard mouse_event_guard;

    const std::string helper_id = "coverage.old_floors";
    delete_campaign(helper_id);
    check(create_new_campaign(helper_id));
    check(mount_guard.switch_to(helper_id));

    LevelEditorData data;
    check(data.loadCampaign(helper_id));
    check(data.loadLevel(1));
    backgrounds().assign(
        kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    eds().maxrows = static_cast<std::int32_t>(backgrounds().size() / 4);
    eds().rowsdown = 0;
    eds().decor_mode = false;
    object_pane().clear();
    object_pane().push_back({Order::Living, FAMILY_SOLDIER});
    data.level->set_draw_pos(0, 0);
    data.mode = Mode::Terrain;
    data.reset_mode_buttons();
    data.update_menu_buttons();
    data.restart_minimap();

    MouseState& menu_mouse = query_mouse_no_poll();
    menu_mouse.left = false;
    menu_mouse.right = false;
    const auto click_button = [&](SimpleButton& button) {
        bool menu_done = false;
        const int x = button.area.x + 1;
        const int y = button.area.y + 1;
        data.mouse_up(x, y, x, y, menu_done);
        check(!menu_done);
    };
    const auto drive_level_picker = [&](SimpleButton& choice) {
        level_picker_testing_input_reset();
        LevelEditorDialogDismissState dismiss_state;
        LevelEditorTestingThread driver(
            SDL_CreateThread(
                level_editor_picker_driver,
                "level_editor_old_floors_picker", &dismiss_state),
            dismiss_state);
        if (!driver.valid())
            return false;
        data.current_menu.clear();
        click_button(data.fileButton);
        click_button(data.fileLevelButton);
        click_button(choice);
        const int thread_result = driver.stop_and_join();
        level_editor_clear_dialog_dismissal_events();
        return thread_result == 0;
    };

    // Level 2: level 1 with a guard that holds its post, which the writer
    // writes as a version-10 file of one floor.
    {
        walker* guard = data.level->world().add_ob(Order::Living, FAMILY_SOLDIER);
        check(guard != nullptr);
        if (guard != nullptr)
        {
            guard->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            guard->set_guard_hold_post(true);
        }
    }
    check(data.saveLevelAs(2));
    check(data.loadLevel(2));
    check(data.level->world().oblist.size() == 1);
    // Its floor count, the file's last byte, made 2 in the package.
    bool patched = false;
    check(mutate_packaged_campaign(helper_id, helper_id, [&patched] {
              const std::filesystem::path path =
                  std::filesystem::path(get_user_path()) / "temp" / "scen" / "scen2.fss";
              std::vector<char> bytes;
              {
                  std::ifstream in(path, std::ios::binary);
                  bytes.assign(std::istreambuf_iterator<char>(in),
                               std::istreambuf_iterator<char>());
              }
              if (bytes.size() < 4 || bytes[3] != 10 || bytes.back() != 1)
                  return false;
              bytes.back() = 2;
              std::ofstream out(path, std::ios::binary | std::ios::trunc);
              out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
              patched = static_cast<bool>(out);
              return patched;
          }) == CampaignMutationError::None);
    check(patched);
    check(remount_campaign_package_with_error() == CampaignPackageIoError::None);

    check(data.loadLevel(1));
    const int held_w = data.level->world().grid.w;
    const int held_h = data.level->world().grid.h;
    const std::size_t held_objects = data.level->world().oblist.size();
    level_editor_testing_prompt_queue_push("2");
    eds().levelchanged = 0;
    check(drive_level_picker(data.fileLevelLoadButton));
    check(data.level->world().id == 1);
    check(data.level->world().grid.w == held_w && data.level->world().grid.h == held_h);
    check(data.level->world().oblist.size() == held_objects);
    check(std::none_of(data.level->world().oblist.begin(), data.level->world().oblist.end(),
                       [](const auto& ob) { return ob->guard_hold_post(); }));
    check(og::mission::level_count(data.level->world()) == 1);
    check(!data.loadLevel(2));
    check(data.level->world().id == 1);

    check(level_editor_testing_prompt_queue_ref().empty());
    check(mount_guard.restore());
    delete_campaign(helper_id);
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? 0 : -failed_check;
}

// A level save edits the packaged campaign: unpack it into <user>/temp, write
// the level there, repack. Repacking REMOVES the archive and zips temp/ over
// it, so it may only run on a tree the unpack produced. When the mounted
// campaign's archive cannot be unpacked (here: it is gone) both save doors
// must fail and write no archive -- not repack whatever a stale <user>/temp
// held into a "campaign" that is only that. Each refusal sits beside the
// same call succeeding on a readable archive. Returns the number of checks
// run, or minus the first failing one. The unpack-failure legs are Linux/
// macOS only: on Windows PhysFS holds the mounted archive open, so it cannot
// be removed under the mount (the test pins the count per platform).
int level_editor_test_save_with_an_unreadable_campaign_writes_nothing()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor unreadable-campaign save check {} failed\n",
                check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;

    const std::string helper_id = "coverage.save_unreadable";
    const std::string archive =
        get_user_path() + "campaigns/" + helper_id + ".glad";
    delete_campaign(helper_id);
    check(create_new_campaign(helper_id));
    check(mount_guard.switch_to(helper_id));

    LevelEditorData data;
    check(data.loadCampaign(helper_id));
    data.level->world().id = 1;
    data.level->delete_objects();
    data.level->create_new_grid();

    // Positive control: a readable archive takes the save.
    check(data.saveLevel());
    check(std::filesystem::exists(archive));
    check(get_mounted_campaign() == helper_id);

#if !defined(_WIN32)
    std::error_code ec;
    const auto lose_archive_over_a_stale_temp = [&] {
        std::filesystem::remove(archive, ec);
        std::filesystem::create_directories(get_user_path() + "temp/scen", ec);
        std::filesystem::create_directories(get_user_path() + "temp/pix", ec);
        check(!std::filesystem::exists(archive));
    };
    // The failed remount leaves nothing mounted: rebuild the helper package
    // and mount it again before the next leg needs it.
    const auto rebuild_helper = [&] {
        check(mount_guard.switch_to(""));
        delete_campaign(helper_id);
        check(create_new_campaign(helper_id));
        check(mount_guard.switch_to(helper_id));
    };

    lose_archive_over_a_stale_temp();
    check(!data.saveLevel());
    check(!std::filesystem::exists(archive));
    rebuild_helper();

    lose_archive_over_a_stale_temp();
    check(!data.saveLevelAs(2));
    check(!std::filesystem::exists(archive));
    rebuild_helper();

    // The editor recovers once the archive is readable again.
    check(data.saveLevel());
    check(std::filesystem::exists(archive));
#endif

    check(mount_guard.restore());
    delete_campaign(helper_id);
    cleanup_unpacked_campaign();
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? check_index : -failed_check;
}

// File > Campaign > New / Load / Save As, end to end through the real menu
// clicks. Load and Save As open the campaign browser, which under TESTING
// accepts the MOUNTED campaign once its first frame is on the window, so every
// flow mounts an isolated helper package first (a save while "gladiator" is
// mounted would leave a per-PID copy shadowing the shipped package for the rest
// of the binary). Yes/no answers come from the queue. The SPACE stream that
// closes each result dialog starts only once that dialog has opened, i.e.
// after the browser has already auto-accepted and closed, so no key can land
// on a highlighted browser button.
int level_editor_test_campaign_menu_flows()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor campaign-menu check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorTestingYesNoGuard yes_no_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingMouseEventGuard mouse_event_guard;

    // Earlier tests may leave either dirty flag set (the state guard restores
    // whatever it found); every door below asks about unsaved work first.
    eds().levelchanged = 0;
    eds().campaignchanged = 0;

    const std::string helper_id = "coverage.campaign_menu";
    const std::string created_id = "coverage.campaign_menu_new";
    const std::string broken_id = "coverage.campaign_menu_bad";
    const std::string source_id = "coverage.campaign_menu_src";
    const auto delete_helpers = [&] {
        for (const std::string* id :
             {&helper_id, &created_id, &broken_id, &source_id})
            delete_campaign(*id);
        cleanup_unpacked_campaign();
    };
    delete_helpers();
    check(create_new_campaign(helper_id));
    // A package the browser lists but the editor cannot load: a user-dir
    // .glad whose campaign.yaml is gone.
    check(create_new_campaign(broken_id));
    check(unpack_campaign(broken_id));
    std::error_code remove_error;
    check(std::filesystem::remove(
        get_user_path() + "temp/campaign.yaml", remove_error));
    check(repack_campaign(broken_id));
    cleanup_unpacked_campaign();
    check(does_campaign_exist(broken_id));

    check(mount_guard.switch_to(helper_id));
    LevelEditorData data;
    check(data.loadCampaign(helper_id));
    check(data.loadLevel(1));
    data.level->set_draw_pos(0, 0);
    data.myradar.start(data.level.get());
    backgrounds().assign(
        kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    eds().maxrows = static_cast<std::int32_t>(backgrounds().size() / 4);
    eds().rowsdown = 0;
    eds().current_level = 0;
    eds().decor_mode = false;
    object_pane().clear();
    object_pane().push_back({Order::Living, FAMILY_SOLDIER});
    data.mode = Mode::Terrain;
    data.reset_mode_buttons();
    data.update_menu_buttons();

    MouseState& menu_mouse = query_mouse_no_poll();
    menu_mouse.left = false;
    menu_mouse.right = false;
    const auto click_button = [&](SimpleButton& button) {
        bool menu_done = false;
        const int x = button.area.x + 1;
        const int y = button.area.y + 1;
        data.mouse_up(x, y, x, y, menu_done);
        check(!menu_done);
    };
    // Opens File > Campaign, then clicks `door` with a dialog-dismiss stream
    // armed on the next timed_dialog. Answers the driver's exit code: 0 when a
    // dialog opened and was dismissed, 1 when no dialog ever opened.
    //
    // In the product this menu lives inside level_editor(), which runs nested
    // in the open main menu (run_nested_menu_door), so the campaign browser's
    // LegacyMenuFade finds a nonzero menu depth and does not fade. This
    // exerciser drives the menu at depth 0; an Instant entry note gives the
    // browser's entry the same no-fade decision. It is noted only when the
    // flow opens the browser (the browser's entry consumes it), so no note is
    // left pending for a later entry.
    const auto click_campaign_door = [&](SimpleButton& door,
                                         bool browser_opens) {
        data.current_menu.clear();
        click_button(data.fileButton);
        click_button(data.fileCampaignButton);
        trace_clear();
        if (browser_opens)
            og::ui::note_menu_entry_fade(og::ui::MenuEntryFade::Instant);
        LevelEditorGatedDismissState gated;
        LevelEditorTestingThread driver(
            SDL_CreateThread(
                level_editor_gated_dismiss_driver,
                "level_editor_campaign_menu_dialogs", &gated),
            gated.dismiss);
        check(driver.valid());
        if (driver.valid())
            click_button(door);
        const int driver_result = driver.stop_and_join();
        level_editor_clear_dialog_dismissal_events();
        return driver_result;
    };
    const auto packaged_title = [](const std::string& id) {
        CampaignData probe(id);
        return probe.load() ? probe.title : std::string("<unreadable>");
    };

    // --- File > Campaign > New ------------------------------------------
    // Unsaved campaign details (a Campaign > Profile title edit dirties only
    // campaignchanged) are protected like a dirty level: New asks first, and
    // NO keeps the open campaign and its edit; no id is ever asked for.
    check(eds().levelchanged == 0 && eds().campaignchanged == 0);
    level_editor_testing_prompt_queue_push("Unsaved Title");
    data.current_menu.clear();
    click_button(data.campaignButton);
    click_button(data.campaignProfileButton);
    click_button(data.campaignProfileTitleButton);
    check(data.campaign->title == "Unsaved Title");
    check(eds().campaignchanged == 1 && eds().levelchanged == 0);
    level_editor_testing_prompt_queue_push(created_id.c_str());
    picker_testing_yes_or_no_queue_push(false);
    check(click_campaign_door(data.fileCampaignNewButton, false) == 1);
    check(trace_contains("confirm", "New Campaign: Discard unsaved changes?"));
    check(data.campaign->id == helper_id);
    check(data.campaign->title == "Unsaved Title");
    check(eds().campaignchanged == 1);
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    check(level_editor_testing_prompt_queue_ref().size() == 1);
    level_editor_testing_prompt_queue_clear();
    picker_testing_yes_or_no_queue_clear();

    // Positive control: a valid new id creates, loads and mounts it. The
    // campaign is dirty, so New asks to discard first: YES.
    eds().campaignchanged = 1;
    level_editor_testing_prompt_queue_push(created_id.c_str());
    picker_testing_yes_or_no_queue_push(true);
    check(click_campaign_door(data.fileCampaignNewButton, false) == 0);
    check(trace_contains("confirm", "New Campaign: Discard unsaved changes?"));
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    check(trace_contains("dialog", "timed_dialog_open Campaign created."));
    check(data.campaign->id == created_id);
    check(get_mounted_campaign() == created_id);
    check(eds().campaignchanged == 0);

    // An id the package layer refuses is reported and switches nothing.
    check(mount_guard.switch_to(helper_id));
    check(data.loadCampaign(helper_id));
    eds().campaignchanged = 1;
    level_editor_testing_prompt_queue_push("bad id!");
    picker_testing_yes_or_no_queue_push(true); // discard the dirty campaign
    check(!std::filesystem::exists(get_user_path() + "temp"));
    check(click_campaign_door(data.fileCampaignNewButton, false) == 0);
    check(trace_contains(
        "dialog", "timed_dialog_open Failed to create new campaign."));
    check(!trace_contains("dialog", "timed_dialog_open Campaign created."));
    check(data.campaign->id == helper_id);
    check(get_mounted_campaign() == helper_id);
    check(eds().campaignchanged == 1);
    check(level_editor_testing_prompt_queue_ref().empty());
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    // The refusal builds and leaves no scratch tree behind.
    check(!std::filesystem::exists(get_user_path() + "temp"));

    // Control: with nothing unsaved New asks no discard question (an empty
    // yes/no queue would answer NO and cancel before the id prompt).
    eds().campaignchanged = 0;
    eds().levelchanged = 0;
    level_editor_testing_prompt_queue_push("bad id!");
    check(click_campaign_door(data.fileCampaignNewButton, false) == 0);
    check(!trace_contains("confirm", "New Campaign: Discard unsaved changes?"));
    check(trace_contains(
        "dialog", "timed_dialog_open Failed to create new campaign."));
    check(level_editor_testing_prompt_queue_ref().empty());
    check(!std::filesystem::exists(get_user_path() + "temp"));

    // --- File > Campaign > Load ---------------------------------------------
    // Declining to discard unsaved changes never opens the browser.
    check(data.loadCampaign("gladiator"));
    check(get_mounted_campaign() == helper_id);
    eds().campaignchanged = 1;
    picker_testing_yes_or_no_queue_push(false);
    check(click_campaign_door(data.fileCampaignLoadButton, false) == 1);
    check(trace_contains("confirm", "Load Campaign: Discard unsaved changes?"));
    check(!trace_contains("campaign_picker", "auto-accept"));
    check(data.campaign->id == "gladiator");
    check(eds().campaignchanged == 1);
    check(picker_testing_yes_or_no_queue_remaining() == 0);

    // Discard YES, load first level YES, discard the dirty level YES: the
    // picked campaign is loaded and mounted, its first level is open and both
    // dirty flags are clear.
    data.level->world().id = 7;
    eds().levelchanged = 1;
    picker_testing_yes_or_no_queue_push(true);
    picker_testing_yes_or_no_queue_push(true);
    picker_testing_yes_or_no_queue_push(true);
    check(click_campaign_door(data.fileCampaignLoadButton, true) == 0);
    check(trace_contains("campaign_picker", "auto-accept coverage.campaign_menu"));
    check(trace_contains("confirm", "Load Level: Discard unsaved changes?"));
    check(trace_contains("dialog", "timed_dialog_open Campaign loaded."));
    check(data.campaign->id == helper_id);
    check(get_mounted_campaign() == helper_id);
    check(eds().campaignchanged == 0);
    check(eds().levelchanged == 0);
    check(data.level->world().id == 1);
    check(picker_testing_yes_or_no_queue_remaining() == 0);

    // Load first level NO keeps the open (dirty) level: cross-campaign level
    // transfer.
    check(data.loadCampaign("gladiator"));
    eds().campaignchanged = 0;
    eds().levelchanged = 1;
    data.level->world().id = 7;
    picker_testing_yes_or_no_queue_push(false);
    check(click_campaign_door(data.fileCampaignLoadButton, true) == 0);
    check(trace_contains("confirm", "Load Campaign: Load first level?"));
    check(trace_contains("dialog", "timed_dialog_open Campaign loaded."));
    check(data.campaign->id == helper_id);
    check(eds().levelchanged == 1);
    check(data.level->world().id == 7);
    check(picker_testing_yes_or_no_queue_remaining() == 0);
    check(data.loadLevel(1));
    eds().levelchanged = 0;

    // A listed package without a descriptor: the browser accepts it, the load
    // fails and says so, and no first-level prompt follows.
    check(mount_guard.switch_to(broken_id));
    check(click_campaign_door(data.fileCampaignLoadButton, true) == 0);
    check(trace_contains(
        "campaign_picker", "auto-accept coverage.campaign_menu_bad"));
    check(trace_contains("dialog", "timed_dialog_open Failed to load campaign."));
    check(!trace_contains("dialog", "timed_dialog_open Campaign loaded."));
    check(!trace_contains("confirm", "Load first level?"));

    // A load that fails leaves the open campaign exactly as it was: its id
    // (which every later Save writes to) and its details.
    check(mount_guard.switch_to(helper_id));
    check(data.loadCampaign(helper_id));
    const std::string helper_title = data.campaign->title;
    check(!data.loadCampaign(broken_id));
    check(data.campaign->id == helper_id);
    check(data.campaign->title == helper_title);
    // Positive control: a loadable id replaces both.
    check(data.loadCampaign("gladiator"));
    check(data.campaign->id == "gladiator");
    check(data.campaign->title == packaged_title("gladiator"));
    check(data.campaign->title != helper_title);

    // A campaign whose declared first level does not exist.
    check(mount_guard.switch_to(helper_id));
    check(data.loadCampaign(helper_id));
    data.campaign->first_level = 42;
    check(data.saveCampaign());
    eds().campaignchanged = 0;
    eds().levelchanged = 0;
    picker_testing_yes_or_no_queue_push(true);
    check(click_campaign_door(data.fileCampaignLoadButton, true) == 0);
    check(trace_contains(
        "campaign_picker", "auto-accept coverage.campaign_menu"));
    check(trace_contains(
        "dialog", "timed_dialog_open Failed to load first level."));
    check(!trace_contains("dialog", "timed_dialog_open Campaign loaded."));
    data.campaign->first_level = 1;
    check(data.saveCampaign());
    check(data.loadLevel(1));

    // --- File > Campaign > Save As ------------------------------------------
    const std::string original_title = packaged_title(helper_id);
    check(original_title != "<unreadable>");
    // Overwrite NO: nothing is written and the campaign stays dirty.
    data.campaign->title = "Save As Declined";
    eds().campaignchanged = 1;
    picker_testing_yes_or_no_queue_push(false);
    check(click_campaign_door(data.fileCampaignSaveAsButton, true) == 1);
    check(trace_contains("confirm", "Overwrite: Overwrite existing campaign?"));
    check(packaged_title(helper_id) == original_title);
    check(eds().campaignchanged == 1);

    // Overwrite YES: saved, clean, and the package carries the edit.
    data.campaign->title = "Save As Accepted";
    picker_testing_yes_or_no_queue_push(true);
    check(click_campaign_door(data.fileCampaignSaveAsButton, true) == 0);
    check(trace_contains("dialog", "timed_dialog_open Campaign saved."));
    check(eds().campaignchanged == 0);
    check(packaged_title(helper_id) == "Save As Accepted");
    check(get_mounted_campaign() == helper_id);

    // The open campaign's own package is gone (deleted from the browser):
    // the save fails, says so, keeps the work dirty and leaves the target
    // package untouched.
    check(create_new_campaign(source_id));
    check(data.loadCampaign(source_id));
    delete_campaign(source_id);
    data.campaign->title = "Orphaned Edit";
    eds().campaignchanged = 1;
    picker_testing_yes_or_no_queue_push(true);
    check(click_campaign_door(data.fileCampaignSaveAsButton, true) == 0);
    check(trace_contains(
        "dialog", "timed_dialog_open Failed to save campaign."));
    check(!trace_contains("dialog", "timed_dialog_open Campaign saved."));
    check(eds().campaignchanged == 1);
    check(packaged_title(helper_id) == "Save As Accepted");
    check(picker_testing_yes_or_no_queue_remaining() == 0);

    check(mount_guard.restore());
    delete_helpers();
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    return failed_check == 0 ? 0 : -failed_check;
}

// Regression: EditorObjectBrush::team must stay a team the editor can author
// for every walker the picker can land on. walker::team_num() is an *unsigned*
// byte, so while the brush member was a `char` any team above 127 arrived
// negative, and the team buttons ("< TEAM" / "TEAM >") compare it against 0 and
// MAX_TEAM with signed comparisons: from a negative team the "next" button
// walked further out of range instead of wrapping inside it, and the placed
// object was then stamped with whatever byte that wrapped back to.
int level_editor_test_object_brush_team_range()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor brush-team check {} failed\n", check_index);
        }
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    check(mount_guard.switch_to("gladiator"));

    LevelEditorData data;
    check(data.level != nullptr);
    if (data.level != nullptr)
    {
        data.level->delete_objects();
        data.level->create_new_grid();
        eds().current_level = 0;
        data.mode = Mode::Object;
        data.reset_mode_buttons();

        walker* target = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
        check(target != nullptr);
        if (target != nullptr)
        {
            // Every authorable team round-trips through a pick untouched:
            // this is the behaviour the fix must not disturb.
            for (int team = 0; team <= MAX_TEAM; ++team)
            {
                target->set_team_num(static_cast<unsigned char>(team));
                data.object_brush.set(target);
                check(data.object_brush.team == team);
            }

            // Picking a team byte above MAX_TEAM (the scenario loader clamps
            // those to team 0 on load, so nothing the editor saves can produce
            // one) must still leave the brush on an authorable team.
            for (const int raw_team : {128, 200, 255})
            {
                target->set_team_num(static_cast<unsigned char>(raw_team));
                data.object_brush.set(target);
                check(data.object_brush.team >= 0);
                check(data.object_brush.team <= MAX_TEAM);

                // ... and the team buttons keep cycling inside the range.
                data.activate_mode_button(&data.nextTeamButton);
                check(data.object_brush.team >= 0 &&
                      data.object_brush.team <= MAX_TEAM);
                data.activate_mode_button(&data.prevTeamButton);
                check(data.object_brush.team >= 0 &&
                      data.object_brush.team <= MAX_TEAM);

                // The byte a placement would stamp (set_team_num takes the
                // brush team through an unsigned char) is a team the level
                // format keeps instead of sanitizing away.
                check(static_cast<int>(static_cast<unsigned char>(
                          data.object_brush.team)) <= MAX_TEAM);
            }

            // A full wrap in both directions stays inside the range.
            data.object_brush.team = 0;
            for (int i = 0; i <= MAX_TEAM + 1; ++i)
            {
                data.activate_mode_button(&data.prevTeamButton);
                check(data.object_brush.team >= 0 &&
                      data.object_brush.team <= MAX_TEAM);
            }
            for (int i = 0; i <= MAX_TEAM + 1; ++i)
            {
                data.activate_mode_button(&data.nextTeamButton);
                check(data.object_brush.team >= 0 &&
                      data.object_brush.team <= MAX_TEAM);
            }

            data.level->remove_ob(target);
        }
        data.level->delete_objects();
    }

    check(mount_guard.restore());
    return failed_check == 0 ? 0 : -failed_check;
}

int level_editor_test_exercise_internal_helpers()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
        {
            failed_check = check_index;
            Log("level-editor internal check {} failed\n", check_index);
        }
    };
    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingPromptGuard prompt_guard;
    LevelEditorTestingYesNoGuard yes_no_guard;
    const std::string helper_campaign_id = "coverage.editor_helper";
    LevelEditorTestingMountGuard mount_guard;
    const auto mount_campaign_only = [&](const std::string& campaign_id) {
        const bool success = mount_guard.switch_to(campaign_id);
        check(success);
        return success;
    };

    mount_campaign_only("");
    restore_default_campaigns();
    mount_campaign_only("gladiator");
    delete_campaign(helper_campaign_id);

    Rect r;
    check(!r.contains(1, 1));

    Rectf rf_pos(10.0f, 10.0f, 5.0f, 5.0f);
    Rectf rf_neg(10.0f, 10.0f, -5.0f, -5.0f);
    Rectf rf_neg_w(10.0f, 10.0f, -5.0f, 5.0f);
    Rectf rf_neg_h(10.0f, 10.0f, 5.0f, -5.0f);
    check(rf_pos.contains(12.0f, 12.0f));
    check(rf_neg.contains(8.0f, 8.0f));
    check(rf_neg_w.contains(8.0f, 12.0f));
    check(rf_neg_h.contains(12.0f, 8.0f));
    SimpleButton btn("X", 0, 0, 20, 10);
    check(btn.contains(1, 1));
    btn.set_colors_disabled();
    check(btn.text_color == 3 && btn.base_color == 10 &&
          btn.high_color == 12 && btn.shadow_color == 14);
    btn.set_colors_active();
    check(btn.text_color == static_cast<unsigned char>(WHITE) &&
          btn.base_color == static_cast<unsigned char>(ORANGE_START) &&
          btn.high_color == static_cast<unsigned char>(ORANGE_START + 3) &&
          btn.shadow_color == static_cast<unsigned char>(ORANGE_START + 5));

    EditorObjectBrush brush;
    brush.set(nullptr);
    check(brush.order == Order::Living && brush.family == 0);
    check(std::string(decor_short_label(-1)) == "?");
    check(std::string(decor_short_label(DECOR_MAX)) == "?");
    SelectionInfo null_selection(nullptr);
    check(!null_selection.valid && null_selection.get_object(nullptr) == nullptr);

    LevelEditorData data;
    check(data.level != nullptr);
    if (data.level != nullptr)
    {
        backgrounds().assign(kDefaultBackgrounds.begin(),
                             kDefaultBackgrounds.end());
        object_pane().clear();
        object_pane().push_back({Order::Living, FAMILY_SOLDIER});
        object_pane().push_back({Order::Generator, FAMILY_TENT});
        object_pane().push_back({Order::Treasure, FAMILY_GOLD_BAR});
        object_pane().push_back({Order::Weapon, FAMILY_KNIFE});

        data.level->create_new_grid();
        // Avoid smoother/radar update paths in this helper; those are exercised elsewhere
        // and have global UI dependencies that make this test nondeterministic.
        std::fill_n(data.level->world().grid.data.get(),
                    data.level->world().grid.w * data.level->world().grid.h,
                    static_cast<unsigned char>(1));
        data.set_terrain(0, 0, PIX_GRASS2);
        check(data.get_terrain(0, 0) == PIX_GRASS2);
        check(data.get_terrain(-1, -1) == 0);
        // A mission: Ctrl+PageUp's add_level_above puts an interior level of
        // air, the entry level's size, above the edited level, links the two
        // both ways with offset 0 and edits it; each level paints its own
        // grid.
        eds().current_level = 0;
        GameWorld& entry = data.level->world();
        check(data.add_level_above());
        check(og::mission::level_count(entry) == 2);
        check(eds().current_level == 1);
        check(&data.edited_level() != &entry);
        {
            GameWorld& upper = data.edited_level();
            check((upper.type & GameWorld::TYPE_INTERIOR) != 0);
            check(upper.grid.w == entry.grid.w && upper.grid.h == entry.grid.h);
            check(std::all_of(upper.grid.data.get(),
                              upper.grid.data.get() + upper.grid.w * upper.grid.h,
                              [](unsigned char tile) { return tile == PIX_AIR; }));
            check(upper.smoothers_in_sync());
            check(og::mission::level_above(entry) == &upper);
            check(og::mission::level_below(upper) == &entry);
            check(entry.above_link.dx == 0 && entry.above_link.dy == 0);
            check(upper.below_link.dx == 0 && upper.below_link.dy == 0);
            check(data.member_metadata.size() == 1 &&
                  data.member_metadata[0].grid_file ==
                      og::data::level_grid_name(upper.id));
            const std::vector<int> numbers = list_all_level_numbers();
            check(std::find(numbers.begin(), numbers.end(), upper.id) == numbers.end());
            data.set_terrain(1, 1, PIX_GLASS);
            check(data.get_terrain(1, 1) == PIX_GLASS);
            check(upper.grid.data[static_cast<std::size_t>(upper.grid.w + 1)] == PIX_GLASS);
        }
        eds().current_level = 0;
        check(data.get_terrain(1, 1) != PIX_GLASS);     // the entry level untouched
        // Ctrl+PageDown's remove_top_level takes the top level out (LIFO)
        // and edits the one under it; the entry level stays.
        eds().current_level = 1;
        const int removed_number = data.edited_level().id;
        check(data.remove_top_level());
        check(og::mission::level_count(entry) == 1);
        check(eds().current_level == 0);
        check(!entry.above_link.present());
        check(data.member_metadata.empty());
        check(data.removed_levels.size() == 1 &&
              data.removed_levels.front().first == removed_number);
        check(!data.remove_top_level());
        check(og::mission::level_count(entry) == 1);
        // An index that names no level edits the entry level.
        eds().current_level = 5;
        check(&data.edited_level() == &entry);
        eds().current_level = 0;
        // Westlands tiles: the default brush palette carries all 8 new ids
        // (grown 108 -> 116) and painting one round-trips the byte.
        check(kDefaultBackgrounds.size() == 116);
        for (const Sint32 pix : {PIX_SNOW1, PIX_SNOW2, PIX_LAVA1, PIX_LAVA2,
                                 PIX_MARSH1, PIX_MARSH2, PIX_ASH1, PIX_ASH2})
            check(std::find(kDefaultBackgrounds.begin(),
                            kDefaultBackgrounds.end(),
                            pix) != kDefaultBackgrounds.end());
        data.set_terrain(2, 2, PIX_LAVA1);
        check(data.get_terrain(2, 2) == PIX_LAVA1);
        // Tile layering: decor brush plumbing.
        // Erase with no plane allocated stays a no-op and does NOT allocate —
        // decor-free levels keep re-saving byte-identical (v9/v10 cascade).
        check(!data.level->world().decor.valid());
        check(!data.set_decor(0, 0, DECOR_NONE));
        check(!data.level->world().decor.valid());
        check(data.get_decor(0, 0) == DECOR_NONE);
        // First real paint lazily allocates the plane and writes the byte.
        check(data.set_decor(3, 3, DECOR_BOULDER_2));
        check(data.level->world().decor.valid());
        check(data.get_decor(3, 3) == DECOR_BOULDER_2);
        check(data.get_decor(4, 3) == DECOR_NONE);
        // Painting base under existing decor keeps the decor byte — the core
        // workflow the layering exists for (autotile ground under a torch).
        data.set_terrain(3, 3, PIX_DIRT_1);
        check(data.get_decor(3, 3) == DECOR_BOULDER_2);
        check(data.get_terrain(3, 3) == PIX_DIRT_1);
        // Guards: out-of-registry ids, and air/Z-stair base cells, refused.
        check(!data.set_decor(3, 3, DECOR_MAX));
        check(!data.set_decor(-1, -1, DECOR_TORCH1));
        data.set_terrain(5, 5, PIX_AIR);
        check(!data.set_decor(5, 5, DECOR_TORCH1));
        check(data.get_decor(5, 5) == DECOR_NONE);
        data.set_terrain(5, 5, PIX_ZSTAIR_UP);
        check(!data.set_decor(5, 5, DECOR_TORCH1));
        data.set_terrain(5, 5, PIX_ZSTAIR_DOWN);
        check(!data.set_decor(5, 5, DECOR_TORCH1));
        // ... but erasing those cells still works (writes 0).
        check(data.set_decor(5, 5, DECOR_NONE));
        data.set_terrain(5, 5, PIX_GRASS1);
        // Erase brings a painted byte back to 0.
        check(data.set_decor(3, 3, DECOR_NONE));
        check(data.get_decor(3, 3) == DECOR_NONE);
        // Per-level isolation: each level paints its own decor plane, lazily.
        check(data.set_decor(3, 3, DECOR_PEBBLES));
        check(data.add_level_above());
        check(eds().current_level == 1);
        check(!data.edited_level().decor.valid());
        check(data.get_decor(3, 3) == DECOR_NONE);          // the new level: empty
        // The new level is all air: decor refused until a solid base is
        // painted there.
        check(!data.set_decor(2, 2, DECOR_SHRUB));
        data.set_terrain(2, 2, PIX_GRASS1);
        check(data.set_decor(2, 2, DECOR_SHRUB));
        check(data.get_decor(2, 2) == DECOR_SHRUB);
        eds().current_level = 0;
        check(data.get_decor(2, 2) == DECOR_NONE);          // the entry level untouched
        check(data.get_decor(3, 3) == DECOR_PEBBLES);
        // Taking the level out drops it with its objects, from the entry
        // level too: the mission no longer finds them.
        {
            GameWorld* upper = og::mission::level_at(data.level->world(), 1);
            check(upper != nullptr);
            std::uint32_t upper_object_id = 0;
            if (upper != nullptr)
            {
                walker* upper_object = upper->add_ob(Order::Living, FAMILY_SOLDIER);
                check(upper_object != nullptr);
                if (upper_object != nullptr)
                    upper_object_id = upper_object->entity_id();
            }
            check(upper_object_id != 0 &&
                  og::mission::find_by_id(data.level->world(), upper_object_id) != nullptr);
            check(data.remove_top_level());
            check(og::mission::level_count(data.level->world()) == 1);
            check(og::mission::find_by_id(data.level->world(), upper_object_id) == nullptr);
        }
        data.clear_terrain();
	        check(data.get_terrain(0, 0) == 1);
	        // clear_terrain also zeroes this floor's decor plane.
	        check(data.get_decor(3, 3) == DECOR_NONE);
	        data.level->world().id = 1;
	        check(data.loadLevel(1));
	        check(data.reloadLevel());
	        check(data.loadCampaign("gladiator"));
        check(data.reloadCampaign());

        walker* inside = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
        check(inside != nullptr);
        if (inside != nullptr)
        {
            inside->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            SelectionInfo sel(inside);
            check(sel.get_object(&data.level->world()) == inside);
            SelectionInfo cleared(inside);
            cleared.clear();
            check(!cleared.valid && cleared.name.empty() && cleared.target == inside);
            walker* effect = data.level->add_fx_ob(Order::FX, FAMILY_KNIFE_BACK);
            check(effect != nullptr);
            if (effect != nullptr)
                effect->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            walker* weapon = data.level->add_weap_ob(Order::Weapon, FAMILY_KNIFE);
            check(weapon != nullptr);
            if (weapon != nullptr)
                weapon->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            std::vector<SelectionInfo> selection;
            Rectf area(static_cast<float>(inside->xpos() - 2),
                       static_cast<float>(inside->ypos() - 2),
                       static_cast<float>(inside->sizex() + 4),
                       static_cast<float>(inside->sizey() + 4));
            add_contained_objects_to_selection(data.level->world(), area, selection);
            check(is_in_selection(inside, selection));
            check(data.get_object(inside->xpos(), inside->ypos()) == inside);
        }

        data.mode = Mode::Terrain;
        data.reset_mode_buttons();
        check(data.mode_buttons.find(&data.terrainSmoothButton) != data.mode_buttons.end());
        data.activate_mode_button(&data.pickerButton);
        check(data.terrain_brush.picking);
        data.activate_mode_button(&data.pickerButton);
        check(!data.terrain_brush.picking);
        data.activate_mode_button(&data.terrainSmoothButton);
        check(!data.terrain_brush.use_smoothing);
        data.activate_mode_button(&data.terrainSmoothButton);
        check(data.terrain_brush.use_smoothing);
        // Decor toggle: Terrain-mode button flipping eds().decor_mode.
        check(data.mode_buttons.find(&data.decorButton) != data.mode_buttons.end());
        eds().decor_mode = false;
        data.activate_mode_button(&data.decorButton);
        check(eds().decor_mode);
        data.activate_mode_button(&data.decorButton);
        check(!eds().decor_mode);
        // Outside Terrain mode the decor toggle is inert.
        data.mode = Mode::Object;
        data.activate_mode_button(&data.decorButton);
        check(!eds().decor_mode);
        data.mode = Mode::Terrain;

        data.mode = Mode::Object;
        data.object_brush.snap_to_grid = true;
        data.reset_mode_buttons();
        data.activate_mode_button(&data.pickerButton);
        check(data.object_brush.picking);
        data.activate_mode_button(&data.pickerButton);
        check(!data.object_brush.picking);
        data.activate_mode_button(&data.gridSnapButton);
        check(!data.object_brush.snap_to_grid);

        data.object_brush.team = 0;
        data.activate_mode_button(&data.prevTeamButton);
        check(data.object_brush.team == MAX_TEAM);
        data.activate_mode_button(&data.nextTeamButton);
        check(data.object_brush.team == 0);
        data.activate_mode_button(&data.nextTeamButton);
        check(data.object_brush.team == 1);
        data.object_brush.team = 3;
        data.activate_mode_button(&data.prevTeamButton);
        check(data.object_brush.team == 2);

        data.mode = Mode::Select;
        data.level->delete_objects();
        data.selection.clear();
        walker* selected = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
        check(selected != nullptr);
        if (selected != nullptr)
        {
            selected->setxy(GRID_SIZE * 3, GRID_SIZE * 3);
            selected->set_team_num(0);
            selected->stats()->name = "Before";
            selected->stats()->set_level(1);
            selected->set_curdir(FACE_UP_LEFT);
            data.selection.push_back(SelectionInfo(selected));

            data.reset_mode_buttons();
            check(data.mode_buttons.find(&data.setNameButton) != data.mode_buttons.end());

            level_editor_testing_prompt_queue_clear();
            level_editor_testing_prompt_queue_push("After");
            data.activate_mode_button(&data.setNameButton);
            check(selected->stats()->name == "After");

            data.activate_mode_button(&data.prevTeamButton);
            check(selected->team_num() == MAX_TEAM);
	            data.activate_mode_button(&data.nextTeamButton);
	            check(selected->team_num() == 0);
	            selected->set_team_num(2);
	            data.activate_mode_button(&data.prevTeamButton);
	            check(selected->team_num() == 1);
	            selected->set_team_num(MAX_TEAM);
	            data.activate_mode_button(&data.nextTeamButton);
	            check(selected->team_num() == 0);
	            selected->set_team_num(2);
	            data.activate_mode_button(&data.nextTeamButton);
	            check(selected->team_num() == 3);
	            data.activate_mode_button(&data.prevLevelButton);
	            check(selected->stats()->level() == 1);
	            data.activate_mode_button(&data.nextLevelButton);
	            check(selected->stats()->level() == 2);
	            data.activate_mode_button(&data.prevLevelButton);
	            check(selected->stats()->level() == 1);
	            selected->stats()->set_level(3);
	            data.selection.front().level = selected->stats()->level();
	            data.activate_mode_button(&data.prevLevelButton);
	            check(selected->stats()->level() == 2);
	            data.selection.front().family = 0;
	            data.activate_mode_button(&data.prevClassButton);
	            check(!data.selection.empty() && data.selection.front().family >= 0);
	            data.selection.front().family = FAMILY_SOLDIER + 1;
	            data.activate_mode_button(&data.prevClassButton);
	            check(data.selection.front().family == FAMILY_SOLDIER);
	            data.selection.front().family = NUM_FAMILIES - 1;
	            data.activate_mode_button(&data.nextClassButton);
	            check(!data.selection.empty() && data.selection.front().family >= 0);
	            data.selection.front().family = FAMILY_SOLDIER;
	            data.activate_mode_button(&data.nextClassButton);
	            check(data.selection.front().family == FAMILY_SOLDIER + 1);
	            data.activate_mode_button(&data.facingButton);
	            check(selected->curdir() == FACE_UP);
	            selected->set_curdir(FACE_UP);
	            data.activate_mode_button(&data.facingButton);
	            check(selected->curdir() != FACE_UP);

	            // AI policy cycle button: ROAM -> GUARD -> HOLD -> ROAM on the
	            // authored act_type/guard_hold_post pair.
	            check(data.mode_buttons.find(&data.aiButton) != data.mode_buttons.end());
	            selected->set_act_type_state(ACT_RANDOM);
	            selected->set_guard_hold_post(false);
	            data.activate_mode_button(&data.aiButton);
	            check(selected->act_type() == ACT_GUARD && !selected->guard_hold_post());
	            data.activate_mode_button(&data.aiButton);
	            check(selected->act_type() == ACT_GUARD && selected->guard_hold_post());
	            data.activate_mode_button(&data.aiButton);
	            check(selected->act_type() == ACT_RANDOM && !selected->guard_hold_post());
	            // The select-panel info box shows the same three states.
	            check(std::string("ROAM") == editor_ai_policy_label(ACT_RANDOM, false));
	            check(std::string("GUARD") == editor_ai_policy_label(ACT_GUARD, false));
	            check(std::string("HOLD") == editor_ai_policy_label(ACT_GUARD, true));
	            // Non-Living selections neither drive nor receive the cycle:
	            // a weapon first in the list is skipped over.
	            walker* ai_weap = data.level->add_weap_ob(Order::Weapon, FAMILY_KNIFE);
	            check(ai_weap != nullptr);
	            if (ai_weap != nullptr)
	            {
	                ai_weap->setxy(GRID_SIZE * 5, GRID_SIZE * 5);
	                data.selection.insert(data.selection.begin(), SelectionInfo(ai_weap));
	                data.activate_mode_button(&data.aiButton);  // first Living drives: ROAM -> GUARD
	                check(selected->act_type() == ACT_GUARD && !selected->guard_hold_post());
	                check(ai_weap->act_type() != ACT_GUARD && !ai_weap->guard_hold_post());
	                // A selection with no Living at all is a no-op.
	                data.selection.erase(data.selection.begin() + 1);
	                data.activate_mode_button(&data.aiButton);
	                check(ai_weap->act_type() != ACT_GUARD && !ai_weap->guard_hold_post());
	                data.selection.clear();
	                data.selection.push_back(SelectionInfo(selected));
	                data.level->remove_ob(ai_weap);
	            }
	            selected->set_act_type_state(ACT_RANDOM);
	            selected->set_guard_hold_post(false);

	            // "Delay" prompt: authors the per-object wave timer in sim
	            // ticks. It must never dormant-ize while editing — a dormant
	            // walker is skipped by the obmap update, so it would stop
	            // being selectable and draggable in the editor.
	            check(data.mode_buttons.find(&data.delayButton) != data.mode_buttons.end());
	            level_editor_testing_prompt_queue_clear();
	            level_editor_testing_prompt_queue_push("900");
	            data.activate_mode_button(&data.delayButton);
	            check(selected->spawn_delay() == 900 && !selected->dormant());
	            // Out-of-range input clamps into the uint16 field either way.
	            level_editor_testing_prompt_queue_push("70000");
	            data.activate_mode_button(&data.delayButton);
	            check(selected->spawn_delay() == 65535);
	            level_editor_testing_prompt_queue_push("-5");
	            data.activate_mode_button(&data.delayButton);
	            check(selected->spawn_delay() == 0);
	            level_editor_testing_prompt_queue_push("360");
	            data.activate_mode_button(&data.delayButton);
	            check(selected->spawn_delay() == 360);
	            // 0 clears the delay again: the par-value prompt's `v > 0`
	            // guard would have made it unclearable.
	            level_editor_testing_prompt_queue_push("0");
	            data.activate_mode_button(&data.delayButton);
	            check(selected->spawn_delay() == 0 && !selected->dormant());
	            check(level_editor_testing_prompt_queue_ref().empty());
	            // A weapon selection neither offers the button nor takes a
	            // delay (a delay there would upgrade the saved file to v10
	            // for a field the loader ignores).
	            walker* delay_weap = data.level->add_weap_ob(Order::Weapon, FAMILY_KNIFE);
	            check(delay_weap != nullptr);
	            if (delay_weap != nullptr)
	            {
	                delay_weap->setxy(GRID_SIZE * 5, GRID_SIZE * 5);
	                data.selection.clear();
	                data.selection.push_back(SelectionInfo(delay_weap));
	                data.reset_mode_buttons();
	                check(data.mode_buttons.find(&data.delayButton) == data.mode_buttons.end());
	                level_editor_testing_prompt_queue_push("450");
	                data.activate_mode_button(&data.delayButton);
	                check(delay_weap->spawn_delay() == 0);
	                data.level->remove_ob(delay_weap);
	                data.selection.clear();
	                data.selection.push_back(SelectionInfo(selected));
	                data.reset_mode_buttons();
	            }
	            // Object mode edits the brush instead, and the brush stamps
	            // placed Livings/Generators (weapon brushes are left alone).
	            data.mode = Mode::Object;
	            data.object_brush.order = Order::Living;
	            data.object_brush.family = FAMILY_SOLDIER;
	            data.reset_mode_buttons();
	            check(data.mode_buttons.find(&data.delayButton) != data.mode_buttons.end());
	            level_editor_testing_prompt_queue_push("240");
	            data.activate_mode_button(&data.delayButton);
	            check(data.object_brush.spawn_delay == 240);
	            data.object_brush.order = Order::Treasure;
	            data.object_brush.family = FAMILY_GOLD_BAR;
	            data.reset_mode_buttons();
	            check(data.mode_buttons.find(&data.delayButton) == data.mode_buttons.end());
	            data.object_brush.order = Order::Living;
	            data.object_brush.family = FAMILY_SOLDIER;
	            data.object_brush.spawn_delay = 0;
	            data.mode = Mode::Select;
	            data.reset_mode_buttons();

	            MouseState& mouse = query_mouse_no_poll();
	            mouse.left = true;
	            data.rect_selecting = false;
	            data.dragging = false;
	            screen* motion_screen = og::runtime::current_session->myscreen_;
	            check(motion_screen != nullptr && motion_screen->viewob[0] != nullptr);
	            if (motion_screen != nullptr && motion_screen->viewob[0] != nullptr)
	            {
	                const int drag_screen_x = 160;
	                const int drag_screen_y = 160;
	                const int selected_world_x =
	                    drag_screen_x + data.level->level_visuals().topx - motion_screen->viewob[0]->xloc;
	                const int selected_world_y =
	                    drag_screen_y + data.level->level_visuals().topy - motion_screen->viewob[0]->yloc;
	                selected->setxy(selected_world_x, selected_world_y);
	                data.selection.front().set(selected);
	                check(!data.mouse_on_menus(drag_screen_x, drag_screen_y));
	                check(data.get_object(selected_world_x, selected_world_y) == selected);
	                eds().mouse_last_x = drag_screen_x;
	                eds().mouse_last_y = drag_screen_y;
	                data.mouse_motion(drag_screen_x, drag_screen_y, 3, 4);
	                check(data.dragging);
	                data.dragging = false;
	                data.mouse_motion(80, 80, 20, 20);
	                check(data.rect_selecting);
	            }
            mouse.left = false;

            data.selection.clear();
            data.selection.push_back(SelectionInfo(selected));
            data.dragging = true;
            mouse.left = true;
            data.mouse_motion(90, 90, 5, 6);
            mouse.left = false;
            check(data.selection.front().x == selected->xpos() &&
                data.selection.front().y == selected->ypos());
            data.dragging = false;

            data.rect_selecting = true;
            data.selection_rect = Rectf(static_cast<float>(selected->xpos() - 4),
                static_cast<float>(selected->ypos() - 4),
                static_cast<float>(selected->sizex() + 8),
                static_cast<float>(selected->sizey() + 8));
            bool done = false;
            data.mouse_up(160, 160, 160, 160, done);
            check(!data.rect_selecting && !data.selection.empty());

            data.activate_mode_button(&data.deleteButton);
            check(data.selection.empty());
        }

        data.mode = Mode::Terrain;
        data.reset_mode_buttons();
        data.terrain_brush.picking = true;
        data.set_terrain(2, 2, PIX_WATER1);
        data.pick_by_mouse(GRID_SIZE * 2, GRID_SIZE * 2);
        check(data.terrain_brush.terrain == PIX_WATER1);

        bool done = false;
        data.mouse_up(S_RIGHT + 1, PIX_TOP + 1, S_RIGHT + 1, PIX_TOP + 1, done);
        check(data.terrain_brush.terrain >= 0);

        // Decor mode: right-click pick reads the decor plane, and a click on
        // the picker pane selects a decor id (cell 0 with rowsdown 0 is the
        // eraser). Water base takes decor fine — decor only ever restricts.
        eds().decor_mode = true;
        const Sint32 base_brush_before_decor = data.terrain_brush.terrain;
        check(data.set_decor(2, 2, DECOR_BRAZIER));
        data.terrain_brush.picking = true;
        data.pick_by_mouse(GRID_SIZE * 2, GRID_SIZE * 2);
        check(data.terrain_brush.decor == DECOR_BRAZIER);
        eds().rowsdown = 0;
        data.mouse_up(S_RIGHT + 1, PIX_TOP + 1, S_RIGHT + 1, PIX_TOP + 1, done);
        check(data.terrain_brush.decor == DECOR_NONE);
        // Decor pick + pane click never touch the base brush.
        check(data.terrain_brush.terrain == base_brush_before_decor);
        check(data.set_decor(2, 2, DECOR_NONE)); // clean the loaded level again
        eds().decor_mode = false;

        data.mode = Mode::Object;
        data.reset_mode_buttons();
        data.object_brush.order = Order::Living;
        data.object_brush.family = FAMILY_SOLDIER;
        data.object_brush.snap_to_grid = true;
        data.object_brush.picking = false;
        data.mouse_up(140, 120, 140, 120, done);
        check(eds().levelchanged);
        data.object_brush.picking = true;
        data.pick_by_mouse(140, 120);
        check(!data.object_brush.picking || data.object_brush.family == FAMILY_SOLDIER);

        MouseState& menu_mouse = query_mouse_no_poll();
        menu_mouse.left = false;
        menu_mouse.right = false;
        auto click_button = [&](SimpleButton& button, bool expected_done = false) {
            bool menu_done = false;
            const int x = button.area.x + 1;
            const int y = button.area.y + 1;
            data.mouse_up(x, y, x, y, menu_done);
            check(menu_done == expected_done);
            return menu_done;
        };
        auto open_campaign_menu = [&] {
            data.current_menu.clear();
            click_button(data.campaignButton);
        };
        auto open_campaign_profile_menu = [&] {
            open_campaign_menu();
            click_button(data.campaignProfileButton);
        };
        auto open_campaign_details_menu = [&] {
            open_campaign_menu();
            click_button(data.campaignDetailsButton);
        };
        auto open_level_menu = [&] {
            data.current_menu.clear();
            click_button(data.levelButton);
        };
        auto open_level_profile_menu = [&] {
            open_level_menu();
            click_button(data.levelProfileButton);
        };
        auto open_level_details_menu = [&] {
            open_level_menu();
            click_button(data.levelDetailsButton);
        };
        auto open_level_goals_menu = [&] {
            open_level_menu();
            click_button(data.levelGoalsButton);
        };
        auto open_mode_menu = [&] {
            data.current_menu.clear();
            click_button(data.modeButton);
        };
        auto open_file_menu = [&] {
            data.current_menu.clear();
            click_button(data.fileButton);
        };
        auto open_file_campaign_menu = [&] {
            open_file_menu();
            click_button(data.fileCampaignButton);
        };
        auto open_file_level_menu = [&] {
            open_file_menu();
            click_button(data.fileLevelButton);
        };

        data.mode = Mode::Terrain;
        data.reset_mode_buttons();
        data.update_menu_buttons();
        check(data.mouse_on_menus(data.terrainSmoothButton.area.x + 1, data.terrainSmoothButton.area.y + 1));
        // The bottom-left strip the retired touch pan buttons used to claim
        // (x 9..54, y 149..194 -- PR #292 deleted the feature) is plain world:
        // mouse_on_menus must NOT swallow a click there, or every terrain
        // stroke in that corner would be eaten by a phantom menu.
        check(!data.mouse_on_menus(10, 160));
        check(!data.mouse_on_menus(200, 170));

        data.current_menu.clear();
        click_button(data.fileButton);
        click_button(data.fileButton);
        check(data.current_menu.empty());
        open_file_menu();
        open_file_campaign_menu();
        check(!data.current_menu.empty());

        const std::string previously_mounted_campaign = get_mounted_campaign();
        delete_campaign(helper_campaign_id);

        eds().levelchanged = 1;
        picker_testing_yes_or_no_queue_push(true);
        level_editor_testing_prompt_queue_push(helper_campaign_id.c_str());
        open_file_campaign_menu();
	        click_button(data.fileCampaignNewButton);
	        check(data.campaign->id == helper_campaign_id);
	        check(data.saveCampaignAs(helper_campaign_id));
	        check(data.saveLevelAs(3));

        // Build an isolated two-step sequential chain of blank scenarios.
        // Level 1 falls through to 2; level 2 has no successor and reports
        // the terminal diagnostic.
        check(data.saveLevelAs(2));
        check(data.saveLevelAs(3));
        const std::list<int> helper_levels = list_levels();
        check(helper_levels ==
              std::list<int>({1, 2, 3}));

        std::set<int> sequential_connected;
        std::list<std::string> sequential_problems;
        get_connected_level_exits(
            1, std::list<int>({1, 2}), sequential_connected,
            sequential_problems);
        check(sequential_connected == std::set<int>({1, 2}));
        check(sequential_problems ==
              std::list<std::string>({"Level 2 has no exits."}));

	        const auto drive_level_picker = [&](SimpleButton& choice) {
	                level_picker_testing_input_reset();
	                LevelEditorDialogDismissState dismiss_state;
	                LevelEditorTestingThread driver(
	                    SDL_CreateThread(
	                        level_editor_picker_driver,
	                        "level_editor_picker_driver", &dismiss_state),
	                    dismiss_state);
	                check(driver.valid());
	                if (!driver.valid())
	                    return false;

	                open_file_level_menu();
	                click_button(choice);

	                const int thread_result = driver.stop_and_join();
	                level_editor_clear_dialog_dismissal_events();
	                check(thread_result == 0);
                return thread_result == 0;
            };

        // Save As through the actual level picker and ENTER ID. The new ID
        // must be persisted, become current, and appear exactly once.
        level_editor_testing_prompt_queue_push("7");
        eds().levelchanged = 1;
        check(drive_level_picker(data.fileLevelSaveAsButton));
        check(data.level->world().id == 7);
        check(!eds().levelchanged);
        {
            const std::list<int> levels_after_save_as = list_levels();
            check(std::count(
                levels_after_save_as.begin(), levels_after_save_as.end(), 7) ==
                1);
        }

        // Load an exact listed scenario through the real ENTER ID flow.
        level_editor_testing_prompt_queue_push("1");
        eds().levelchanged = 0;
        const bool loaded_first =
            drive_level_picker(data.fileLevelLoadButton);
        check(loaded_first);
        check(data.level->world().id == 1);
        check(!eds().levelchanged);
        check(data.level->world().grid.w == 40);
        check(data.level->world().grid.h == 60);

        // An explicit missing positive ID exercises the failed-load outcome:
        // the level on screen keeps its own number and its size (a save
        // must not write it under the number that failed), authored dirty
        // state is retained, and a direct valid reload restores the exact
        // scenario.
        level_editor_testing_prompt_queue_push("9999");
        eds().levelchanged = 1;
        picker_testing_yes_or_no_queue_push(true);
        check(drive_level_picker(data.fileLevelLoadButton));
        check(data.level->world().id == 1);
        check(data.level->world().grid.w == 40 && data.level->world().grid.h == 60);
        check(eds().levelchanged == 1);
        check(data.loadLevel(1));
        check(data.level->world().id == 1);
        check(data.level->world().grid.w == 40);
        check(data.level->world().grid.h == 60);

        // Re-entering an existing campaign ID and declining overwrite must
        // leave the mounted package, editor model, and all level files exact.
        const std::list<int> levels_before_declined_overwrite = list_levels();
        level_editor_testing_prompt_queue_push(helper_campaign_id.c_str());
        eds().levelchanged = 0;
        check(picker_testing_yes_or_no_queue_remaining() == 0);
        open_file_campaign_menu();
        click_button(data.fileCampaignNewButton);
        check(data.campaign->id == helper_campaign_id);
        check(get_mounted_campaign() == helper_campaign_id);
        check(data.level->world().id == 1);
        check(list_levels() == levels_before_declined_overwrite);
        check(picker_testing_yes_or_no_queue_remaining() == 0);

	        // Decor paint → save → reload round-trip through the editor save
	        // path (paint promotes the file to v11; erasing downgrades it again
	        // and the reloaded level carries no plane). The byte-level format
	        // pins live in test_decor_format; this pins the editor plumbing.
	        eds().current_level = 0;
	        check(data.set_decor(4, 4, DECOR_TORCH2));
	        check(data.saveLevel());
	        check(data.reloadLevel());
	        check(data.get_decor(4, 4) == DECOR_TORCH2);
	        check(data.get_decor(5, 4) == DECOR_NONE);
	        check(data.set_decor(4, 4, DECOR_NONE));
	        check(data.saveLevel());
	        check(data.reloadLevel());
	        check(!data.level->world().decor.valid());
	        check(data.get_decor(4, 4) == DECOR_NONE);

	        open_file_campaign_menu();
        // The Campaign submenu is exactly these four entries. A dead entry
        // added back here would otherwise be "covered" by a fabricated menu
        // state no player can produce.
        check(data.current_menu.back().second ==
              std::set<SimpleButton*>{&data.fileCampaignNewButton,
                                      &data.fileCampaignLoadButton,
                                      &data.fileCampaignSaveButton,
                                      &data.fileCampaignSaveAsButton});
        click_button(data.fileCampaignSaveButton);
        check(!eds().campaignchanged);

        open_file_level_menu();
        check(!data.current_menu.empty());
        eds().levelchanged = 1;
        picker_testing_yes_or_no_queue_push(true);
        open_file_level_menu();
        click_button(data.fileLevelNewButton);
        check(eds().levelchanged);
        open_file_level_menu();
        click_button(data.fileLevelSaveButton);
        check(!eds().levelchanged);

        open_file_menu();
        bool quit_done = click_button(data.fileQuitButton, true);
        check(quit_done && data.current_menu.empty());

        open_file_menu();
        bool off_menu_done = false;
        data.mouse_up(220, 170, 220, 170, off_menu_done);
        check(!off_menu_done && data.current_menu.empty());

        data.dragging = true;
        bool drag_done = false;
        data.mouse_up(220, 170, 220, 170, drag_done);
        check(!drag_done && !data.dragging && data.current_menu.empty());

        mount_campaign_only(previously_mounted_campaign);

        open_campaign_menu();
        click_button(data.campaignInfoButton);
        open_campaign_menu();
        click_button(data.campaignButton);
        check(data.current_menu.empty());

        level_editor_testing_prompt_queue_clear();
        level_editor_testing_prompt_queue_push("Coverage Campaign");
        open_campaign_profile_menu();
        click_button(data.campaignProfileTitleButton);
        check(data.campaign->title == "Coverage Campaign");

        level_editor_testing_prompt_queue_push("Coverage Campaign Description");
        open_campaign_profile_menu();
        click_button(data.campaignProfileDescriptionButton);
        check(!data.campaign->description.empty());

        // The legacy icon command remains hidden from the normal submenu, but
        // its action must still report the exact unsupported-operation popup.
        data.current_menu.clear();
        data.current_menu.push_back(std::make_pair(
            &data.campaignProfileButton,
            std::set<SimpleButton*>{&data.campaignProfileIconButton}));
        trace_clear();
        click_button(data.campaignProfileIconButton);
        check(trace_count("popup") == 1);
        check(trace_contains(
            "popup", "Edit Icon: Not yet implemented."));

        level_editor_testing_prompt_queue_push("Coverage Authors");
        open_campaign_profile_menu();
        click_button(data.campaignProfileAuthorsButton);
        check(data.campaign->authors == "Coverage Authors");

        level_editor_testing_prompt_queue_push("Coverage Contributors");
        open_campaign_profile_menu();
        click_button(data.campaignProfileContributorsButton);
        check(data.campaign->contributors == "Coverage Contributors");

        level_editor_testing_prompt_queue_push("9.9");
        open_campaign_details_menu();
        click_button(data.campaignDetailsVersionButton);
        check(data.campaign->version == "9.9");

        level_editor_testing_prompt_queue_push("42");
        open_campaign_details_menu();
        click_button(data.campaignDetailsSuggestedPowerButton);
        check(data.campaign->suggested_power == 42);

        level_editor_testing_prompt_queue_push("1");
        open_campaign_details_menu();
        click_button(data.campaignDetailsFirstLevelButton);
        check(data.campaign->first_level == 1);

        open_campaign_menu();
        click_button(data.campaignValidateButton);

        // An invalid start leaves every real scenario disconnected.
        // The popup must retain the first six concrete diagnostics and report
        // the exact number truncated, while leaving campaign data untouched.
        const std::list<int> validation_levels = list_levels();
        check(validation_levels.size() > 6);
        if (validation_levels.size() > 6)
        {
            const int valid_first_level = data.campaign->first_level;
            data.campaign->first_level = 9999;
            trace_clear();
            open_campaign_menu();
            click_button(data.campaignValidateButton);
            check(trace_count("popup") == 1);
            check(trace_contains(
                "popup",
                "Validate Campaign: Level 9999 failed to load."));
            check(trace_contains(
                "popup",
                std::format(
                    "Level {} is not connected.",
                    validation_levels.front()).c_str()));
            check(trace_contains(
                "popup",
                std::format(
                    "{} more problems...",
                    static_cast<int>(validation_levels.size()) - 5).c_str()));
            check(data.campaign->first_level == 9999);
            check(list_levels() == validation_levels);
            data.campaign->first_level = valid_first_level;
        }

        open_level_menu();
        click_button(data.levelInfoButton);

        level_editor_testing_prompt_queue_push("Coverage Level");
        open_level_profile_menu();
        click_button(data.levelProfileTitleButton);
        check(data.level->world().title == "Coverage Level");

        level_editor_testing_prompt_queue_push("Coverage Level Description");
        open_level_profile_menu();
        click_button(data.levelProfileDescriptionButton);
        check(!data.level->description.empty());

        level_editor_testing_prompt_queue_push("77");
        open_level_details_menu();
        click_button(data.levelDetailsParValueButton);
        check(data.level->world().par_value == 77);

        level_editor_testing_prompt_queue_push("88");
        open_level_details_menu();
        click_button(data.levelDetailsTimeLimitButton);
        check(data.level->world().time_bonus_limit == 88);

        level_editor_testing_prompt_queue_push("2");
        level_editor_testing_prompt_queue_push("2");
        open_level_details_menu();
        click_button(data.levelDetailsMapSizeButton);
        level_editor_testing_prompt_queue_push("6");
        level_editor_testing_prompt_queue_push("6");
        open_level_details_menu();
        click_button(data.levelDetailsMapSizeButton);
        check(data.level->world().grid.w == 6 && data.level->world().grid.h == 6);

        // Both byte-limit diagnostics are emitted together and the grid is
        // byte-for-byte untouched by a rejected oversized request.
        const std::vector<unsigned char> grid_before_oversize(
            data.level->world().grid.data.get(),
            data.level->world().grid.data.get() +
                data.level->world().grid.w * data.level->world().grid.h);
        trace_clear();
        level_editor_testing_prompt_queue_push("256");
        level_editor_testing_prompt_queue_push("300");
        open_level_details_menu();
        click_button(data.levelDetailsMapSizeButton);
        check(data.level->world().grid.w == 6 &&
              data.level->world().grid.h == 6);
        check(std::equal(
            grid_before_oversize.begin(), grid_before_oversize.end(),
            data.level->world().grid.data.get()));
        check(trace_contains("popup", "Width is too big (max 255)."));
        check(trace_contains("popup", "Height is too big (max 255)."));

        // Declining deletion of an out-of-bounds object makes a shrink fully
        // atomic: dimensions, bytes, and object identity all survive.
        walker* outside_resize =
            data.level->add_ob(Order::Living, FAMILY_ORC);
        check(outside_resize != nullptr);
        if (outside_resize != nullptr)
        {
            outside_resize->setxy(GRID_SIZE * 5, GRID_SIZE * 5);
            const std::size_t object_count_before_resize =
                data.level->world().oblist.size();
            check(picker_testing_yes_or_no_queue_remaining() == 0);
            picker_testing_yes_or_no_queue_push(false);
            level_editor_testing_prompt_queue_push("3");
            level_editor_testing_prompt_queue_push("3");
            LevelEditorDialogDismissState dismiss_state;
            LevelEditorTestingThread dismiss_resize(
                SDL_CreateThread(
                    level_editor_dialog_dismiss_driver,
                    "level_editor_dialog_dismiss", &dismiss_state),
                dismiss_state);
            check(dismiss_resize.valid());
            if (dismiss_resize.valid())
            {
                open_level_details_menu();
                click_button(data.levelDetailsMapSizeButton);
                const int dismiss_result = dismiss_resize.stop_and_join();
                level_editor_clear_dialog_dismissal_events();
                check(dismiss_result == 0);
            }
            else
            {
                picker_testing_yes_or_no_queue_clear();
                level_editor_testing_prompt_queue_ref().clear();
            }
            check(picker_testing_yes_or_no_queue_remaining() == 0);
            check(data.level->world().grid.w == 6 &&
                  data.level->world().grid.h == 6);
            check(std::equal(
                grid_before_oversize.begin(), grid_before_oversize.end(),
                data.level->world().grid.data.get()));
            check(data.level->world().oblist.size() ==
                  object_count_before_resize);
            check(std::any_of(
                data.level->world().oblist.begin(),
                data.level->world().oblist.end(),
                [outside_resize](const auto& candidate) {
                    return candidate.get() == outside_resize;
                }));
            data.level->remove_ob(outside_resize);
        }

        const short type_before = data.level->world().type;
        open_level_goals_menu();
        click_button(data.levelGoalsEnemiesButton);
        click_button(data.levelGoalsGeneratorsButton);
        click_button(data.levelGoalsNPCsButton);
        check(data.level->world().type != type_before);

        open_level_menu();
        click_button(data.levelResmoothButton);
        picker_testing_yes_or_no_queue_push(true);
        open_level_menu();
        click_button(data.levelDeleteTerrainButton);
        picker_testing_yes_or_no_queue_push(true);
        open_level_menu();
        click_button(data.levelDeleteObjectsButton);
        check(data.level->world().oblist.empty());

        // On a mission of two levels every tool of the Level menu acts on the
        // level being edited, standing on the entry level and then on the
        // level above, and leaves the other level as it was (its size, its
        // tiles, its objects). The mission keeps both levels throughout.
        {
            GameWorld& root = data.level->world();
            check(og::mission::level_count(root) == 1);
            check(data.add_level_above());
            GameWorld* const upper = og::mission::level_at(root, 1);
            check(upper != nullptr);
            struct LevelPicture
            {
                int w = 0;
                int h = 0;
                std::vector<unsigned char> tiles;
                std::vector<const walker*> objects;
                bool operator==(const LevelPicture&) const = default;
            };
            const auto picture = [](const GameWorld& level) {
                LevelPicture shot;
                shot.w = level.grid.w;
                shot.h = level.grid.h;
                shot.tiles.assign(level.grid.data.get(),
                                  level.grid.data.get() + level.grid.w * level.grid.h);
                for (const auto& uptr : level.oblist)
                    shot.objects.push_back(uptr.get());
                return shot;
            };
            const auto tile_at = [](const GameWorld& level, int x, int y) {
                return static_cast<int>(
                    level.grid.data[static_cast<std::size_t>(y * level.grid.w + x)]);
            };
            const auto all_grass = [](const GameWorld& level) {
                return std::all_of(level.grid.data.get(),
                                   level.grid.data.get() + level.grid.w * level.grid.h,
                                   [](unsigned char tile) {
                                       return tile == PIX_GRASS1 || tile == PIX_GRASS2 ||
                                              tile == PIX_GRASS3 || tile == PIX_GRASS4;
                                   });
            };
            // Both levels still in the mission, in their places (the level
            // above would be gone with a mission dropped from the entry level).
            const auto mission_kept = [&root, upper] {
                return og::mission::level_count(root) == 2 &&
                       og::mission::level_at(root, 1) == upper &&
                       og::mission::level_above(root) == upper;
            };
            for (int index = 0; upper != nullptr && index < 2; ++index)
            {
                eds().current_level = index;
                GameWorld& edited = data.edited_level();
                GameWorld& other = (index == 0) ? *upper : root;
                check(&edited == ((index == 0) ? &root : upper));
                // Each level holds a soldier and a lone carpet tile.
                for (GameWorld* level : {&root, upper})
                {
                    walker* soldier = level->add_ob(Order::Living, FAMILY_SOLDIER);
                    check(soldier != nullptr);
                    if (soldier != nullptr)
                        soldier->setxy(GRID_SIZE, GRID_SIZE);
                    level->grid.data[static_cast<std::size_t>(2 * level->grid.w + 2)] =
                        PIX_CARPET_M;
                }
                const LevelPicture other_before = picture(other);
                check(other_before.objects.size() == 1);

                // Resmooth: the edited level's lone carpet takes its edges.
                open_level_menu();
                click_button(data.levelResmoothButton);
                check(tile_at(edited, 2, 2) == PIX_CARPET_SMALL_TINY);
                check(picture(other) == other_before);

                // Clear all terrain: the edited level is grass, objects kept.
                const std::size_t edited_objects = edited.oblist.size();
                check(edited_objects > 0);
                picker_testing_yes_or_no_queue_push(true);
                open_level_menu();
                click_button(data.levelDeleteTerrainButton);
                check(all_grass(edited));
                check(edited.oblist.size() == edited_objects);
                check(picture(other) == other_before);

                // Clear all objects: the edited level's objects go, the other
                // level keeps its own, and the mission keeps both levels.
                picker_testing_yes_or_no_queue_push(true);
                open_level_menu();
                click_button(data.levelDeleteObjectsButton);
                const bool kept = mission_kept();
                check(kept);
                if (!kept)
                    break;
                check(edited.oblist.empty());
                check(data.member_metadata.size() == 1);
                check(picture(other) == other_before);

                // Map size: the edited level grows, the other keeps its size.
                const int grown_w = edited.grid.w + 1 + index;
                const int grown_h = edited.grid.h + 2 - index;
                level_editor_testing_prompt_queue_push(std::to_string(grown_w).c_str());
                level_editor_testing_prompt_queue_push(std::to_string(grown_h).c_str());
                LevelEditorDialogDismissState resize_dismiss;
                LevelEditorTestingThread resize_driver(
                    SDL_CreateThread(
                        level_editor_dialog_dismiss_driver,
                        "level_editor_mission_resize", &resize_dismiss),
                    resize_dismiss);
                check(resize_driver.valid());
                if (resize_driver.valid())
                {
                    open_level_details_menu();
                    click_button(data.levelDetailsMapSizeButton);
                    const int resize_result = resize_driver.stop_and_join();
                    level_editor_clear_dialog_dismissal_events();
                    check(resize_result == 0);
                }
                else
                    level_editor_testing_prompt_queue_ref().clear();
                check(edited.grid.w == grown_w && edited.grid.h == grown_h);
                check(picture(other) == other_before);
                check(mission_kept());
            }
            // Back to a lone entry level of the size the checks below use,
            // with no objects.
            if (upper != nullptr && mission_kept())
            {
                eds().current_level = 1;
                check(data.remove_top_level());
            }
            check(og::mission::level_count(root) == 1);
            eds().current_level = 0;
            root.resize_grid(6, 6);
            data.drop_mismatched_decor_planes();
            root.delete_level_objects();
            data.restart_minimap();
        }

        open_mode_menu();
        click_button(data.modeObjectButton);
        check(data.mode == Mode::Object);
        open_mode_menu();
        click_button(data.modeSelectButton);
        check(data.mode == Mode::Select);
        open_mode_menu();
        click_button(data.modeTerrainButton);
        check(data.mode == Mode::Terrain);

        screen* scr = og::runtime::current_session->myscreen_;
        check(scr != nullptr && scr->viewob[0] != nullptr);
        if (scr != nullptr && scr->viewob[0] != nullptr)
        {
            const auto capture_framebuffer = [&] {
                const int width = scr->canvas_w();
                const int height = scr->canvas_h();
                std::vector<unsigned char> pixels;
                pixels.reserve(static_cast<std::size_t>(width) *
                               static_cast<std::size_t>(height) * 3u);
                for (int y = 0; y < height; ++y)
                {
                    for (int x = 0; x < width; ++x)
                    {
                        Uint8 red = 0;
                        Uint8 green = 0;
                        Uint8 blue = 0;
                        scr->get_pixel(x, y, &red, &green, &blue);
                        pixels.push_back(red);
                        pixels.push_back(green);
                        pixels.push_back(blue);
                    }
                }
                return pixels;
            };
            const auto changes_framebuffer = [&](const auto& render) {
                scr->clearbuffer();
                const std::vector<unsigned char> before = capture_framebuffer();
                render();
                return capture_framebuffer() != before;
            };

            SimpleButton centered_button("CENTER", 20, 20, 80, 20);
            centered_button.centered = true;
            check(changes_framebuffer([&] { centered_button.draw(scr); }));

            walker* draw_selected = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
            check(draw_selected != nullptr);
            if (draw_selected != nullptr)
            {
                draw_selected->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
                draw_selected->set_team_num(0);
                draw_selected->stats()->name = "Drawn";
                data.selection.clear();
                data.selection.push_back(SelectionInfo(draw_selected));
                data.mode = Mode::Select;
                data.reset_mode_buttons();
                data.rect_selecting = true;
                data.selection_rect = Rectf(40.0f, 40.0f, -20.0f, -20.0f);
                check(changes_framebuffer([&] { data.draw(scr); }));
                data.rect_selecting = false;
                check(changes_framebuffer([&] { data.display_panel(scr); }));
                check(!data.selection.empty());
            }

            data.selection.clear();
            for (int idx = 0; idx < 7; ++idx)
            {
                walker* multi = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
                if (multi != nullptr)
                {
                    multi->setxy(GRID_SIZE * (idx + 1), GRID_SIZE * 2);
                    multi->stats()->name = std::format("Sel{}", idx);
                    data.selection.push_back(SelectionInfo(multi));
                }
            }
            data.mode = Mode::Select;
            data.reset_mode_buttons();
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            data.selection.clear();

            data.mode = Mode::Object;
            data.reset_mode_buttons();
            const auto gore_overrides_before = cfg.overrides;
            cfg.apply_override("effects", "gore", "on");
            MouseState& panel_mouse = query_mouse_no_poll();
            panel_mouse.left = false;
            panel_mouse.right = false;
            panel_mouse.x = 120;
            panel_mouse.y = 90;
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            data.object_brush.snap_to_grid = false;
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            cfg.overrides = gore_overrides_before;
            data.mode = Mode::Terrain;
            data.reset_mode_buttons();
            data.terrain_brush.terrain = -1;
            data.terrain_brush.decor = DECOR_MAX;
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            check(data.terrain_brush.terrain == PIX_GRASS1);
            check(data.terrain_brush.decor == DECOR_NONE);
            check(data.mode == Mode::Terrain);

            // "Level k/n" by the minimap for a stack of more than one level,
            // nothing for a level alone.
            const auto panel_frame = [&] {
                scr->clearbuffer();
                data.display_panel(scr);
                return capture_framebuffer();
            };
            const std::vector<unsigned char> lone_frame = panel_frame();
            check(data.add_level_above());
            const std::vector<unsigned char> upper_frame = panel_frame();
            check(upper_frame != lone_frame);
            eds().current_level = 0;
            const std::vector<unsigned char> entry_frame = panel_frame();
            check(entry_frame != upper_frame && entry_frame != lone_frame);
            check(data.remove_top_level());
            check(panel_frame() == lone_frame);
            // Taking out the level being edited brings the editor, and the
            // minimap with it, back to the entry level, though a mission of
            // one level no longer bakes its minimap on its own.
            check(data.add_level_above());
            check(panel_frame() != lone_frame);
            check(data.remove_top_level());
            check(&data.edited_level() == &data.level->world());
            check(panel_frame() == lone_frame);

            // The view scope the editor draws in: the pane shows the level
            // edited, in the authoring view, and both come back after it; an
            // index that names no level leaves the pane its own level.
            viewscreen* view = scr->viewob[0].get();
            check(data.add_level_above());
            GameWorld* upper = og::mission::level_at(data.level->world(), 1);
            {
                EditedLevelView shown(view, 1);
                check(&view->shown_level(data.level->world()) == upper);
                check(view->editor_authoring_view_);
            }
            check(view->editor_level_ == -1 && !view->editor_authoring_view_);
            walker* const saved_control = view->control;
            view->control = nullptr;
            {
                EditedLevelView shown(view, 7);
                check(&view->shown_level(data.level->world()) == &data.level->world());
            }
            view->control = saved_control;
            check(data.remove_top_level());
            eds().current_level = 0;

            // Decor mode: draw the decor picker pane + brush preview (sprite
            // when the decor art is loaded, label fallback otherwise) for
            // both a normal id and the eraser.
            eds().decor_mode = true;
            data.reset_mode_buttons();
            data.terrain_brush.decor = DECOR_TORCH1;
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            data.terrain_brush.decor = DECOR_NONE;
            check(changes_framebuffer([&] { data.display_panel(scr); }));
            eds().decor_mode = false;
            data.reset_mode_buttons();
            check(data.mode == Mode::Terrain);
        }
        check(level_editor_testing_prompt_queue_ref().empty());
        check(picker_testing_yes_or_no_queue_remaining() == 0);
    }
    check(mount_guard.restore());
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    delete_campaign(helper_campaign_id);
    check(get_mounted_campaign() == mount_guard.initially_mounted());

    return failed_check == 0 ? 0 : -failed_check;
}

// End-to-end round-trip on MIGRATED stock content: load a gladiator level
// whose decor plane was produced by tools/grid_migrate (scen1 carries exactly
// 20 DECOR_BOULDER_1 cells over contextual grass bases), repaint one decor
// cell through the editor brush plumbing, save through the editor's
// unpack/save_level/repack path, reload, and verify. All edits land in an
// isolated COPY campaign: saveCampaignAs never switches the PhysFS mount, so
// the copy is mounted explicitly before the first save — otherwise saveLevel
// would repack the user's gladiator shadow and contaminate every later test.
int level_editor_test_decor_migrated_roundtrip()
{
    int check_index = 0;
    int failed_check = 0;
    const auto check = [&check_index, &failed_check](bool condition) {
        ++check_index;
        if (!condition && failed_check == 0)
            failed_check = check_index;
    };
    LevelEditorTestingStateGuard editor_state_guard;
    const std::string copy_id = "coverage.decor_migrated";
    LevelEditorTestingMountGuard mount_guard;
    const auto mount_campaign_only = [&](const std::string& campaign_id) {
        const bool success = mount_guard.switch_to(campaign_id);
        check(success);
        return success;
    };

    mount_campaign_only("");
    restore_default_campaigns();
    mount_campaign_only("gladiator");
    delete_campaign(copy_id);

    {
        LevelEditorData data;
        check(data.level != nullptr);
        if (data.level != nullptr)
        {
            check(data.loadCampaign("gladiator"));
            check(data.loadLevel(1));
            eds().current_level = 0;
            eds().decor_mode = false;

            // Migrated package pins: scen1's 20 legacy PIX_BOULDER_1 tiles
            // became DECOR_BOULDER_1 cells, the first at tile (10, 0).
            check(data.level->world().decor.valid());
            const auto count_decor = [&data](unsigned char id) {
                const PixieData& g = data.level->world().grid;
                int n = 0;
                for (int y = 0; y < g.h; ++y)
                    for (int x = 0; x < g.w; ++x)
                        if (data.get_decor(x, y) == id)
                            ++n;
                return n;
            };
            check(count_decor(DECOR_BOULDER_1) == 20);
            check(data.get_decor(10, 0) == DECOR_BOULDER_1);
            // The base under the boulder is a mapping product (the boulder
            // contextual-base whitelist), never the legacy combined byte.
            const unsigned char base = data.get_terrain(10, 0);
            check(base == PIX_GRASS2 || base == PIX_GRASS3 ||
                  base == PIX_GRASS_DARK_1 || base == PIX_GRASS_LIGHT_1 ||
                  base == PIX_DIRT_1 || base == PIX_DIRT_DARK_1 ||
                  base == PIX_SNOW1 || base == PIX_ASH1);

            // Isolate, then switch the mount to the copy (see header note).
            check(data.saveCampaignAs(copy_id));
            mount_campaign_only(copy_id);
            check(get_mounted_campaign() == copy_id);

            // Repaint one decor cell, then round-trip the editor save path.
            check(data.set_decor(10, 0, DECOR_BOULDER_2));
            check(data.saveLevel());
            check(data.reloadLevel());
            check(data.get_decor(10, 0) == DECOR_BOULDER_2);
            check(data.get_terrain(10, 0) == base);     // base grid untouched
            check(count_decor(DECOR_BOULDER_1) == 19);  // the rest survived
            check(count_decor(DECOR_BOULDER_2) == 1);
            check(data.get_decor(4, 6) == DECOR_BOULDER_1);

            // Erase the repainted cell: the other 19 keep the file at v11,
            // and the erase itself round-trips.
            check(data.set_decor(10, 0, DECOR_NONE));
            check(data.saveLevel());
            check(data.reloadLevel());
            check(data.get_decor(10, 0) == DECOR_NONE);
            check(count_decor(DECOR_BOULDER_1) == 19);
            check(data.level->world().decor.valid());
        }
    }

    check(mount_guard.restore());
    check(get_mounted_campaign() == mount_guard.initially_mounted());
    delete_campaign(copy_id);
    check(get_mounted_campaign() == mount_guard.initially_mounted());

    return failed_check == 0 ? 0 : -failed_check;
}

// The info panel's name row for a SINGLE selection. A named Living writes
// its name on row 0 and its family label on row 1; a nameless one has
// nothing to write on row 0, and Jonathan Dearborn's 2013 arm meant to
// leave that row blank so the rest of the box keeps its place. Renders the
// same soldier named and nameless and compares the two 8-pixel row bands
// inside the info box, plus a single-treasure render that pins the guard to
// Order::Living (a treasure's name is ALWAYS empty, and its family label
// must stay on row 0).
//
// Returns the number of checks that passed; the caller pins the count.
int level_editor_test_nameless_selection_panel_rows()
{
    int passed = 0;
    const auto check = [&passed](bool condition) {
        if (condition)
            ++passed;
    };

    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    if (!mount_guard.switch_to("gladiator"))
        return -1;

    screen* scr = og::runtime::current_session->myscreen_;
    if (scr == nullptr || scr->viewob[0] == nullptr)
        return -2;

    LevelEditorData data;
    if (!data.loadCampaign("gladiator") || !data.loadLevel(1))
        return -3;
    data.level->delete_objects();
    data.level->create_new_grid();
    data.level->set_draw_pos(0, 0);
    eds().current_level = 0;
    eds().decor_mode = false;

    // One 8-pixel text row of the info box, sampled strictly INSIDE the box
    // the panel draws at draw_button(lm-4, L_D(-1)+4, 315, L_D(7)-2): x1=241,
    // x2=315, so 245..314 never touches a border column.
    const auto row_band = [&scr](int row) {
        std::vector<unsigned char> pixels;
        for (int y = L_D(row); y < L_D(row) + 8; ++y)
        {
            for (int x = 245; x < 315; ++x)
            {
                Uint8 red = 0;
                Uint8 green = 0;
                Uint8 blue = 0;
                scr->get_pixel(x, y, &red, &green, &blue);
                pixels.push_back(red);
                pixels.push_back(green);
                pixels.push_back(blue);
            }
        }
        return pixels;
    };

    data.mode = Mode::Select;
    data.reset_mode_buttons();

    walker* guy = data.level->add_ob(Order::Living, FAMILY_SOLDIER);
    if (guy == nullptr)
        return -4;
    guy->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    guy->set_team_num(0);

    // Render A: the same guy with a name.
    guy->stats()->name = "Rembrandt";
    data.selection.clear();
    data.selection.push_back(SelectionInfo(guy));
    scr->clearbuffer();
    data.display_panel(scr);
    const std::vector<unsigned char> named_row0 = row_band(0);
    const std::vector<unsigned char> named_row1 = row_band(1);

    // Render B: the same guy with no name.
    guy->stats()->name = "";
    data.selection.clear();
    data.selection.push_back(SelectionInfo(guy));
    scr->clearbuffer();
    data.display_panel(scr);
    const std::vector<unsigned char> nameless_row0 = row_band(0);
    const std::vector<unsigned char> nameless_row1 = row_band(1);
    // Row 5 is past every line a single Living selection writes (family,
    // level, AI), so it is the box's blank interior fill.
    const std::vector<unsigned char> blank_row = row_band(5);

    check(named_row1 == nameless_row1);   // 1: family label on the same row
    check(nameless_row0 == blank_row);    // 2: the nameless name row is blank
    check(named_row0 != nameless_row0);   // 3: the two renders really differ

    // Render C: a single TREASURE selection. Its name is empty too, but the
    // skipped row is a Living affordance -- the gold bar's family label stays
    // on row 0.
    walker* gold = data.level->add_ob(Order::Treasure, FAMILY_GOLD_BAR);
    if (gold == nullptr)
        return -5;
    gold->setxy(GRID_SIZE * 4, GRID_SIZE * 4);
    data.selection.clear();
    data.selection.push_back(SelectionInfo(gold));
    scr->clearbuffer();
    data.display_panel(scr);
    check(row_band(0) != row_band(5));    // 4: treasure label still on row 0

    data.selection.clear();
    data.level->delete_objects();
    mount_guard.restore();
    return passed;
}

// The generated-scenario warning latch, driven through the editor's own load
// path on a scratch LevelEditorData -- the File > Campaign > Load sequence
// (mount, loadCampaign, loadLevel), then File > Level > Reload. One character
// per step: 'W' the "Generated scenario" popup fired, '.' it stayed silent,
// 'x' the step's load failed. Steps: open first_id's level 1, reload it, open
// second_id's level 1.
std::string level_editor_testing_generated_warnings(
    const std::string& first_id, const std::string& second_id)
{
    LevelEditorTestingStateGuard editor_state_guard;
    LevelEditorTestingMountGuard mount_guard;
    LevelEditorData data;
    std::string steps;
    const auto step = [&steps](bool loaded) {
        steps += !loaded ? 'x'
                 : trace_contains("popup", "Generated scenario") ? 'W'
                                                                 : '.';
        trace_clear();
    };
    trace_clear();
    step(mount_guard.switch_to(first_id) && data.loadCampaign(first_id) &&
         data.loadLevel(1));
    step(data.reloadLevel());
    step(mount_guard.switch_to(second_id) && data.loadCampaign(second_id) &&
         data.loadLevel(1));
    data.level->delete_objects();
    mount_guard.restore();
    return steps;
}

// Issue #12 seams. The editor's LevelEditorData is a function-local static
// inside level_editor() with its own LevelRuntimeData (and therefore its own
// GameWorld), so a test that drives the real event loop has no other handle on
// the level it just edited. Read the level only AFTER level_editor() has
// returned -- never from an injector thread, which would race the editor's own
// writes. The brush flag is a plain bool the editor writes only when a click
// toggles it, so the injector (the sole source of clicks) may read it too.
LevelRuntimeData* level_editor_testing_level()
{
    if (g_level_editor_testing_data == nullptr)
        return nullptr;
    return g_level_editor_testing_data->level.get();
}

bool level_editor_testing_terrain_smoothing()
{
    return g_level_editor_testing_data != nullptr &&
           g_level_editor_testing_data->terrain_brush.use_smoothing;
}

// The level the editor edits. Same read discipline as
// level_editor_testing_level(): read it after level_editor() returns.
GameWorld* level_editor_testing_edited_level()
{
    if (g_level_editor_testing_data == nullptr)
        return nullptr;
    return &g_level_editor_testing_data->edited_level();
}

// The tile-selector row count level_editor() derives on entry
// (eds().maxrows). A wheel test has to know the wrap modulus BEFORE it enters
// the editor, and this is the same expression the entry code uses.
int level_editor_testing_default_maxrows()
{
    return static_cast<int>(kDefaultBackgrounds.size() / 4);
}

// Scalar editor state the injector may poll while the loop is running. Same
// discipline as level_editor_testing_terrain_smoothing() above: each of these
// is a single scalar the editor writes ONLY in response to a click or key the
// injector itself sent, so an injector that waits for its own edit to land is
// not racing a concurrent writer. Never poll the level's strings or containers
// this way -- read those after level_editor() has returned.
int level_editor_testing_level_type()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return static_cast<int>(g_level_editor_testing_data->level->world().type);
}

int level_editor_testing_level_par_value()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return static_cast<int>(g_level_editor_testing_data->level->world().par_value);
}

// 0 = Terrain, 1 = Object, 2 = Select (the Mode enumerator order).
int level_editor_testing_mode()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return static_cast<int>(g_level_editor_testing_data->mode);
}

int level_editor_testing_terrain_brush()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return g_level_editor_testing_data->terrain_brush.terrain;
}

int level_editor_testing_object_brush_order()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return static_cast<int>(g_level_editor_testing_data->object_brush.order);
}

int level_editor_testing_object_brush_family()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return g_level_editor_testing_data->object_brush.family;
}

int level_editor_testing_object_brush_team()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return g_level_editor_testing_data->object_brush.team;
}

// The object brush's authored level (']' raises, '[' lowers, never below 1)
// and its grid-snap flag ('g' toggles it in Object/Select mode). Same read
// discipline as level_editor_testing_object_brush_team() above: each is a
// single scalar the editor writes only from the key handler, so the injector
// that sent the key may poll for its own edit to land.
int level_editor_testing_object_brush_level()
{
    if (g_level_editor_testing_data == nullptr)
        return -1;
    return g_level_editor_testing_data->object_brush.level;
}

bool level_editor_testing_object_brush_snap_to_grid()
{
    return g_level_editor_testing_data != nullptr &&
           g_level_editor_testing_data->object_brush.snap_to_grid;
}
