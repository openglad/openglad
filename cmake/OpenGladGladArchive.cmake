# og_add_glad_archive(<name>
#     ARCHIVE <path/to/name.glad>
#     ROOT <source tree>
#     STAMP <stamp file>
#     INPUTS <input list file>
#     [EVICT <file>...])
#
# Composes ARCHIVE from every file under ROOT with scripts/make_glad.py (see
# its header for what an archive holds), and touches STAMP when it has. A
# target that needs the archive depends on STAMP; one that reads the archive
# file itself (a link that packs it) depends on ARCHIVE.
#
# When to compose. A list of the archive's inputs decides, never their
# modification times: on every build a target of its own,
# og_glad_inputs_<name>, writes INPUTS (each member's SHA-256, size and
# archive path, `make_glad.py --list-inputs`) and rewrites it only when that
# list changed, and the compose depends on INPUTS alone (with the script).
# So a file deleted, added, renamed or changed in any byte composes the
# archive again, a file put back with an older modification time too (its
# bytes differ, so the list does), while a build with nothing changed leaves
# INPUTS, STAMP and ARCHIVE alone and runs nothing that depends on them.
# Ninja sees that the list target left INPUTS untouched because CMake marks
# a custom target with BYPRODUCTS for restat. Dependencies on the source
# files themselves are not wanted here: listing them from a glob left the
# archive stale when a file was deleted (the list got shorter, the stamp was
# still newer than every file left) or put back older (#625).
#
# The archive is composed afresh from the files ROOT holds at that moment,
# never updated in place, so a file that left ROOT leaves the archive.
# EVICT names files the compose deletes each time it runs (an archive that
# an older build tree kept somewhere else).
#
# Needs Python3_EXECUTABLE. tests: scripts/test_glad_archive_rebuild.py
# (ctest campaign_archive_rebuild) drives this function in a project of
# its own over a scratch tree.
function(og_add_glad_archive name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "ARCHIVE;ROOT;STAMP;INPUTS" "EVICT")
    cmake_path(SET make_glad NORMALIZE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/make_glad.py")

    cmake_path(GET arg_STAMP PARENT_PATH stamp_dir)
    cmake_path(GET arg_INPUTS PARENT_PATH inputs_dir)
    file(MAKE_DIRECTORY "${stamp_dir}" "${inputs_dir}")

    set(evict_commands "")
    foreach(stale IN LISTS arg_EVICT)
        list(APPEND evict_commands COMMAND ${CMAKE_COMMAND} -E rm -f "${stale}")
    endforeach()

    file(RELATIVE_PATH archive_shown "${CMAKE_BINARY_DIR}" "${arg_ARCHIVE}")
    add_custom_target(og_glad_inputs_${name}
        COMMAND ${Python3_EXECUTABLE} "${make_glad}"
                --list-inputs "${arg_INPUTS}" --root "${arg_ROOT}"
        BYPRODUCTS "${arg_INPUTS}"
        COMMENT "Listing the inputs of ${archive_shown}"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${arg_STAMP}"
        BYPRODUCTS "${arg_ARCHIVE}"
        COMMAND ${Python3_EXECUTABLE} "${make_glad}"
                "${arg_ARCHIVE}" --root "${arg_ROOT}"
        ${evict_commands}
        COMMAND ${CMAKE_COMMAND} -E touch "${arg_STAMP}"
        DEPENDS "${make_glad}" "${arg_INPUTS}"
        COMMENT "Composing ${archive_shown} from campaign sources"
        VERBATIM
    )
endfunction()
