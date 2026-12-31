# Runs the step "Fetch naula" out of FILE, a made GitHub file, with real git and jq, against repos in SCRATCH whose naula
# names its sibling by AT, one JSON value. A made file that no program ever ran failed on GitHub at its first line of jq.
cmake_minimum_required(VERSION 3.20)
foreach(name FILE AT SCRATCH BASH_PROGRAM)
    if("${${name}}" STREQUAL "")
        message(FATAL_ERROR "say -D${name}=")
    endif()
endforeach()

function(run)
    execute_process(COMMAND ${ARGN} COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE output OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(output "${output}" PARENT_SCOPE)
endfunction()

function(make_repo name file text)
    file(WRITE "${SCRATCH}/${name}/${file}" "${text}")
    run(git init -q -b development "${SCRATCH}/${name}")
    run(git -C "${SCRATCH}/${name}" add .)
    run(git -C "${SCRATCH}/${name}" -c user.name=a -c user.email=a@example.org commit -q -m "test: first")
    run(git -C "${SCRATCH}/${name}" rev-parse HEAD)
    set(${name}_commit "${output}" PARENT_SCOPE)
endfunction()

function(read_step out)
    file(READ "${FILE}" text)
    string(FIND "${text}" "- name: Fetch naula\n" start)
    string(SUBSTRING "${text}" ${start} -1 text)
    string(FIND "${text}" "run: |\n" start)
    string(FIND "${text}" "      - name: Build naula\n" end)
    math(EXPR start "${start} + 7")
    math(EXPR length "${end} - ${start}")
    string(SUBSTRING "${text}" ${start} ${length} text)
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

file(REMOVE_RECURSE "${SCRATCH}")
make_repo(sibling sibling.txt "sibling\n")
make_repo(naula repo.json
    "{\"dependencies\":[{\"at\":[\"github:8\"],\"commit\":\"none\",\"path\":\"siblings/other\"},{\"at\":[${AT}],\"commit\":\"${sibling_commit}\",\"path\":\"siblings/download\"}]}")

file(WRITE "${SCRATCH}/bin/gh" "#!/bin/sh
case \"$2\" in
    */compare/*) echo 0 ;;
    repositories/7) echo '${SCRATCH}/sibling' ;;
    repositories/8) exit 1 ;;
    *) echo '${SCRATCH}/naula' ;;
esac
")
file(CHMOD "${SCRATCH}/bin/gh" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
read_step(step)
file(WRITE "${SCRATCH}/step.sh" "${step}")
file(MAKE_DIRECTORY "${SCRATCH}/runner")
run("${CMAKE_COMMAND}" -E env "PATH=${SCRATCH}/bin:$ENV{PATH}" TOKEN=none "NAULA_COMMIT=${naula_commit}"
    "RUNNER_TEMP=${SCRATCH}/runner" "${BASH_PROGRAM}" --noprofile --norc -e -o pipefail "${SCRATCH}/step.sh")
if(NOT EXISTS "${SCRATCH}/runner/naula/siblings/download/sibling.txt")
    message(FATAL_ERROR "the sibling naula names was not fetched")
endif()
