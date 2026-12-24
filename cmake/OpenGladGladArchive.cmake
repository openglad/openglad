# og_add_input_list(<target>
#     LIST <input list file>
#     FOR <what the list decides, as the build's output names it>
#     ROOTS <dir[@arcprefix]>...
#     [EVERY_FILE])
#
# Makes <target>, a target that runs on every build and writes LIST with
# `scripts/make_glad.py --list-inputs`: each file's SHA-256, size and path
# under ROOTS, rewritten only when that list changed. Without EVERY_FILE
# the list names what make_glad.py's archive of ROOTS holds (see the
# script's header); with it, every file under ROOTS, as a package that takes
# whole directories holds them.
#
# A step that depends on LIST runs again when a file under ROOTS was
# deleted, added, renamed or changed in any byte, a file put back with an
# older modification time too (its bytes differ, so the list does), and
# does not run when nothing changed: Ninja sees that <target> left LIST
# untouched because CMake marks a custom target with BYPRODUCTS for restat.
# Dependencies on the files themselves do not do this: a list of them from
# a glob left the archives stale when a file was deleted (the list got
# shorter, the stamp was still newer than every file left) or put back
# older (#625).
#
# Needs Python3_EXECUTABLE.
function(og_add_input_list target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "EVERY_FILE" "LIST;FOR" "ROOTS")
    cmake_path(SET make_glad NORMALIZE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/make_glad.py")

    set(root_args "")
    foreach(root IN LISTS arg_ROOTS)
        list(APPEND root_args --root "${root}")
    endforeach()
    set(every_file "")
    if(arg_EVERY_FILE)
        set(every_file --every-file)
    endif()

    add_custom_target(${target}
        COMMAND ${Python3_EXECUTABLE} "${make_glad}"
                --list-inputs "${arg_LIST}" ${every_file} ${root_args}
        BYPRODUCTS "${arg_LIST}"
        COMMENT "Listing the inputs of ${arg_FOR}"
        VERBATIM
    )
endfunction()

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
# When to compose. The archive's input list INPUTS decides, never the
# files' modification times: the target og_glad_inputs_<name> makes it on
# every build (og_add_input_list), and the compose depends on INPUTS alone
# (with the script). So a file deleted, added, renamed, changed in any byte
# or put back older composes the archive again, while a build with nothing
# changed leaves INPUTS, STAMP and ARCHIVE alone and runs nothing that
# depends on them.
#
# The archive is composed afresh from the files ROOT holds at that moment,
# never updated in place, so a file that left ROOT leaves the archive.
# EVICT names files the compose deletes each time it runs (an archive that
# an older build tree kept somewhere else).
#
# Needs Python3_EXECUTABLE. tests: scripts/test_glad_archive_rebuild.py
# (ctest campaign_archive_rebuild) drives both functions in a project of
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
    og_add_input_list(og_glad_inputs_${name}
        LIST "${arg_INPUTS}"
        FOR "${archive_shown}"
        ROOTS "${arg_ROOT}"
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
