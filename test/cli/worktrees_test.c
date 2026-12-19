#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "worktrees.h"

/** The clone `tool` in the case's folder, with the nested clone `inner`, and where it would move. */
typedef struct moving_clone {
    char path[1300];
    char inner[1400];
    char target[1300];
} moving_clone;

static void make_moving_clone(moving_clone *made) {
    const char *const files[] = {"README", "first", NULL};
    case_number++;
    start_case();
    make_repo("tool", files);
    path_in(made->path, "tool");
    path_in(made->target, "moved/tool");
    snprintf(made->inner, sizeof made->inner, "%s/inner", made->path);
    git(NULL, "init", "--quiet", made->inner, NULL);
}

/** Why the clone may not move, "" where it may; `status` receives what the judgement answers. */
static const char *judge(const moving_clone *made, naula_status *status) {
    static char why[3000];
    cli_paths known = {NULL, 0};
    cli_move_judgement judgement;
    *status = cli_worktrees_judge_move(made->path, made->target, &known, &judgement);
    snprintf(why, sizeof why, "%s", *status == NAULA_OK && judgement.why != NULL ? judgement.why : "");
    if (*status == NAULA_OK) {
        cli_move_judgement_release(&judgement);
    }
    return why;
}

static void expect_kept_for(const moving_clone *made, const char *wanted) {
    naula_status status = NAULA_OK;
    const char *why = judge(made, &status);
    CHECK(status == NAULA_OK);
    expect_text(why, wanted, 1, "why the clone stays");
}

static void a_configuration_nobody_can_read_keeps_the_clone(void) {
    moving_clone made;
    char config[1500];
    char set_aside[1500];
    naula_status status = NAULA_OK;
    make_moving_clone(&made);
    check_text(judge(&made, &status), "", "the clone may move");
    CHECK(status == NAULA_OK);
    snprintf(config, sizeof config, "%s/.git/config", made.inner);
    write_text(config, "[core]\n\tworktree = \"never closed\n");
    expect_kept_for(&made, "inner/.git/config");
    snprintf(set_aside, sizeof set_aside, "%s/.git/config/in-its-place", made.inner);
    CHECK(remove(config) == 0);
    write_text(set_aside, "");
    expect_kept_for(&made, "inner/.git/config");
}

/** git reads the name of a setting in any case, and keeps it as it was typed. */
static void a_setting_is_found_however_it_is_written(void) {
    moving_clone made;
    char config[1500];
    char text[1700];
    make_moving_clone(&made);
    snprintf(config, sizeof config, "%s/.git/config", made.inner);
    snprintf(text, sizeof text, "[CORE]\n\tWorkTree = %s\n", made.inner);
    write_text(config, text);
    expect_kept_for(&made, "core.worktree in ");
}

/** @implNote On Windows a run that cannot allocate its handle list says it could not start, which keeps the clone too. */
static void expect_no_move_at_any_failed_allocation(const moving_clone *made) {
    naula_status status = NAULA_OK;
    naula_memory_fail_at(0);
    CHECK(judge(made, &status)[0] != '\0' && status == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        const char *why = judge(made, &status);
        naula_memory_fail_at(0);
        if ((status != NAULA_OUT_OF_MEMORY && why[0] == '\0') || naula_memory_live_blocks() != live) {
            fprintf(stderr, "failing allocation %llu of %llu answered %d and left %lld blocks\n",
                    (unsigned long long)attempt, (unsigned long long)attempts, (int)status,
                    (long long)naula_memory_live_blocks() - (long long)live);
            check_failures++;
        }
    }
}

static void a_setting_is_never_passed_over_for_memory_that_ran_out(void) {
    moving_clone made;
    char config[1500];
    make_moving_clone(&made);
    snprintf(config, sizeof config, "%s/.git/config", made.inner);
    git(NULL, "config", "--file", config, "core.worktree", made.inner, NULL);
    expect_no_move_at_any_failed_allocation(&made);
}

static void a_worktree_is_never_passed_over_for_memory_that_ran_out(void) {
    moving_clone made;
    char beside[1300];
    char modules[1500];
    make_moving_clone(&made);
    path_in(beside, "beside");
    git(made.path, "worktree", "add", "--quiet", "--detach", beside, NULL);
    snprintf(modules, sizeof modules, "%s/.git/worktrees/beside/modules/thing/HEAD", made.path);
    write_text(modules, "ref: refs/heads/main\n");
    expect_no_move_at_any_failed_allocation(&made);
}

int main(void) {
    naula_json_use_allocator();
    a_configuration_nobody_can_read_keeps_the_clone();
    a_setting_is_found_however_it_is_written();
    a_setting_is_never_passed_over_for_memory_that_ran_out();
    a_worktree_is_never_passed_over_for_memory_that_ran_out();
    check_failures += fixture_check_failures();
    return check_summary("worktrees_test");
}
