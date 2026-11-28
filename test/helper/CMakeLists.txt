# git-remote-naula with the test forge, in a folder of its own that only a test puts on PATH.
add_executable(git_remote_naula_test EXCLUDE_FROM_ALL ${NAULA_HELPER_SOURCES})
target_link_libraries(git_remote_naula_test PRIVATE naula_cli_testing naula_allocator)
set_target_properties(git_remote_naula_test PROPERTIES OUTPUT_NAME git-remote-naula
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/program)
naula_strict_warnings(git_remote_naula_test)

add_executable(helper_test helper_test.c ${PROJECT_SOURCE_DIR}/test/cli/cli_fixture.c)
add_dependencies(helper_test git_remote_naula_test naula_cli_test)
target_include_directories(helper_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test
    ${PROJECT_SOURCE_DIR}/test/cli)
target_link_libraries(helper_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(helper_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_HELPER_FOLDER="$<TARGET_FILE_DIR:git_remote_naula_test>" NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}"
    NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(helper_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(helper_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()

foreach(name IN ITEMS clone_by_id_reaches_the_primary fetch_relinks_after_a_rename
        push_of_a_feature_branch_never_reconciles push_refuses_a_rebase_across_the_root
        push_reports_success_once_the_primary_has_it_and_warns_on_a_failed_mirror helper_never_commits
        push_never_follows_a_primary_only_the_checkout_names)
    add_test(NAME helper/${name} COMMAND helper_test ${name})
    set_tests_properties(helper/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()
