/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// SDL-free platform I/O declarations.
// Shared by both SDL and headless builds.

#include <openglad/resources/campaign_io.h>
#include <openglad/resources/filesystem_sync.h>

#include <cstddef>
#include <functional>
#include <list>
#include <string>
#include <string_view>
#include <vector>

class PixieData;

void io_init(int argc, char* argv[]);
void io_exit();
bool apply_sprite_sheet_setting();
// Re-prepends the active extra_pix sprite-sheet mount so it stays in front
// of any campaign package mounted after it: a user's explicitly selected
// sheet wins pix/ lookups for the exact filenames it ships, the campaign
// wins everything else. mount_campaign_package_with_error calls this after
// every successful campaign mount; a no-op (true) when no sheet is mounted.
bool reassert_sprite_sheet_mount();

std::string get_user_path();

// Browser persistence namespace (docs/INSTALL.md, "Embedding / hosting for
// multiple users"). The web build's IDBFS mount is "/persist" by default, or
// "/persist_<token>" when the embedding host set
// window.__opengladPersistNamespace to a valid token: 1..64 characters of
// [A-Za-z0-9_-]. Empty or invalid tokens select the default store. The rule
// is pure and compiled on every platform so it can be pinned off the wasm
// target; the Emscripten io_init reads the window variable and feeds it here.
inline constexpr std::string_view kWebPersistRootDefault = "/persist";
inline constexpr std::size_t kWebPersistNamespaceMaxLength = 64;
bool is_valid_web_persist_namespace(std::string_view token);
std::string web_persist_root_for_namespace(std::string_view token);
bool create_dir(const std::string& dirname);

// User-directory file primitives (docs/company-basecamp-design.md §3.6).
// All three take paths RELATIVE to get_user_path() (e.g. "save/save0.gtl")
// and use std::filesystem with error_codes — no exceptions, no vendor types.
// Callers are trusted internal code; slot-level name validation happens via
// is_safe_virtual_basename before paths are composed.
bool user_file_exists(const std::string& relative_path);
// Byte-copy via read-all -> write "<dst>.tmp" -> rename, so an interrupted
// copy can never leave a torn destination file.
bool copy_user_file(const std::string& src_relative_path,
                    const std::string& dst_relative_path);
// Deletes the file and (on Emscripten) syncs the filesystem so the deletion
// persists to IndexedDB. Returns false when nothing was removed.
bool remove_user_file(const std::string& relative_path);

std::list<std::string> list_files(const std::string& dirname);

std::list<std::string> explode(const std::string& str, char delimiter = '\n');

std::string get_mounted_campaign();
#ifdef TESTING
void set_mounted_campaign_for_testing(const std::string& id);
#endif
bool is_safe_campaign_id(std::string_view id);
bool is_safe_virtual_basename(std::string_view name,
                              std::size_t max_length = 64);

enum class CampaignPackageIoError {
    None = 0,
    EmptyId,
    MountFailed,
    UnmountFailed,
};

enum class ArchiveIoError {
    None = 0,
    OpenArchiveFailed,
    AddEntryFailed,
    OpenEntryFailed,
    OpenOutputFailed,
    ReadEntryFailed,
    CloseArchiveFailed,
    ResourceLimitExceeded,
    // zip_contents_with_error never writes an archive it knows is incomplete:
    // a directory walk that cannot finish (not a permission skip) returns
    // ReadInputFailed, and a base that exists but cannot be iterated
    // (ENOTDIR, EMFILE) is the same error. The walk completes before the
    // archive is opened, so a failed walk leaves the output path exactly as
    // it was.
    ReadInputFailed,
};

[[nodiscard]] CampaignPackageIoError mount_campaign_package_with_error(const std::string& id);
[[nodiscard]] CampaignPackageIoError unmount_campaign_package_with_error(const std::string& id);
[[nodiscard]] CampaignPackageIoError remount_campaign_package_with_error();
std::list<std::string> list_campaigns();
// The playable levels of the mounted package, ascending: every scen<N>.fss
// with N > 0 except interior levels, which belong to whichever mission
// reaches them and are never listed on their own.
std::list<int> list_levels();
std::vector<int> list_levels_v();
// Every level number in the mounted package, interior levels included,
// ascending: a number in this list is taken.
std::vector<int> list_all_level_numbers();

void restore_default_campaigns();
void restore_default_settings();

bool load_settings();

// Deletes level `id` from the mounted campaign's package, and with it the
// interior levels of the mission it starts that no other mission of the
// package reaches.
void delete_level(int id);
// Removes level `id`'s file and its grid `grid` (with the grid's decor plane)
// from the unpacked campaign tree, <user>/temp/: one step of a
// mutate_packaged_campaign edit (delete_level, the level editor's save of a
// mission it took levels out of).
void remove_unpacked_level_files(int id, const std::string& grid);
void delete_campaign(const std::string& id);

[[nodiscard]] ArchiveIoError zip_contents_with_error(const std::string& indirectory, const std::string& outfile);
[[nodiscard]] ArchiveIoError unzip_into_with_error(const std::string& infile, const std::string& outdirectory);

bool unpack_campaign(const std::string& campaign_id);
bool repack_campaign(const std::string& campaign_id);

void cleanup_unpacked_campaign();

enum class CampaignMutationError {
    None = 0,
    UnpackFailed,
    MutationFailed,
    RepackFailed,
};
// The one home of "edit a packaged campaign": clear <user>/temp, unpack
// `campaign_id` into it, run `mutate` there, repack the tree as `repack_id`,
// clear <user>/temp again. A failed unpack never touches an archive (the
// repack, which removes its target first, does not run); a failed mutation or
// repack reports which. Remounting is the CALLER's step.
[[nodiscard]] CampaignMutationError mutate_packaged_campaign(
    const std::string& campaign_id, const std::string& repack_id,
    const std::function<bool()>& mutate);

enum class NewFileIoError {
    None = 0,
    InvalidDimensions,
    OpenWriteFailed,
    WriteFailed,
};

[[nodiscard]] NewFileIoError create_new_map_pix_with_error(const std::string& filename, int w, int h);
[[nodiscard]] NewFileIoError create_new_pix_with_error(const std::string& filename, int w, int h, unsigned char fill_color = 0);
[[nodiscard]] NewFileIoError create_new_campaign_descriptor_with_error(const std::string& filename);
[[nodiscard]] NewFileIoError create_new_scen_file_with_error(const std::string& scenfile, const std::string& gridname);

void load_map_data(PixieData* whereto);
// Decor cut-out sprite art, indexed by decor id (core/decordefs.h),
// DECOR_MAX slots. SDL impl in graphlib.cpp; headless stub loads nothing.
void load_decor_data(PixieData* whereto);
