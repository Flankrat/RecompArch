# SPDX-License-Identifier: GPL-3.0-or-later
# recomp_fetch_together(<repository> <commit> <folder> <file>...): puts these files of one commit into the folder, in one go. git asks
# the server for the commit's list of files and then for exactly the files it is told, in one packet, instead of one download each: a
# hundred single downloads from raw.githubusercontent.com failed now and then, and a configure with them. (The archive GitHub offers has
# the whole repository in it, also files that nobody may fetch.)
#
# It checks nothing and never fails: the caller looks at each file's checksum, and downloads by itself what isn't there or isn't
# right, also when there is no git.
include_guard(GLOBAL)
function(recomp_fetch_together repository commit folder)
    find_program(RECOMP_GIT git)
    mark_as_advanced(RECOMP_GIT)
    if(NOT RECOMP_GIT OR NOT ARGN)
        return()
    endif()
    set(dir ${CMAKE_BINARY_DIR}/fetch-git)
    file(REMOVE_RECURSE ${dir})
    file(MAKE_DIRECTORY ${dir})
    list(TRANSFORM ARGN PREPEND "/" OUTPUT_VARIABLE wanted)
    list(JOIN wanted "\n" wanted)
    foreach(step "init -q" "config core.autocrlf false" "config core.eol lf" "config core.sparseCheckout true" "config core.sparseCheckoutCone false"
                 "remote add origin ${repository}" "config remote.origin.promisor true"
                 "config remote.origin.partialclonefilter blob:none" "fetch -q --depth 1 --no-tags --filter=blob:none origin ${commit}"
                 "checkout -q --detach ${commit}")
        if(step MATCHES "^fetch")
            file(WRITE ${dir}/.git/info/sparse-checkout "${wanted}\n")
        endif()
        separate_arguments(step UNIX_COMMAND "${step}")
        execute_process(COMMAND ${CMAKE_COMMAND} -E env GIT_TERMINAL_PROMPT=0 ${RECOMP_GIT} -C ${dir} ${step}
                        RESULT_VARIABLE failed OUTPUT_QUIET ERROR_VARIABLE why TIMEOUT 120)
        if(failed)
            message(STATUS "The files of ${repository} come one by one (git: ${failed} ${why})")
            break()
        endif()
    endforeach()
    foreach(name IN LISTS ARGN)
        if(EXISTS ${dir}/${name})
            get_filename_component(to ${folder}/${name} DIRECTORY)
            file(COPY ${dir}/${name} DESTINATION ${to})
        endif()
    endforeach()
    file(REMOVE_RECURSE ${dir})
endfunction()
