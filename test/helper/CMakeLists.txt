# git-remote-naula with the test forge, in a folder of its own that only a test puts on PATH.
add_executable(git_remote_naula_test EXCLUDE_FROM_ALL ${NAULA_HELPER_SOURCES})
target_link_libraries(git_remote_naula_test PRIVATE naula_cli_testing naula_allocator)
set_target_properties(git_remote_naula_test PROPERTIES OUTPUT_NAME git-remote-naula
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/program)
naula_strict_warnings(git_remote_naula_test)
naula_place_decide_beside(git_remote_naula_test)

# A git that prints a ref list a test chooses and hands every other command to the real git, logging each call.
find_program(NAULA_REAL_GIT git REQUIRED)
add_executable(fake_git EXCLUDE_FROM_ALL fake_git.c)
target_link_libraries(fake_git PRIVATE naula_git naula naula_allocator)
set_target_properties(fake_git PROPERTIES OUTPUT_NAME git RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake-git)
naula_strict_warnings(fake_git)

add_executable(helper_test helper_test.c ${PROJECT_SOURCE_DIR}/test/cli/cli_fixture.c
    ${PROJECT_SOURCE_DIR}/test/cli/redirecting_home.c ${PROJECT_SOURCE_DIR}/test/http_fixture.c)
add_dependencies(helper_test git_remote_naula_test naula_cli_test fake_git)
target_include_directories(helper_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test
    ${PROJECT_SOURCE_DIR}/test/cli)
target_link_libraries(helper_test PRIVATE naula_git naula naula_allocator Threads::Threads)
if(WIN32)
    target_link_libraries(helper_test PRIVATE ws2_32)
endif()
target_compile_definitions(helper_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_HELPER_FOLDER="$<TARGET_FILE_DIR:git_remote_naula_test>" NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}"
    NAULA_CMAKE="${CMAKE_COMMAND}" NAULA_FAKE_GIT_FOLDER="$<TARGET_FILE_DIR:fake_git>" NAULA_REAL_GIT="${NAULA_REAL_GIT}")
naula_strict_warnings(helper_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(helper_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()

foreach(name IN ITEMS clone_by_id_reaches_the_true_tip fetch_relinks_after_a_rename
        a_quiet_list_alone_is_no_root_to_the_helper
        helper_pushes_to_no_address_a_host_redirects_to
        push_of_a_feature_branch_never_reconciles push_refuses_a_rebase_across_the_root
        helper_push_succeeds_once_one_admitted_home_has_it helper_never_commits
        the_helper_writes_nothing_when_the_gate_cannot_judge
        push_never_follows_a_home_only_the_checkout_names fetch_and_push_never_follow_another_consumers_record
        a_ref_name_that_reads_as_an_option_is_refused helper_push_refuses_while_a_home_holds_a_commit_the_branch_lacks
        an_unheard_home_warns_and_never_blocks_a_push helper_refuses_only_a_push_that_keeps_the_pending_move
        helper_refuses_a_push_keeping_a_first_homes_move helper_lets_a_push_dropping_a_first_homes_move_through
        helper_lets_a_push_that_drops_the_pending_move_through clone_never_serves_from_a_copy_its_at_names
        a_change_signed_by_a_listed_key_runs_after_his_push_without_asking
        a_fetch_of_a_fresh_signed_rename_moves_no_repo
        a_fetch_lays_out_from_the_applied_org_while_a_signed_rename_is_not_carried new_works_from_the_applied_org_while_a_signed_rename_is_not_carried
        helper_refuses_a_rename_check_refuses helper_refuses_a_deleted_repo_file
        helper_refuses_a_repo_file_that_does_not_parse helper_refuses_a_rename_the_orgs_naming_refuses
        helper_refuses_a_home_check_refuses helper_refuses_a_proposed_home_while_an_org_is_unheard
        helper_refuses_a_push_its_standard_refuses helper_refuses_a_force_push_lowering_the_standard
        a_push_missing_a_required_standard_is_refused_on_the_working_branch
        a_push_raising_a_repos_own_standard_is_judged_against_itself
        a_push_of_a_copy_never_decides_what_the_org_requires)
    add_test(NAME helper/${name} COMMAND helper_test ${name})
    set_tests_properties(helper/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()
