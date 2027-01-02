add_executable(status_test status_test.c)
target_link_libraries(status_test PRIVATE naula naula_allocator_counting)
naula_strict_warnings(status_test)
add_test(NAME status_test COMMAND status_test)
set_tests_properties(status_test PROPERTIES TIMEOUT 120)

function(naula_test name)
    add_executable(${name} ${name}.c ${ARGN})
    naula_strict_warnings(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 120)
endfunction()

set(NAULA_CONFORMANCE_DIR "${CMAKE_SOURCE_DIR}/siblings/conformance" CACHE PATH "The conformance kit checkout naula's tests read vectors from")
if(NOT EXISTS "${NAULA_CONFORMANCE_DIR}/vectors/standard/identity")
    message(FATAL_ERROR "the conformance kit is missing at ${NAULA_CONFORMANCE_DIR}: check it out at the commit repo.json pins, or set NAULA_CONFORMANCE_DIR")
endif()

naula_test(shape_test)
target_link_libraries(shape_test PRIVATE naula_git naula naula_allocator)

naula_test(id_test)
target_link_libraries(id_test PRIVATE naula naula_allocator_counting)
target_compile_definitions(id_test PRIVATE NAULA_IDENTITY_VECTORS="${NAULA_CONFORMANCE_DIR}/vectors/standard/identity")

set(NAULA_FIXTURE_ROOT "${CMAKE_CURRENT_BINARY_DIR}/git_fixtures")
if(WIN32)
    naula_test(run_batch_test)
    target_link_libraries(run_batch_test PRIVATE naula_git naula naula_allocator)
    target_compile_definitions(run_batch_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/run-batch")
endif()
naula_test(git_test)
target_link_libraries(git_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(git_test PRIVATE NAULA_FIXTURE_ROOT="${NAULA_FIXTURE_ROOT}")
add_test(NAME git_fixtures_build COMMAND ${CMAKE_COMMAND} -DROOT=${NAULA_FIXTURE_ROOT} -P ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/make_repositories.cmake)
add_test(NAME git_fixtures_remove COMMAND ${CMAKE_COMMAND} -E remove_directory ${NAULA_FIXTURE_ROOT})
set_tests_properties(git_fixtures_build PROPERTIES FIXTURES_SETUP git_fixtures TIMEOUT 120)
set_tests_properties(git_fixtures_remove PROPERTIES FIXTURES_CLEANUP git_fixtures)
set_tests_properties(git_test PROPERTIES FIXTURES_REQUIRED git_fixtures
    ENVIRONMENT "HOME=${NAULA_FIXTURE_ROOT}/home;USERPROFILE=${NAULA_FIXTURE_ROOT}/home;XDG_CONFIG_HOME=${NAULA_FIXTURE_ROOT}/home/xdg;GIT_CONFIG_GLOBAL=${NAULA_FIXTURE_ROOT}/home/gitconfig;GIT_CONFIG_NOSYSTEM=1")

set(NAULA_ORG_CHANGE_HOME "${CMAKE_CURRENT_BINARY_DIR}/org_change_home")
file(MAKE_DIRECTORY "${NAULA_ORG_CHANGE_HOME}")
naula_test(org_change_test)
target_link_libraries(org_change_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(org_change_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}" NAULA_CMAKE="${CMAKE_COMMAND}")
set_tests_properties(org_change_test PROPERTIES TIMEOUT 300
    ENVIRONMENT "HOME=${NAULA_ORG_CHANGE_HOME};USERPROFILE=${NAULA_ORG_CHANGE_HOME};XDG_CONFIG_HOME=${NAULA_ORG_CHANGE_HOME}/xdg;GIT_CONFIG_GLOBAL=${NAULA_ORG_CHANGE_HOME}/gitconfig;GIT_CONFIG_NOSYSTEM=1")

naula_test(reconcile_org_test)
target_link_libraries(reconcile_org_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(reconcile_org_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")

naula_test(home_test)
target_link_libraries(home_test PRIVATE naula naula_allocator)

naula_test(provider_github_test http_fixture.c)
target_link_libraries(provider_github_test PRIVATE naula_test_hooks naula_allocator)
target_compile_definitions(provider_github_test PRIVATE NAULA_GITHUB_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/github")
if(WIN32)
    target_link_libraries(provider_github_test PRIVATE ws2_32)
endif()

naula_test(provider_gitea_test http_fixture.c)
target_link_libraries(provider_gitea_test PRIVATE naula_test_hooks naula_allocator_counting)
target_compile_definitions(provider_gitea_test PRIVATE NAULA_FORGEJO_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/forgejo")

naula_test(provider_github_write_test http_fixture.c)
target_link_libraries(provider_github_write_test PRIVATE naula_test_hooks naula_allocator)

naula_test(provider_gitea_write_test http_fixture.c)
target_link_libraries(provider_gitea_write_test PRIVATE naula_test_hooks naula_allocator)
target_compile_definitions(provider_gitea_write_test PRIVATE NAULA_FORGEJO_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/forgejo")

naula_test(provider_github_checks_test http_fixture.c)
target_link_libraries(provider_github_checks_test PRIVATE naula_test_hooks naula_allocator_counting)

naula_test(provider_github_facts_test http_fixture.c fact_routes.c)
target_link_libraries(provider_github_facts_test PRIVATE naula_test_hooks naula_allocator)

naula_test(provider_gitea_checks_test http_fixture.c)
target_link_libraries(provider_gitea_checks_test PRIVATE naula_test_hooks naula_allocator_counting)

naula_test(provider_facts_test http_fixture.c)
target_link_libraries(provider_facts_test PRIVATE naula_test_hooks naula_allocator_counting)

naula_test(provider_memo_test)
target_link_libraries(provider_memo_test PRIVATE naula naula_allocator)

naula_test(provider_web_test http_fixture.c)
target_link_libraries(provider_web_test PRIVATE naula_test_hooks naula_allocator)

naula_test(provider_network_test)
target_link_libraries(provider_network_test PRIVATE naula naula_allocator)
set_tests_properties(provider_network_test PROPERTIES LABELS network)
if(WIN32)
    target_link_libraries(provider_gitea_test PRIVATE ws2_32)
    target_link_libraries(provider_web_test PRIVATE ws2_32)
    target_link_libraries(provider_facts_test PRIVATE ws2_32)
    target_link_libraries(provider_github_write_test PRIVATE ws2_32)
    target_link_libraries(provider_gitea_write_test PRIVATE ws2_32)
    target_link_libraries(provider_github_checks_test PRIVATE ws2_32)
    target_link_libraries(provider_gitea_checks_test PRIVATE ws2_32)
    target_link_libraries(provider_github_facts_test PRIVATE ws2_32)
endif()

naula_test(repo_file_test)
target_link_libraries(repo_file_test PRIVATE naula naula_allocator_counting)
target_compile_definitions(repo_file_test PRIVATE NAULA_REPO_FILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/repo-file"
    NAULA_REPO_FILE_FORMAT_ONE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/repo-file-format-one/repo.json")

naula_test(org_test)
target_link_libraries(org_test PRIVATE naula naula_allocator)
target_compile_definitions(org_test PRIVATE NAULA_REPO_FILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/repo-file")

naula_test(repo_file_schema_parity_test schema_json.c schema_pattern.c schema_validate.c)
target_include_directories(repo_file_schema_parity_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(repo_file_schema_parity_test PRIVATE naula naula_allocator)
target_compile_definitions(repo_file_schema_parity_test PRIVATE NAULA_REPO_SCHEMA="${PROJECT_SOURCE_DIR}/schema/repo.schema.json"
    NAULA_REPO_FILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/repo-file"
    NAULA_REPO_SCHEMA_CASES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/repo-file-schema")

# Holds an allocator of its own, so none of the two is linked.
naula_test(json_overwrite_test)
target_link_libraries(json_overwrite_test PRIVATE naula)

naula_test(json_test)
target_link_libraries(json_test PRIVATE naula naula_allocator_counting)

# Without the thread sanitizer json_threads_test cannot see the race, so a cJSON that lost the change is refused here.
file(STRINGS "${CMAKE_SOURCE_DIR}/vendor/cjson/cJSON.c" naula_cjson_global_error REGEX "global_error")
if(naula_cjson_global_error)
    message(FATAL_ERROR "vendor/cjson/cJSON.c keeps the place of the last failure in a global, which races between threads: apply vendor/cjson/naula.patch, as vendor/cjson/CHANGES.md says")
endif()
naula_test(json_threads_test)
target_link_libraries(json_threads_test PRIVATE naula naula_allocator Threads::Threads)

naula_test(resolve_test http_fixture.c fake_forge.c fake_cache.c)
target_link_libraries(resolve_test PRIVATE naula_test_hooks naula_allocator_counting)
target_compile_definitions(resolve_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
if(WIN32)
    target_link_libraries(resolve_test PRIVATE ws2_32)
endif()

# download's test hooks, plain http among them, which these tests take for a loopback fixture.
foreach(name provider_github_test provider_gitea_test provider_github_write_test provider_gitea_write_test
        provider_github_checks_test provider_github_facts_test provider_gitea_checks_test provider_web_test
        provider_facts_test resolve_test)
    target_include_directories(${name} PRIVATE ${download_SOURCE_DIR}/src)
endforeach()

naula_test(custody_test fake_forge.c fake_cache.c)
target_link_libraries(custody_test PRIVATE naula_test_hooks naula_allocator)
target_compile_definitions(custody_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")

naula_test(layout_plan_test)
target_link_libraries(layout_plan_test PRIVATE naula naula_allocator_counting)

naula_test(layout_apply_test)
target_link_libraries(layout_apply_test PRIVATE naula_test_hooks naula_allocator_counting)
# Every allocation and every crash boundary is a full run with its disk flushes, which takes minutes on CI runners.
set_tests_properties(layout_apply_test PROPERTIES TIMEOUT 900)
target_compile_definitions(layout_apply_test PRIVATE NAULA_TEST_HOOKS NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")

if(NAULA_COMMAND_LINE)
    add_subdirectory(cli)
    naula_test(host_patience_test)
    target_link_libraries(host_patience_test PRIVATE naula_cli_testing naula_allocator)
    naula_test(parallel_test)
    target_link_libraries(parallel_test PRIVATE naula_cli_testing naula_allocator)
    naula_test(disk_lock_test)
    target_link_libraries(disk_lock_test PRIVATE naula_cli_testing naula_allocator)
    target_include_directories(disk_lock_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_definitions(disk_lock_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
endif()

naula_test(custody_attack_test fake_forge.c fake_cache.c)
target_link_libraries(custody_attack_test PRIVATE naula_test_hooks naula_allocator)
target_compile_definitions(custody_attack_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
