cmake_minimum_required(VERSION 3.19)
project(naula C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(naula_is_top_level ON)
else()
    set(naula_is_top_level OFF)
endif()
option(NAULA_TESTS "Build naula's tests" ${naula_is_top_level})
option(NAULA_COMMAND_LINE "Build the naula program" ${naula_is_top_level})

function(naula_strict_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8 /D_CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

# download builds before anything is placed for naula itself, so a build from nothing fetches its pin into
# siblings/download first (the setup-naula action of naula's workflows); a project that builds naula as a sibling
# places it beside it.
set(NAULA_DOWNLOAD_DIR "${CMAKE_SOURCE_DIR}/siblings/download" CACHE PATH "The download checkout naula builds on")
if(NOT TARGET download)
    if(NOT EXISTS "${NAULA_DOWNLOAD_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "download is missing at ${NAULA_DOWNLOAD_DIR}: check out download there at the commit repo.json pins, or set NAULA_DOWNLOAD_DIR")
    endif()
    set(DOWNLOAD_TESTS OFF)
    set(DOWNLOAD_TEST_HOOKS_LIBRARY ON)
    add_subdirectory(${NAULA_DOWNLOAD_DIR} ${CMAKE_BINARY_DIR}/download EXCLUDE_FROM_ALL)
endif()

add_library(naula_cjson STATIC vendor/cjson/cJSON.c)
target_include_directories(naula_cjson PUBLIC vendor/cjson)
target_compile_definitions(naula_cjson PUBLIC CJSON_HIDE_SYMBOLS)
set_target_properties(naula_cjson PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)

if(WIN32)
    set(naula_cache_platform_source src/cache_file_windows.c src/wide_path_windows.c)
    set(naula_disk_platform_sources src/disk_windows.c src/link_windows.c)
    set(naula_platform_libraries)
else()
    set(naula_cache_platform_source src/cache_file_posix.c)
    set(naula_disk_platform_sources src/disk_posix.c src/link_posix.c)
    set(naula_platform_libraries m)
endif()
set(naula_sources src/status.c src/id.c src/git_address.c src/home.c src/provider_registry.c src/provider_rehearsal.c src/provider_memo.c src/provider_facts.c src/repository.c src/forge_common.c src/forge_facts.c src/forge_write.c src/forge_create.c src/checks.c src/provider_github.c src/provider_github_write.c src/provider_github_account.c src/provider_github_checks.c src/provider_github_ci.c src/provider_github_list.c src/provider_github_facts.c src/provider_gitea.c src/provider_gitea_write.c src/provider_gitea_account.c src/provider_gitea_checks.c src/provider_web.c src/json.c src/json_grammar.c src/metadata.c src/repo_file.c src/repo_file_common.c src/repo_file_org.c src/repo_file_write.c src/repo_file_references.c src/repo_file_format_one.c src/repo_file_rules.c src/repo_file_naming.c src/org/org_chain.c src/org/placement.c src/windows_name.c src/session.c src/history_provider.c src/custody_homes.c src/custody.c src/custody_walk.c src/custody_contest.c src/resolve.c src/cache.c ${naula_cache_platform_source} src/layout_path.c src/layout_org.c src/layout_tree.c src/layout_place.c src/layout_category.c src/layout_plan.c src/layout_apply.c src/journal.c src/link_record.c src/memory_bank.c src/root_file.c src/root_folders.c src/root_lock.c src/disk_names.c ${naula_disk_platform_sources})

add_library(naula STATIC ${naula_sources})
target_include_directories(naula PUBLIC include)
target_link_libraries(naula PUBLIC naula_cjson download ${naula_platform_libraries})
set_target_properties(naula PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
naula_strict_warnings(naula)

# The git-driving half: linked by the command line and the helper, never by naula.
if(WIN32)
    set(naula_run_platform_source src/run_windows.c src/run_batch_windows.c src/run_git_windows.c)
else()
    set(naula_run_platform_source src/run_posix.c)
endif()
add_library(naula_git STATIC src/run.c ${naula_run_platform_source} src/git.c src/reconcile.c src/reconcile_org.c src/org/change_gate.c)
target_include_directories(naula_git PUBLIC include PRIVATE src)
target_link_libraries(naula_git PUBLIC naula)
set_target_properties(naula_git PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
naula_strict_warnings(naula_git)

set(NAULA_CLI_SOURCES src/cli/cli_common.c src/cli/cli_text.c src/cli/cli_platform.c src/cli/cli_context.c src/cli/address_pin.c src/cli/address_update.c src/cli/check_address.c src/cli/private_address.c src/cli/pin_confirm.c
    src/cli/command_addresses.c
    src/cli/credentials.c src/cli/history_git.c src/cli/reference.c src/cli/command_resolve.c src/cli/command_check.c
    src/cli/check_files.c src/cli/check_history.c src/cli/check_identity.c src/cli/check_place.c src/cli/check_naming.c src/cli/check_derived.c src/cli/check_standard.c src/cli/org_of_account.c src/cli/command_siblings.c src/cli/command_init.c src/cli/command_hold.c
    src/cli/command_sync.c src/cli/command_clone.c src/cli/sync_gather.c src/cli/sync_run.c src/cli/sync_push.c src/cli/sync_org_move.c
    src/cli/sync_leaving.c
    src/cli/sync_org_folder.c src/cli/sync_owned.c src/cli/owned_account.c src/cli/account_role.c src/cli/sync_hiding.c
    src/cli/sync_unsettled.c src/cli/sync_origin.c src/cli/sync_checkouts.c src/cli/worktrees.c
    src/cli/sync_put_back.c
    src/cli/sync_org_accounts.c
    src/cli/cli_repo.c src/cli/remote_url.c src/cli/command_new.c src/cli/command_adopt.c src/cli/command_add.c
    src/cli/command_retire.c
    src/cli/command_repos.c src/cli/command_org.c src/cli/sync_gate.c src/cli/command_stamp.c
    src/cli/nested.c src/cli/pace.c src/cli/host_patience.c src/cli/parallel.c src/cli/commit_index.c src/cli/version_files.c src/cli/status_git.c src/cli/status_find.c
    src/cli/status_read.c src/cli/status_scan.c src/cli/status_judge.c src/cli/status_print.c
    src/cli/command_status.c src/cli/command_update.c src/cli/workflow_triggers.c src/cli/workflow_reader.c
    src/cli/workflow_pattern.c src/cli/commit_checks.c src/cli/passed_commit.c src/cli/chain_order.c
    src/cli/checkout_places.c src/cli/chain_probe.c src/cli/chain_read.c src/cli/chain_plan.c src/cli/chain_moves.c
    src/cli/chain_print.c src/cli/command_chain.c src/cli/dependency_pin.c src/cli/repo_file_edit.c
    src/cli/chain_clone.c src/cli/chain_prepare.c src/cli/chain_decide.c
    src/cli/chain_ground.c src/cli/chain_land.c src/cli/chain_report.c
    src/cli/repo_facts.c src/cli/sync_facts.c src/cli/sync_clones.c src/cli/sync_ask.c src/cli/sync_shown.c
    src/cli/folder_rules.c src/cli/sync_folders.c src/cli/command_where.c src/cli/folder_lists.c
    src/cli/command_organize.c
    src/cli/ci_file.c src/cli/ci_place.c src/cli/ci_workflows.c src/cli/ci_schedule.c src/cli/ci_output.c src/cli/ci_scope.c src/cli/ci_texts.c
    src/cli/ci_command.c src/cli/ci_job.c src/cli/ci_tools.c src/cli/ci_tool_pins.c
    src/cli/ci_tool_place.c src/cli/ci_shared.c src/cli/ci_resolved.c src/cli/ci_graph.c
    src/cli/ci_source.c src/cli/ci_environment.c src/cli/ci_changes.c src/cli/ci_git.c src/cli/folder_scan.c
    src/cli/ignore_pattern.c src/cli/ignore_rules.c src/cli/ci_run.c
    src/cli/ci_disk.c src/cli/ci_before.c src/cli/ci_clean.c src/cli/ci_made.c src/cli/ci_commit_git.c src/cli/ci_remote.c
    src/cli/ci_commit.c src/cli/ci_tree.c src/cli/ci_promote.c src/cli/ci_mark.c src/cli/ci_hosts.c src/cli/ci_host_files.c src/cli/command_ci.c
    src/cli/facts.c src/cli/facts_form.c)
list(TRANSFORM NAULA_CLI_SOURCES PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
set(NAULA_HELPER_SOURCES src/helper/git_remote_naula.c src/helper/helper_protocol.c src/helper/helper_resolve.c
    src/helper/helper_transfer.c src/helper/helper_push.c src/helper/helper_after.c src/helper/helper_refs.c
    src/helper/helper_homes.c)
list(TRANSFORM NAULA_HELPER_SOURCES PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)

find_package(Threads REQUIRED)

# The commands, shared by the naula program and git-remote-naula; each program links exactly one allocator itself.
function(naula_command_library name)
    target_include_directories(${name} PUBLIC ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/cli)
    target_link_libraries(${name} PUBLIC naula_git naula Threads::Threads)
    set_target_properties(${name} PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
    naula_strict_warnings(${name})
endfunction()

# The command line and the remote helper. Their own output folder keeps naula.exe and its pdb apart from the library
# of the same name.
if(NAULA_COMMAND_LINE)
    add_library(naula_cli STATIC ${NAULA_CLI_SOURCES})
    naula_command_library(naula_cli)
    add_executable(naula_command ${CMAKE_CURRENT_SOURCE_DIR}/src/cli/main.c)
    target_link_libraries(naula_command PRIVATE naula_cli naula_allocator $<$<PLATFORM_ID:Windows>:shell32>)
    set_target_properties(naula_command PROPERTIES OUTPUT_NAME naula RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    naula_strict_warnings(naula_command)
    add_executable(git_remote_naula ${NAULA_HELPER_SOURCES})
    target_link_libraries(git_remote_naula PRIVATE naula_cli naula_allocator)
    set_target_properties(git_remote_naula PROPERTIES OUTPUT_NAME git-remote-naula
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    naula_strict_warnings(git_remote_naula)
endif()

add_library(naula_test_hooks STATIC EXCLUDE_FROM_ALL ${naula_sources})
target_include_directories(naula_test_hooks PUBLIC include src)
target_compile_definitions(naula_test_hooks PRIVATE NAULA_TEST_HOOKS)
target_link_libraries(naula_test_hooks PUBLIC naula_cjson download_test_hooks ${naula_platform_libraries})
set_target_properties(naula_test_hooks PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
naula_strict_warnings(naula_test_hooks)

# naula carries no allocator: every binary links exactly one of these two, so a test can fail an allocation.
add_library(naula_allocator OBJECT src/memory_malloc.c)
target_include_directories(naula_allocator PUBLIC include)
set_target_properties(naula_allocator PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
naula_strict_warnings(naula_allocator)

add_library(naula_allocator_counting OBJECT EXCLUDE_FROM_ALL src/memory_malloc.c)
target_include_directories(naula_allocator_counting PUBLIC include src)
target_compile_definitions(naula_allocator_counting PUBLIC NAULA_TESTING)
set_target_properties(naula_allocator_counting PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
naula_strict_warnings(naula_allocator_counting)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/allocation_check.cmake)
naula_refuse_plain_allocation(${CMAKE_CURRENT_SOURCE_DIR}/src)

include(GNUInstallDirs)
install(FILES schema/repo.schema.json schema/ci.schema.json schema/facts.schema.json
    DESTINATION ${CMAKE_INSTALL_DATADIR}/naula)
if(NAULA_COMMAND_LINE)
    install(TARGETS naula_command git_remote_naula RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(NAULA_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
