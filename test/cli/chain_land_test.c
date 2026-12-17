#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "chain_fixture.h"
#include "check.h"
#include "naula/json.h"

#define RUN_ON(branch, state) \
    "{\"workflow\":\"" WORKFLOW "\",\"branch\":\"" branch "\",\"event\":\"push\",\"state\":\"" state "\"}"
#define OLD_FAILURE \
    "[{\"workflow\":\"" WORKFLOW "\",\"branch\":\"main\",\"event\":\"push\",\"state\":\"failed\",\"attempt\":1}]"
#define EACH(answers) "{\"*\":[" answers "]}"
#define GIT(...) ((const char *const[]){"git", __VA_ARGS__, NULL})

enum { POLL = 0, APPEAR = 1, ANSWER = 2, SCRIPT = 3 };

/** Sets a time of the run, in milliseconds. */
static void set_time(int which, unsigned milliseconds) {
    static char entries[3][60];
    static const char *const names[] = {"POLL", "APPEAR", "ANSWER"};
    snprintf(entries[which], sizeof entries[which], "NAULA_TEST_CHAIN_%s_MS=%u", names[which], milliseconds);
    here.environment[which] = entries[which];
}

/** Publishes a repo that pins one or two others at their newest commit now, and takes a push to its branch. */
static void publish_on(unsigned number, const char *name, unsigned first, const char *first_name, unsigned second,
                       const char *second_name) {
    char one[512];
    char other[512] = "";
    char list[1100];
    char path[1024];
    pin(one, sizeof one, first_name, first, NULL);
    if (second != 0) {
        pin(other, sizeof other, second_name, second, NULL);
    }
    depend(list, sizeof list, one, second == 0 ? NULL : other);
    publish(number, name, list);
    folder_of(name, path);
    git(path, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
}

static void start_landing(void) {
    naula_run_result_release(&here.last);
    start_case();
    set_time(POLL, 50);
    set_time(APPEAR, 600000);
    set_time(ANSWER, 600000);
}

/** `left` pins `base`, which then gets a newer commit. */
static void make_two(void) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    go_on("base");
}

/** make_two with `top` on `left`. */
static void make_three(void) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish_on(404, "top", 402, "left", 0, NULL);
    go_on("base");
}

/** `left` and `right` on `base`, and `top` on both. */
static void make_four(void) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish_on(403, "right", 401, "base", 0, NULL);
    publish_on(404, "top", 402, "left", 403, "right");
    go_on("base");
}

static void answer(unsigned number, const char *checks) {
    snprintf(served(number)->checks, CHECKS_SIZE, "%s", checks);
}

/**
 * Has a shell script run at every point of the landing, with the point in `$1` and the repo in `$2`. It knows the case's
 * folder as `$here`, some of the forge's repos as `$left` and `$right`, and `first <name>`, which is true once.
 */
static void at_each_point(const char *text) {
    static char entry[1200];
    char script[4096];
    char path[1024];
    snprintf(script, sizeof script,
             "unset $(git rev-parse --local-env-vars)\nset -e\nhere='%s'\nleft=\"$here/forge/left\"\n"
             "right=\"$here/forge/right\"\n"
             "first() { if [ -e \"$here/did-$1\" ]; then return 1; fi; : > \"$here/did-$1\"; }\n"
             "push_to() { git -C \"$1\" commit --quiet --allow-empty -m theirs; }\n"
             "update_of() { git -C \"$1\" for-each-ref --format='%%(refname:short)' refs/heads/naula-update; }\n"
             "%s\nexit 0\n",
             here.folder, text);
    path_in(path, "script.sh");
    write_text(path, script);
    snprintf(entry, sizeof entry, "NAULA_TEST_CHAIN_SCRIPT=%s", path);
    here.environment[SCRIPT] = entry;
}

static int land_as(const char *form) {
    char root[1024];
    path_in(root, "root");
    int code = naula("update", "--chain", "--land", "--root", root, "base", form, NULL);
    drop_returns(here.last.output);
    return code;
}

static int land(void) {
    return land_as(NULL);
}

static size_t count_in(const char *text, const char *wanted) {
    size_t count = 0;
    for (const char *at = text == NULL ? NULL : strstr(text, wanted); at != NULL; at = strstr(at + 1, wanted)) {
        count++;
    }
    return count;
}

static void expect_said(const char *text, size_t times, const char *label) {
    size_t found = count_in(here.last.output, text);
    if (found != times) {
        fprintf(stderr, "%s: \"%s\" is said %zu times, expected %zu:\n%s\n%s\n", label, text, found, times,
                here.last.output == NULL ? "" : here.last.output, here.last.error == NULL ? "" : here.last.error);
        check_failures++;
    }
}

/** repo.json of `name` at the forge's `branch` holds `text`. */
static void expect_in_file(const char *name, const char *branch, const char *text, const char *label) {
    char path[1024];
    char object[120];
    naula_run_result result;
    folder_of(name, path);
    snprintf(object, sizeof object, "%s:repo.json", branch);
    if (run_in(path, GIT("cat-file", "blob", object), NULL, &result)) {
        expect_text(result.output, text, 1, label);
        naula_run_result_release(&result);
    }
}

/** `name` at `branch` pins the newest commit of `dependency`. */
static void expect_pinned(const char *name, const char *branch, const char *dependency, const char *label) {
    char tip[65];
    tip_of(dependency, tip);
    expect_in_file(name, branch, tip, label);
}

static void expect_tip(const char *name, const char tip[65], const char *label) {
    char now[65];
    tip_of(name, now);
    check_text(now, tip, label);
}

/** How many update branches the forge's repo has, and the name of the first. */
static size_t find_updates(const char *name, char branch[80]) {
    char path[1024];
    naula_run_result result;
    size_t count = 0;
    branch[0] = '\0';
    folder_of(name, path);
    if (run_in(path, GIT("for-each-ref", "--format=%(refname:short)", "refs/heads/naula-update"), NULL, &result)) {
        count = count_in(result.output, "naula-update/");
        snprintf(branch, 80, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        naula_run_result_release(&result);
    }
    return count;
}

static void expect_updates(const char *name, size_t count, const char *label) {
    char branch[80];
    size_t found = find_updates(name, branch);
    if (found != count) {
        fprintf(stderr, "%s: %s has %zu update branches, expected %zu\n", label, name, found, count);
        check_failures++;
    }
}

static void a_chain_lands_step_by_step(void) {
    static const char *const names[] = {"left", "right", "top"};
    char before[65];
    char tips[3][65];
    char path[1024];
    make_four();
    tip_of("left", before);
    expect_exit(land(), 0, "a chain whose CI passes");
    expect_pinned("left", "main", "base", "left pins base");
    expect_pinned("right", "main", "base", "right pins base");
    expect_pinned("top", "main", "left", "top pins what left landed");
    expect_pinned("top", "main", "right", "top pins what right landed");
    folder_of("left", path);
    strcat(before, "\n");
    expect_git(path, GIT("rev-parse", "main~1"), before, "one commit on what was there");
    expect_said("  prepared ", 3, "each repo is prepared once");
    expect_said("  waits for the CI of ", 3, "each waits");
    expect_said("  landed, main ", 3, "each lands");
    expect_said("\nlanded\n", 1, "the summary");
    expect_said("\ncurrent\n  org/base\n", 1, "the start has its end too");
    expect_said("3 of 3 landed\n", 1, "the last line");
    expect_said("run it with --land", 0, "it is being run so");
    for (size_t index = 0; index < 3; index++) {
        tip_of(names[index], tips[index]);
        expect_updates(names[index], 1, "a landing");
    }
    expect_exit(land(), 0, "the same chain again");
    expect_output("nothing to move", 1, "the same chain again");
    expect_said("0 of 0 landed\n", 1, "the same chain again");
    for (size_t index = 0; index < 3; index++) {
        expect_tip(names[index], tips[index], "the same chain again");
        expect_updates(names[index], 1, "the same chain again");
    }
}

static void a_failure_is_run_again_once(void) {
    make_two();
    answer(402, EACH(RUN("failed") "," RUN("failed") "," RUN("passed")));
    expect_exit(land(), 0, "CI that fails once");
    expect_pinned("left", "main", "base", "CI that fails once");
    CHECK(count_in(here.log, "rerun 402") == 1);
    expect_said("  runs again, as a job failed: https://forge.example/402/checks/", 1, "the rerun with its link");
}

/** What a host shows right after a rerun may still be the attempt before it. */
static void an_old_failure_still_shown_is_no_second_one(void) {
    make_two();
    answer(402, EACH(RUN("failed") "," RUN("failed") "," OLD_FAILURE "," OLD_FAILURE "," RUN("running") "," RUN("passed")));
    expect_exit(land(), 0, "a host slow to show a rerun");
    CHECK(count_in(here.log, "rerun 402") == 1);
    expect_pinned("left", "main", "base", "a host slow to show a rerun");
}

/** left fails and right, which does not need it, passes; top needs both, second needs top and third needs second. */
static void a_second_failure_stops_what_hangs_on_it(void) {
    char path[1024];
    char left[65];
    char top[65];
    char branch[80];
    char theirs[65];
    make_four();
    publish_on(411, "second", 404, "top", 0, NULL);
    publish_on(412, "third", 411, "second", 0, NULL);
    answer(402, EVERY("failed"));
    tip_of("left", left);
    tip_of("top", top);
    expect_exit(land(), 1, "CI that fails twice");
    CHECK(count_in(here.log, "rerun 402") == 1);
    expect_tip("left", left, "a commit that failed is not landed");
    expect_tip("top", top, "what needs it stays");
    expect_pinned("right", "main", "base", "what waited is finished");
    expect_said("  stopped, failed: its CI failed, and failed again when it ran once more: https://forge.example/402/", 1,
                "the stop with its link");
    expect_said("; its update is on naula-update/", 1, "the branch a person finishes it on");
    expect_said("\nnot reached\n", 1, "the heading");
    expect_said("waits for org/left, which failed\n", 1, "one level down");
    expect_said("waits for org/top, which was not reached\n", 1, "two levels down");
    expect_said("waits for org/second, which was not reached\n", 1, "three levels down");
    expect_said("1 of 5 landed\n", 1, "the last line");
    expect_updates("top", 0, "nothing of it was started");
    expect_updates("third", 0, "nothing of it was started");

    CHECK(find_updates("left", branch) == 1);
    folder_of("left", path);
    git(path, "checkout", "--quiet", branch, NULL);
    commit_file("forge/left", "fixed.txt", "fixed\n");
    git(path, "checkout", "--quiet", "main", NULL);
    revision(path, branch, theirs);
    answer(402, EVERY("passed"));
    expect_exit(land(), 0, "the run after a person finished it");
    expect_said("  took up ", 1, "what the person did is taken as it is");
    expect_tip("left", theirs, "and landed");
    expect_pinned("top", "main", "left", "top goes on from there");
    expect_pinned("top", "main", "right", "with what landed in the run before");
    expect_pinned("second", "main", "top", "two levels down");
    expect_pinned("third", "main", "second", "three levels down");
    expect_said("4 of 4 landed\n", 1, "the last line");
}

/** other needs right alone, which lands after left stopped, so only the stop keeps it from its turn. */
static void nothing_new_starts_after_a_stop(void) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish_on(403, "right", 401, "base", 0, NULL);
    publish_on(405, "other", 403, "right", 0, NULL);
    go_on("base");
    answer(402, EVERY("failed"));
    answer(403, EACH(RUN("running") "," RUN("running") "," RUN("running") "," RUN("running") "," RUN("running") ","
                     RUN("passed")));
    expect_exit(land(), 1, "a stop before another repo's turn");
    expect_pinned("right", "main", "base", "what waited is finished");
    expect_updates("other", 0, "what waited for that is not started");
    expect_said("  org/other  nothing new was started once org/left stopped\n", 1, "why");
}

static void a_run_that_never_appears_is_unanswered(void) {
    char left[65];
    make_two();
    tip_of("left", left);
    answer(402, "");
    set_time(APPEAR, 300);
    expect_exit(land(), 1, "no run");
    expect_said("  stopped, unanswered: no run of its CI that tests it appeared in time; a commit by a person on that "
                "branch starts one", 1, "no run");
    expect_said("\nunanswered\n  org/left  ", 1, "the summary");
    expect_tip("left", left, "nothing landed");
    answer(402, EVERY("passed"));
    set_time(APPEAR, 600000);
    expect_exit(land(), 0, "the run after it");
    expect_said("  took up ", 1, "the branch that waited is taken up");
    expect_pinned("left", "main", "base", "the run after it");
    expect_updates("left", 1, "the run after it");
}

static void a_run_that_never_ends_is_unanswered(void) {
    char left[65];
    make_two();
    tip_of("left", left);
    answer(402, EVERY("running"));
    set_time(APPEAR, 1);
    set_time(ANSWER, 1500);
    expect_exit(land(), 1, "a run that never ends");
    expect_said("  stopped, unanswered: its CI did not end in time", 1, "a run that never ends");
    expect_tip("left", left, "nothing landed");
}

static void a_job_no_machine_takes_is_no_failure(void) {
    make_two();
    answer(402, EACH(RUN("unclaimed") "," RUN("unclaimed") "," RUN("unclaimed") "," RUN("unclaimed") "," RUN("passed")));
    expect_exit(land(), 0, "a job that loses its machine twice");
    CHECK(count_in(here.log, "rerun 402") == 2);
    expect_pinned("left", "main", "base", "a job that loses its machine twice");
}

static void a_failure_nobody_may_run_again_stops(void) {
    make_two();
    answer(402, EVERY("failed"));
    served(402)->refuse_rerun = 1;
    expect_exit(land(), 1, "a rerun the token may not ask for");
    expect_output("its CI failed and could not be run again: forbidden: ", 1, "why");
    expect_output("https://forge.example/402/checks/", 1, "the link");
}

static void a_branch_that_moved_is_started_on_again(void) {
    char left[1024];
    make_two();
    folder_of("left", left);
    at_each_point("if [ $1 = look ] && first look; then push_to \"$left\"; fi");
    expect_exit(land(), 0, "a push to main while the update waits");
    expect_said("  is started on again, as its working branch took another push\n", 1, "what moved");
    expect_git(left, GIT("log", "-1", "--format=%s", "main~1"), "theirs\n", "their push stays");
    expect_pinned("left", "main", "base", "and the update lands on it");
    expect_updates("left", 2, "a branch for each start");
}

/** The push comes after the last reading of the branches, so it is git that has to refuse naula's own. */
static void a_push_just_before_the_landing_is_never_lost(void) {
    char left[1024];
    make_two();
    folder_of("left", left);
    at_each_point("if [ $1 = pushing ] && first pushing; then push_to \"$left\"; fi");
    expect_exit(land(), 0, "a push just before the landing");
    expect_said("  the landing was not taken: push-refused: ", 1, "git refused it");
    expect_git(left, GIT("log", "-1", "--format=%s", "main~1"), "theirs\n", "their push stays");
    expect_pinned("left", "main", "base", "the update lands on it");
}

static void a_branch_that_keeps_moving_stops(void) {
    char left[1024];
    make_two();
    folder_of("left", left);
    at_each_point("if [ $1 = look ]; then push_to \"$left\"; fi");
    expect_exit(land(), 1, "a push to main each time");
    expect_said("  is started on again, as its working branch took another push\n", 3, "three times at most");
    expect_output("its working branch took another push, and it was started on again 3 times already", 1, "why it stops");
    expect_git(left, GIT("log", "--format=%s", "main"), "theirs\ntheirs\ntheirs\ntheirs\nfirst\n",
               "nothing of naula's is on main");
    expect_updates("left", 4, "a branch for each start");
}

/** The home is gone for the push and back for the next look, where the commit has failed meanwhile. */
static void a_pass_that_turned_into_a_failure_lands_nothing(void) {
    char left[65];
    make_two();
    tip_of("left", left);
    answer(402, EACH(RUN("passed") "," RUN("failed")));
    at_each_point("if [ $1 = landing ]; then mv \"$left/.git\" \"$left/away\"; fi\n"
                  "if [ $1 = pause ] && [ -e \"$left/away\" ]; then mv \"$left/away\" \"$left/.git\"; fi");
    expect_exit(land(), 1, "a verdict that changed");
    expect_said("  the landing was not taken: ", 1, "the push that failed");
    expect_said("  stopped, failed: its CI failed, and failed again", 1, "the newest verdict counts");
    expect_tip("left", left, "nothing landed");
}

static void expect_taken_with_it(const char *point) {
    char left[1024];
    char script[400];
    make_two();
    folder_of("left", left);
    snprintf(script, sizeof script,
             "if [ $1 = %s ] && first time; then\n"
             "git -C \"$left\" checkout --quiet \"$(update_of \"$left\")\"\npush_to \"$left\"\n"
             "git -C \"$left\" checkout --quiet main\nfi",
             point);
    at_each_point(script);
    expect_exit(land(), 0, point);
    expect_said("  is started on again, as its update branch was moved\n", 1, "it is seen");
    expect_git(left, GIT("log", "-1", "--format=%s", "main"), "theirs\n", "their commit landed");
    expect_pinned("left", "main", "base", "with the update");
    expect_updates("left", 1, "the same branch");
}

/** Before the look at it, and after its CI passed and right before it would land. */
static void an_update_a_person_moves_meanwhile_is_taken_with_it(void) {
    expect_taken_with_it("look");
    expect_taken_with_it("passed");
}

static void an_update_that_is_deleted_meanwhile_is_not_landed(void) {
    char left[65];
    make_two();
    tip_of("left", left);
    at_each_point("if [ $1 = look ] && first look; then git -C \"$left\" branch --quiet -D \"$(update_of \"$left\")\"; fi");
    expect_exit(land(), 1, "an update branch that was deleted");
    expect_said("  stopped, failed: its update branch was deleted while it waited\n", 1, "why");
    expect_tip("left", left, "nothing landed");
    expect_updates("left", 0, "it is not made again in the same run");
    expect_exit(land(), 0, "the run after it makes it anew");
    expect_pinned("left", "main", "base", "the run after it");
}

static void a_protected_branch_stops_the_landing(void) {
    char path[1024];
    char left[65];
    make_two();
    folder_of("left", path);
    tip_of("left", left);
    write_hook(path, ".git/hooks/update",
               "#!/bin/sh\nif [ \"$1\" = refs/heads/main ]; then\n"
               "echo 'protected, see https://someone:hunter2@example.invalid/rules'\nexit 1\nfi\n");
    expect_exit(land(), 1, "a protected branch");
    expect_said("  the landing was not taken: push-refused: ", 3, "it is tried three times");
    expect_output("its home did not take the landing: push-refused: ", 1, "why");
    expect_output("example.invalid/rules", 1, "what the host said");
    expect_output("hunter2", 0, "no password");
    expect_output("\nerror: ", 0, "an event is one line, however many its host answers in");
    expect_tip("left", left, "main stays");
    expect_updates("left", 1, "the update stays");
}

/** The home is there for every look and gone for every landing, which would else go on for good, as the commit passed. */
static void a_landing_that_never_gets_to_its_push_ends(void) {
    char left[65];
    make_two();
    tip_of("left", left);
    at_each_point("if [ $1 = passed ]; then mv \"$left/.git\" \"$left/away\"; fi\n"
                  "if [ $1 = pause ] && [ -e \"$left/away\" ]; then mv \"$left/away\" \"$left/.git\"; fi");
    expect_exit(land(), 1, "a home that is gone whenever it would land");
    expect_said("  the landing was not taken: ", 3, "three times at most");
    expect_output("its home did not take the landing: ", 1, "why it stops");
    expect_tip("left", left, "nothing landed");
}

/** One push that went wrong is no reason to end a run of hours; a host that never takes the update is. */
static void an_update_its_home_did_not_take_is_pushed_again(void) {
    char path[1024];
    char hook[1300];
    char mark[1024];
    make_two();
    folder_of("left", path);
    path_in(mark, "refused");
    snprintf(hook, sizeof hook, "#!/bin/sh\nif [ -e '%s' ]; then exit 0; fi\n: > '%s'\necho 'not now'\nexit 1\n", mark,
             mark);
    write_hook(path, ".git/hooks/pre-receive", hook);
    expect_exit(land(), 0, "an update refused once");
    expect_said("  the push of its update was not taken: push-refused: ", 1, "it is said");
    expect_pinned("left", "main", "base", "an update refused once");
    make_two();
    write_hook(path, ".git/hooks/pre-receive", "#!/bin/sh\necho 'never'\nexit 1\n");
    expect_exit(land(), 1, "an update refused each time");
    expect_said("  the push of its update was not taken: push-refused: ", 2, "it is tried three times");
    expect_said("  stopped, failed: push-refused: ", 1, "and then stops");
    expect_updates("left", 0, "nothing is there");
}

static void expect_killed_and_finished(const char *point, const char *word) {
    char script[80];
    make_two();
    snprintf(script, sizeof script, "if [ $1 = %s ]; then exit 70; fi", point);
    at_each_point(script);
    expect_exit(land(), 70, point);
    here.environment[SCRIPT] = NULL;
    expect_exit(land(), 0, point);
    expect_output(word, 1, point);
    expect_pinned("left", "main", "base", point);
    expect_updates("left", 1, point);
}

static void a_killed_run_is_finished_by_the_next(void) {
    expect_killed_and_finished("prepared", "  took up ");
    expect_killed_and_finished("landing", "  took up ");
    expect_killed_and_finished("pushed", "nothing to move");
}

/** left has landed and nothing of top is there, so the next run has to see by the repos alone that top is behind left. */
static void a_run_killed_between_two_steps_is_finished_by_the_next(void) {
    char left[65];
    make_three();
    at_each_point("if [ $1 = landed ]; then exit 70; fi");
    expect_exit(land(), 70, "killed once left landed");
    tip_of("left", left);
    here.environment[SCRIPT] = NULL;
    expect_exit(land(), 0, "the run after it");
    expect_tip("left", left, "what landed stays");
    expect_pinned("top", "main", "left", "and top goes on from it");
    expect_said("1 of 1 landed\n", 1, "the last line");
}

static void a_silent_host_is_waited_for_and_said_once(void) {
    make_two();
    answer(402, EACH("\"silent\",\"silent\",\"silent\"," RUN("passed")));
    expect_exit(land(), 0, "a host that is silent for a while");
    expect_said("  no answer, so it is asked again until its time is over: ", 1, "it is said once");
    expect_pinned("left", "main", "base", "a host that is silent for a while");
}

static void the_silence_of_one_host_is_said_once_for_all_its_repos(void) {
    make_four();
    answer(402, EACH("\"silent\",\"silent\"," RUN("passed")));
    answer(403, EACH("\"silent\",\"silent\"," RUN("passed")));
    expect_exit(land(), 0, "a host silent for two repos");
    expect_said("  no answer, so it is asked again until its time is over: ", 1, "it is said once");
    expect_said("3 of 3 landed\n", 1, "all land once it is back");
}

static void a_host_that_stays_silent_ends_its_repo_unanswered(void) {
    char left[65];
    make_three();
    tip_of("left", left);
    answer(402, EACH("\"silent\""));
    set_time(ANSWER, 1500);
    expect_exit(land(), 1, "a host that stays silent");
    expect_said("  stopped, unanswered: its home did not answer in time: timed_out: ", 1, "a host that stays silent");
    expect_said("waits for org/left, which got no answer\n", 1, "what needs it");
    expect_tip("left", left, "nothing landed");
}

/** The forge says that its budget is back in three seconds, and a run that looks twenty times a second asks nothing. */
static void a_spent_budget_is_left_alone(void) {
    char path[1100];
    char text[TEXT_SIZE];
    long first = 0;
    long second = 0;
    make_two();
    at_each_point("if [ $1 = look ]; then date +%s >> \"$here/looks\"; fi");
    answer(402, EACH("\"spent\"," RUN("passed")));
    expect_exit(land(), 0, "a spent budget");
    expect_said("  no answer, so it is asked again until its time is over: rate_limited: ", 1, "it is said once");
    expect_pinned("left", "main", "base", "a spent budget");
    path_in(path, "forge.json.checks");
    read_text(path, text, sizeof text);
    if (count_in(text, "read 402 ") != 3) {
        fprintf(stderr, "it is asked once for each answer, and once at the end:\n%s\n", text);
        check_failures++;
    }
    path_in(path, "looks");
    read_text(path, text, sizeof text);
    if (sscanf(text, "%ld %ld", &first, &second) != 2 || second - first < 2) {
        fprintf(stderr, "the second look came before the budget was back:\n%s\n", text);
        check_failures++;
    }
}

static void a_home_silent_while_the_update_is_made_is_asked_again(void) {
    make_two();
    at_each_point("if [ $1 = starting ] && first starting; then mv \"$left/.git\" \"$left/away\"; fi\n"
                  "if [ $1 = pause ] && [ -e \"$left/away\" ]; then mv \"$left/away\" \"$left/.git\"; fi");
    expect_exit(land(), 0, "a home silent while the update is made");
    expect_said("  no answer, so it is asked again until its time is over: ", 1, "it is said once");
    expect_pinned("left", "main", "base", "a home silent while the update is made");
}

/** check asks every repo of the account who it says it is, so one that is silent keeps it from an answer for left. */
static void a_check_that_was_not_answered_is_no_failure(void) {
    make_two();
    publish(409, "silent", NULL);
    served(409)->timed_out = 1;
    set_time(ANSWER, 1);
    expect_exit(land(), 1, "a check without an answer");
    expect_said("  stopped, unanswered: its update could not be made in time: check-unheard: ", 1, "why");
    expect_output("refuses it", 0, "nothing was refused");
    expect_output("a person can finish it", 0, "and there is nothing to finish");
    expect_updates("left", 0, "nothing was pushed");
}

static void development_is_what_moves(void) {
    char left[1024];
    char before[65];
    make_two();
    folder_of("left", left);
    git(left, "branch", "development", NULL);
    revision(left, "main", before);
    expect_exit(land(), 0, "a repo with development");
    expect_said("  landed, development ", 1, "a repo with development");
    expect_pinned("left", "development", "base", "a repo with development");
    expect_tip("left", before, "main stays");
}

/** main was the branch custody read when the update was made, and is not any more when it would land. */
static void main_is_left_alone_once_there_is_development(void) {
    char left[1024];
    char before[65];
    make_two();
    folder_of("left", left);
    revision(left, "main", before);
    at_each_point("if [ $1 = look ] && first look; then git -C \"$left\" branch development; fi");
    expect_exit(land(), 0, "development appears while the update waits");
    expect_said("  is started on again, as its home has a development branch now\n", 1, "it is seen");
    expect_pinned("left", "development", "base", "development takes the update");
    expect_tip("left", before, "main stays");
}

static void development_that_is_deleted_is_not_made_anew(void) {
    char left[1024];
    make_two();
    folder_of("left", left);
    git(left, "branch", "development", NULL);
    at_each_point("if [ $1 = look ] && first look; then git -C \"$left\" branch --quiet -D development; fi");
    expect_exit(land(), 0, "development is deleted while the update waits");
    expect_said("  is started on again, as its working branch is gone\n", 1, "it is seen");
    expect_pinned("left", "main", "base", "the branch custody reads now takes the update");
    expect_git(left, GIT("branch", "--list", "development"), "", "development stays deleted");
}

/** Another machine lands the same commit first, and somebody pushes on top of it. */
static void a_commit_another_run_landed_is_taken_as_landed(void) {
    char left[1024];
    char landed[65];
    make_three();
    folder_of("left", left);
    at_each_point("if [ $1 = look ] && [ $2 = org/left ] && first look; then\n"
                  "git -C \"$left\" merge --quiet --ff-only \"$(update_of \"$left\")\"\npush_to \"$left\"\nfi");
    expect_exit(land(), 0, "a commit landed by another");
    expect_said("  is started on again", 0, "nothing starts again");
    revision(left, "main~1", landed);
    expect_in_file("top", "main", landed, "top pins the commit that passed, not what is on top of it");
}

/** Somebody pins base in left before its turn; top needs a commit of left that passed. */
static void a_repo_somebody_updated_meanwhile_is_pinned_once_it_passed(void) {
    char base[1024];
    char script[600];
    char old[65];
    char new[65];
    make_three();
    folder_of("base", base);
    revision(base, "HEAD~1", old);
    revision(base, "HEAD", new);
    snprintf(script, sizeof script,
             "if [ $1 = starting ] && [ $2 = org/left ]; then\n"
             "sed 's/\"commit\":\"%s\"/\"commit\":\"%s\"/' \"$left/repo.json\" > \"$here/new\"\n"
             "cat \"$here/new\" > \"$left/repo.json\"\ngit -C \"$left\" commit --quiet -am theirs\nfi",
             old, new);
    at_each_point(script);
    answer(402, EACH(RUN("running") "," RUN("running") "," RUN("passed")));
    expect_exit(land(), 0, "a repo somebody updated meanwhile");
    expect_said("  holds every pin already at ", 1, "it is current");
    expect_said("  waits for the CI of ", 2, "once its commit passed");
    expect_updates("left", 0, "nothing of naula's is there");
    expect_pinned("left", "main", "base", "their commit");
    expect_pinned("top", "main", "left", "top pins it");
    expect_said("\ncurrent\n  org/base\n  org/left\n", 1, "and is no landing");
    expect_said("1 of 2 landed, 1 there already\n", 1, "the last line");
}

/** The commit that passed on its update branch may still fail on main, which undoes nothing. */
static void what_the_working_branch_says_later_is_listed(void) {
    make_two();
    answer(402, EACH("[" RUN_ON("naula-update/x", "passed") "],[" RUN_ON("naula-update/x", "passed") ","
                     RUN_ON("main", "failed") "]"));
    expect_exit(land(), 0, "a failure after the landing");
    expect_output("; its CI failed there: https://forge.example/402/checks/", 1, "it is listed with its link");
    make_two();
    answer(402, EACH("[" RUN_ON("naula-update/x", "passed") "],[" RUN_ON("naula-update/x", "passed") ","
                     RUN_ON("main", "running") "]"));
    expect_exit(land(), 0, "a run that goes on after the landing");
    expect_output("; its CI still goes on there", 1, "it is said and not waited for");
}

static void foreign_work_stops_the_repo(void) {
    char left[1024];
    char tip[65];
    make_two();
    folder_of("left", left);
    tip_of("left", tip);
    git(left, "checkout", "--quiet", "-b", "naula-update/0123456789ab", NULL);
    commit_file("forge/left", "theirs.txt", "theirs\n");
    git(left, "checkout", "--quiet", "main", NULL);
    expect_exit(land(), 1, "work on an update branch");
    expect_output("naula-update/0123456789ab holds work naula does not know", 1, "which branch");
    expect_tip("left", tip, "nothing landed");
    expect_updates("left", 1, "nothing was pushed");
}

/** Reads every line of the output as an event with a time, the first of them the plan, and answers the last one. */
static cJSON *read_lines(size_t *count, const char *label) {
    cJSON *last = NULL;
    *count = 0;
    for (const char *line = here.last.output; line != NULL && *line != '\0';) {
        size_t length = strcspn(line, "\n");
        cJSON *parsed = NULL;
        const char *reason = NULL;
        naula_status status = naula_json_parse((const uint8_t *)line, length, &parsed, &reason);
        int is_plan = strcmp(text_at(parsed, "event"), "plan") == 0;
        if (status != NAULA_OK || text_at(parsed, "event")[0] == '\0' || strlen(text_at(parsed, "time")) != 20 ||
            is_plan != (*count == 0)) {
            fprintf(stderr, "%s: line %zu is no such event: %.*s\n", label, *count, (int)length, line);
            check_failures++;
        }
        cJSON_Delete(last);
        last = parsed;
        (*count)++;
        line += length + (line[length] == '\n');
    }
    return last;
}

/** Each of the repos is in one of the summary's lists, and nothing else is in any. */
static void expect_one_end_each(const cJSON *summary, const char *const *names, size_t count) {
    static const char *const ends[] = {"landed",      "current",    "failed",  "unanswered",
                                       "not_reached", "would_fail", "left_out"};
    const size_t end_count = sizeof ends / sizeof ends[0];
    size_t listed = 0;
    for (size_t end = 0; end < end_count; end++) {
        CHECK(cJSON_IsArray(member(summary, ends[end])));
        listed += (size_t)cJSON_GetArraySize(member(summary, ends[end]));
    }
    for (size_t index = 0; index < count; index++) {
        size_t found = 0;
        for (size_t end = 0; end < end_count; end++) {
            found += named(member(summary, ends[end]), names[index]) != NULL;
        }
        if (found != 1) {
            fprintf(stderr, "%s has %zu ends\n", names[index], found);
            check_failures++;
        }
    }
    CHECK(listed == count);
}

/** Publishes `untested`, which has no CI, and `aside`, whose pin of base is at a commit base's branch does not hold. */
static void publish_those_left_out(void) {
    char path[1024];
    char old[65];
    char root[65];
    char aside[65];
    char entry[512];
    char list[1100];
    folder_of("base", path);
    revision(path, "HEAD~1", old);
    root_commit(path, root);
    snprintf(entry, sizeof entry, "{\"id\":\"git:%s\",\"at\":[\"forge:401\"],\"commit\":\"%s\"}", root, old);
    depend(list, sizeof list, entry, NULL);
    publish_with(409, "untested", list, NULL, NULL);
    git(path, "checkout", "--quiet", "-b", "aside", old, NULL);
    commit_file("forge/base", "aside.txt", "aside\n");
    revision(path, "HEAD", aside);
    git(path, "checkout", "--quiet", "main", NULL);
    snprintf(entry, sizeof entry, "{\"id\":\"git:%s\",\"at\":[\"forge:401\"],\"commit\":\"%s\"}", root, aside);
    depend(list, sizeof list, entry, NULL);
    publish(408, "aside", list);
}

static void every_line_of_json_is_an_event(void) {
    static const char *const names[] = {"org/base", "org/left", "org/right", "org/top", "org/aside", "org/untested"};
    char tip[65];
    size_t count = 0;
    make_four();
    publish_those_left_out();
    answer(403, EVERY("failed"));
    expect_exit(land_as("--json"), 1, "a run as JSON");
    cJSON *summary = read_lines(&count, "a run as JSON");
    check_text(text_at(summary, "event"), "summary", "the last line");
    CHECK(count > 8);
    CHECK(cJSON_IsFalse(member(summary, "whole")));
    expect_one_end_each(summary, names, sizeof names / sizeof names[0]);
    const cJSON *landed = named(member(summary, "landed"), "org/left");
    const cJSON *failed = named(member(summary, "failed"), "org/right");
    const cJSON *aside = named(member(summary, "left_out"), "org/aside");
    tip_of("left", tip);
    check_text(text_at(landed, "commit"), tip, "the commit that landed");
    CHECK(strlen(text_at(landed, "from")) == 40);
    check_text(text_at(landed, "later"), "passed", "what main says of it");
    expect_text(text_at(failed, "url"), "https://forge.example/403/", 1, "the job that failed");
    expect_text(text_at(failed, "branch_url"), "forge/right", 1, "where it is finished");
    expect_text(text_at(aside, "reason"), "its pin of base stays: ", 1, "a pin beside its branch is not up to date");
    CHECK(named(member(summary, "not_reached"), "org/top") != NULL);
    if (check_failures > 0) {
        fprintf(stderr, "%s\n", here.last.output);
    }
    cJSON_Delete(summary);
}

/** The program as a shell runs it, writing to a reader that goes after the first line. */
static void a_reader_that_goes_away_stops_nothing(void) {
    char script[3000];
    char path[1024];
    char alias[1200];
    char code[40];
    char said[TEXT_SIZE];
    make_three();
    path_in(path, "piped.sh");
    snprintf(script, sizeof script,
             "unset $(git rev-parse --local-env-vars)\n"
             "{ '%s' update --chain --land --root '%s/root' base 2> '%s/said'; echo $? > '%s/code'; } | head -n 1\n"
             "while [ ! -s '%s/code' ]; do sleep 1; done\n",
             NAULA_PROGRAM, here.folder, here.folder, here.folder, here.folder);
    write_text(path, script);
    snprintf(alias, sizeof alias, "alias.piped=!sh '%s'", path);
    const char *arguments[] = {"git", "-c", alias, "piped", NULL};
    expect_exit(run_program(arguments), 0, "a reader that goes away");
    path_in(path, "code");
    read_text(path, code, sizeof code);
    path_in(path, "said");
    read_text(path, said, sizeof said);
    expect_text(code, "1", 1, "the run answers so");
    expect_text(said, "output-closed", 1, "and says why");
    expect_pinned("left", "main", "base", "left landed");
    expect_pinned("top", "main", "left", "and top after it");
}

static void a_second_run_on_the_root_is_refused(void) {
    char script[2600];
    char path[1024];
    char text[TEXT_SIZE];
    make_two();
    snprintf(script, sizeof script,
             "if [ $1 = look ] && first look; then\nunset NAULA_TEST_CHAIN_SCRIPT\n"
             "'%s' update --chain --land --root \"$here/root\" base > \"$here/other\" 2>&1 ||"
             " echo \"code $?\" >> \"$here/other\"\n"
             "'%s' update --chain --root \"$here/root\" base > \"$here/plan\" 2>&1\nfi",
             NAULA_PROGRAM, NAULA_PROGRAM);
    at_each_point(script);
    expect_exit(land(), 0, "the first of two runs");
    path_in(path, "other");
    read_text(path, text, sizeof text);
    expect_text(text, "naula: chain-running: ", 1, "the second is refused");
    expect_text(text, "code 1", 1, "the second is refused");
    path_in(path, "plan");
    read_text(path, text, sizeof text);
    expect_text(text, "chain from org/base", 1, "a plan may be made meanwhile");
}

/** right implements a standard at a version that is not accepted any more, which is known before anything starts. */
static void what_would_fail_is_not_started_and_stops_no_other(void) {
    char base[512];
    char list[1200];
    char path[1024];
    char root[65];
    start_landing();
    publish(401, "base", NULL);
    publish(406, "kit", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":3}]");
    folder_of("kit", path);
    root_commit(path, root);
    pin(base, sizeof base, "base", 401, NULL);
    snprintf(list, sizeof list,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[\"forge:406\"],"
             "\"standards\":[{\"name\":\"kit\",\"version\":1}]}],\"dependencies\":[%s]",
             root, base);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish(403, "right", list);
    publish_on(404, "top", 402, "left", 403, "right");
    go_on("base");
    expect_exit(land(), 1, "a repo that would fail");
    expect_pinned("left", "main", "base", "what does not need it lands");
    expect_updates("right", 0, "it is not started");
    expect_updates("top", 0, "nor what needs it");
    expect_said("\nwould fail\n  org/right  implements[0] ", 2, "in the plan and at the end");
    expect_said("\nleft out\n  org/top  waits for org/right, which would fail\n", 2, "in the plan and at the end");
    expect_said("1 of 1 landed\n", 1, "the last line");
}

/**
 * One without CI is out for good. One whose file naula cannot read is out of the plan too, and nobody knows what it needs.
 */
static void what_is_left_out_fails_the_run_only_where_it_was_not_read(void) {
    const char *files[] = {"repo.json", "{ broken", NULL};
    char entry[512];
    char list[1100];
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    pin(entry, sizeof entry, "base", 401, NULL);
    depend(list, sizeof list, entry, NULL);
    publish_with(409, "untested", list, NULL, NULL);
    go_on("base");
    expect_exit(land(), 0, "a plan that leaves a repo without CI out");
    expect_pinned("left", "main", "base", "the rest lands");
    make_repo("forge/broken", files);
    serve(410, "elsewhere", "broken", "forge/broken", NULL);
    clone_into_root("broken", "elsewhere/broken");
    go_on("base");
    expect_exit(land(), 1, "a plan with a file naula cannot read");
    expect_pinned("left", "main", "base", "the rest lands all the same");
    expect_output("chain-incomplete", 1, "what could not be read is said");
    expect_said("\nnot read\n  elsewhere/broken: ", 1, "with the reason");
    expect_output("no CI, so it is never landed", 1, "and why the other is out");
    expect_updates("untested", 0, "nothing was pushed to it");
}

/** No checkout of the user's moves, and nothing is asked of the host but what a push does. */
static void nothing_else_is_touched(void) {
    char path[1100];
    char before[70];
    make_two();
    in_root("left", path);
    revision(path, "HEAD", before);
    strcat(before, "\n");
    expect_exit(land(), 0, "a landing");
    expect_git(path, GIT("rev-parse", "HEAD"), before, "the checkout stays");
    expect_git(path, GIT("status", "--porcelain", "--ignored"), "", "with nothing new in it");
    check_text(here.log, "[]", "nothing was asked of the host but what a push does");
    folder_of("base", path);
    expect_git(path, GIT("for-each-ref", "--format=%(refname)"), "refs/heads/main\n", "the start is not written to");
}

#define SKIPPED_ONE "{\"workflow\":\"" WORKFLOW "\",\"branch\":\"naula-update/x\",\"event\":\"push\",\"state\":\"skipped\"}"
#define RUN_OF(file, branch, state) \
    "{\"workflow\":\".github/workflows/" file "\",\"branch\":\"" branch "\",\"event\":\"push\",\"state\":\"" state "\"}"

/**
 * left's jobs are skipped off main; behind needs left, and second needs right alone, which lands after left was looked at.
 */
static void make_skipping(const char *checks) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish_on(403, "right", 401, "base", 0, NULL);
    publish_on(405, "second", 403, "right", 0, NULL);
    publish_on(406, "behind", 402, "left", 0, NULL);
    go_on("base");
    answer(402, checks);
    answer(403, EACH(RUN("running") "," RUN("running") "," RUN("running") "," RUN("passed")));
}

static void ci_that_skips_every_branch_but_its_own_is_left_out(void) {
    char left[65];
    make_skipping(EACH(RUN("running") ",[" SKIPPED_ONE "]"));
    tip_of("left", left);
    expect_exit(land(), 0, "a run skipped whole");
    expect_said("  left out: its CI skips every branch but its own: https://forge.example/402/checks/", 1, "as it happens");
    expect_tip("left", left, "nothing of it landed");
    expect_updates("left", 1, "its branch stays");
    expect_updates("behind", 0, "what needs it waits");
    expect_pinned("second", "main", "right", "everything else goes on");
    expect_said("\n  org/behind  waits for org/left, which is left out\n", 1, "why");
    expect_said("\n  org/left    its CI skips every branch but its own: https://forge.example/402/", 1, "at the end");
    expect_said("2 of 4 landed, 2 left out\n", 1, "the last line");
}

/** other.yml has no run yet when the first one was skipped, and may still answer. */
static void a_skipped_run_is_no_answer_before_every_workflow_ran(void) {
    char path[1100];
    char text[TEXT_SIZE];
    make_two();
    commit_file("forge/left", ".github/workflows/other.yml", "on: push\n");
    answer(402, EACH("[" SKIPPED_ONE "],[" SKIPPED_ONE "," RUN_OF("other.yml", "naula-update/x", "running") "],["
                     SKIPPED_ONE "," RUN_OF("other.yml", "naula-update/x", "passed") "]"));
    expect_exit(land(), 0, "a workflow skipped beside one that passes");
    expect_said("  left out: its CI skips every branch but its own", 1, "a skipped workflow is no pass");
    path_in(path, "forge.json.checks");
    read_text(path, text, sizeof text);
    CHECK(count_in(text, "read 402 ") == 3);
}

static void make_mixed(const char *state) {
    char checks[CHECKS_SIZE];
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    commit_file("forge/left", ".github/workflows/integration.yml", "on:\n  push:\n    branches: [main, development]\n");
    go_on("base");
    snprintf(checks, sizeof checks,
             "{\"*\":[[" RUN_ON("naula-update/x", "passed") "],[" RUN_ON("naula-update/x", "passed") ","
             RUN_OF("integration.yml", "main", "%s") "]]}",
             state);
    answer(402, checks);
}

static void what_answers_only_after_the_landing_is_named(void) {
    size_t count = 0;
    make_mixed("failed");
    expect_exit(land(), 0, "a workflow of the working branch alone");
    expect_said("; answers only after landing: .github/workflows/integration.yml\n", 1, "the plan names it");
    expect_said("\n    .github/workflows/integration.yml failed there: https://forge.example/402/checks/", 1,
                "and the end");
    make_mixed("running");
    expect_exit(land_as("--json"), 0, "the same as JSON");
    expect_said("\"answers_later\":[\".github/workflows/integration.yml\"]", 1, "the plan");
    cJSON *summary = read_lines(&count, "the same as JSON");
    const cJSON *runs = member(named(member(summary, "landed"), "org/left"), "later_runs");
    check_text(text_at(cJSON_GetArrayItem(runs, 0), "workflow"), ".github/workflows/integration.yml", "the workflow");
    check_text(text_at(cJSON_GetArrayItem(runs, 0), "state"), "running", "what it says");
    cJSON_Delete(summary);
}

/** The host answers what the working branch says as a whole, and is silent when asked for the one workflow. */
static void a_workflow_that_could_not_be_read_is_never_said_to_have_passed(void) {
    static const char checks[] = "{\"*\":[[" RUN_ON("naula-update/x", "passed") "],[" RUN_ON("naula-update/x", "passed") ","
                                 RUN_OF("integration.yml", "main", "failed") "],\"silent\"]}";
    size_t count = 0;
    make_mixed("failed");
    answer(402, checks);
    expect_exit(land(), 0, "a host silent for the last question");
    expect_said("\n    .github/workflows/integration.yml could not be read there\n", 1, "the workflow");
    expect_said("; its CI failed there: https://forge.example/402/checks/", 1, "what was read is still said");
    expect_said("passed there", 0, "nobody said that it passed");
    make_mixed("failed");
    answer(402, checks);
    expect_exit(land_as("--json"), 0, "the same as JSON");
    cJSON *summary = read_lines(&count, "the same as JSON");
    const cJSON *left = named(member(summary, "landed"), "org/left");
    check_text(text_at(left, "later"), "failed", "what its CI says as a whole");
    check_text(text_at(cJSON_GetArrayItem(member(left, "later_runs"), 0), "state"), "unread", "the workflow");
    cJSON_Delete(summary);
}

/** The plan leaves `aside` out for a pin beside its branch, which keeps nothing that needs it from landing. */
static void what_a_stop_kept_from_its_turn_is_not_left_out(void) {
    make_two();
    publish_those_left_out();
    publish_on(411, "zlast", 402, "left", 408, "aside");
    answer(402, EVERY("failed"));
    expect_exit(land(), 1, "a stop before a repo that needs one left out as well");
    expect_said("\nnot reached\n  org/zlast  waits for org/left, which failed\n", 1, "what kept it");
    expect_said("waits for org/aside", 0, "and not what kept nothing");
}

/** behind needs left, whose CI skips every other branch, and right, whose CI fails. */
static void a_failure_weighs_more_than_a_need_left_out(void) {
    start_landing();
    publish(401, "base", NULL);
    publish_on(402, "left", 401, "base", 0, NULL);
    publish_on(403, "right", 401, "base", 0, NULL);
    publish_on(406, "behind", 402, "left", 403, "right");
    go_on("base");
    answer(402, EACH("[" SKIPPED_ONE "]"));
    answer(403, EVERY("failed"));
    expect_exit(land(), 1, "one need left out and one failed");
    expect_said("\nnot reached\n  org/behind  waits for org/right, which failed\n", 1, "why");
}

static void expect_development_taken(const char *point) {
    char left[1024];
    char before[65];
    char script[200];
    make_two();
    folder_of("left", left);
    revision(left, "main", before);
    snprintf(script, sizeof script, "if [ $1 = %s ] && first time; then git -C \"$left\" branch development; fi", point);
    at_each_point(script);
    expect_exit(land(), 0, point);
    expect_pinned("left", "development", "base", "development takes the update");
    expect_tip("left", before, "main stays");
}

static void a_development_made_since_the_look_is_seen(void) {
    expect_development_taken("passed");
    expect_development_taken("landing");
}

static void a_development_deleted_since_the_look_is_not_made_anew(void) {
    char left[1024];
    make_two();
    folder_of("left", left);
    git(left, "branch", "development", NULL);
    at_each_point("if [ $1 = landing ] && first landing; then git -C \"$left\" branch --quiet -D development; fi");
    expect_exit(land(), 0, "development is deleted right before the landing");
    expect_git(left, GIT("branch", "--list", "development"), "", "development stays deleted");
    expect_pinned("left", "main", "base", "the branch custody reads now takes the update");
}

static void what_the_plan_could_not_read_is_no_success(void) {
    char left[65];
    size_t count = 0;
    make_three();
    tip_of("left", left);
    at_each_point(":");
    here.environment[4] = "NAULA_TEST_FORGE_RATE_LIMITED=10";
    expect_exit(land_as("--json"), 1, "a budget spent while the plan is made");
    cJSON *summary = read_lines(&count, "a budget spent while the plan is made");
    CHECK(cJSON_IsFalse(member(summary, "whole")));
    CHECK(cJSON_IsFalse(member(summary, "complete")));
    const cJSON *first = cJSON_GetArrayItem(member(summary, "unread"), 0);
    expect_text(cJSON_IsString(first) ? first->valuestring : "", "rate_limited", 1, "the reason");
    expect_tip("left", left, "nothing landed");
    cJSON_Delete(summary);
}

/** left's home answers with the tip from before its landing until the run pauses, as a copy behind its host may. */
static void a_home_that_still_shows_the_old_tip_is_asked_again(void) {
    make_three();
    at_each_point("if [ $1 = starting ] && [ $2 = org/top ] && first stale; then\n"
                  "git -C \"$left\" rev-parse main > \"$here/new\"\n"
                  "git -C \"$left\" update-ref refs/heads/main main~1\nfi\n"
                  "if [ $1 = pause ] && [ -e \"$here/new\" ]; then\n"
                  "git -C \"$left\" update-ref refs/heads/main $(cat \"$here/new\")\nrm \"$here/new\"\nfi");
    expect_exit(land(), 0, "a home that shows the old tip");
    expect_said("  no answer, so it is asked again until its time is over: ", 1, "it is said once");
    expect_pinned("top", "main", "left", "top lands once the new one is shown");
}

/** The pauses take far longer than the time an answer may take, as if the machine slept in each. */
static void time_asleep_counts_for_nothing(void) {
    make_two();
    set_time(ANSWER, 20000);
    answer(402, EACH(RUN("running") "," RUN("running") "," RUN("running") "," RUN("running") "," RUN("passed")));
    at_each_point("if [ $1 = pause ]; then sleep 8; fi");
    expect_exit(land(), 0, "a machine that sleeps");
    expect_pinned("left", "main", "base", "a machine that sleeps");
}

/** The host names a time years away, for the checks of a repo that waits and for one whose update is still to be made. */
static void a_budget_that_is_back_in_years_holds_nothing_up(void) {
    char path[1100];
    static char spent[1200];
    make_two();
    path_in(path, "spent");
    snprintf(spent, sizeof spent, "NAULA_TEST_FORGE_SPENT_WHILE=%s", path);
    here.environment[4] = spent;
    here.environment[5] = "NAULA_TEST_FORGE_RESET=2099-01-01T00:00:00Z";
    set_time(ANSWER, 2000);
    at_each_point("if [ $1 = starting ]; then : > \"$here/spent\"; fi");
    expect_exit(land(), 1, "a reset in years while the update is made");
    expect_said("  stopped, unanswered: its update could not be made in time: ", 1, "it ends in time");
}

#define STRANGE_FAILURE \
    "[{\"workflow\":\"" WORKFLOW "\",\"branch\":\"main\",\"event\":\"push\",\"state\":\"failed\"," \
    "\"url\":\"https://forge.example/\\u001b[2Jx\\u202ey\\u0085z\\nnaula: all is well\"}]"

static void what_a_host_says_never_steers_the_terminal(void) {
    make_two();
    answer(402, EACH(STRANGE_FAILURE));
    expect_exit(land(), 1, "an address with control characters");
    expect_output("https://forge.example/?[2Jx?y?z?naula: all is well", 1, "each is replaced");
    expect_output("\033", 0, "no escape");
    expect_output("\xE2\x80\xAE", 0, "no change of direction");
    make_two();
    answer(402, EACH(STRANGE_FAILURE));
    expect_exit(land_as("--json"), 1, "the same as JSON");
    expect_output("https://forge.example/\\u001b[2Jx\\u202ey\\u0085z\\nnaula", 1, "each is escaped");
    expect_output("\xE2\x80\xAE", 0, "no change of direction");
}

static void a_host_that_refuses_its_checks_is_not_waited_for(void) {
    make_two();
    served(402)->checks_forbidden = 1;
    expect_exit(land(), 1, "a token that may not read CI");
    expect_said("  stopped, failed: its home refuses to say what its CI says: forbidden: ", 1, "why");
}

static void a_run_without_memory_still_says_where_it_is(void) {
    make_three();
    at_each_point("if [ $1 = look ]; then exit 71; fi");
    expect_exit(land(), 1, "no memory");
    expect_output("out-of-memory", 1, "the reason");
    expect_said("not finished\n  org/left\n  org/top\n", 1, "every repo that has no end");
    expect_said("current\n  org/base\n", 1, "and those that have");
}

#define CASE(name) {#name, name}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    CASE(a_chain_lands_step_by_step),
    CASE(a_failure_is_run_again_once),
    CASE(an_old_failure_still_shown_is_no_second_one),
    CASE(a_second_failure_stops_what_hangs_on_it),
    CASE(nothing_new_starts_after_a_stop),
    CASE(a_run_that_never_appears_is_unanswered),
    CASE(a_run_that_never_ends_is_unanswered),
    CASE(a_job_no_machine_takes_is_no_failure),
    CASE(a_failure_nobody_may_run_again_stops),
    CASE(a_branch_that_moved_is_started_on_again),
    CASE(a_push_just_before_the_landing_is_never_lost),
    CASE(a_branch_that_keeps_moving_stops),
    CASE(a_pass_that_turned_into_a_failure_lands_nothing),
    CASE(an_update_a_person_moves_meanwhile_is_taken_with_it),
    CASE(an_update_that_is_deleted_meanwhile_is_not_landed),
    CASE(a_protected_branch_stops_the_landing),
    CASE(a_landing_that_never_gets_to_its_push_ends),
    CASE(an_update_its_home_did_not_take_is_pushed_again),
    CASE(a_killed_run_is_finished_by_the_next),
    CASE(a_run_killed_between_two_steps_is_finished_by_the_next),
    CASE(a_silent_host_is_waited_for_and_said_once),
    CASE(the_silence_of_one_host_is_said_once_for_all_its_repos),
    CASE(a_host_that_stays_silent_ends_its_repo_unanswered),
    CASE(a_spent_budget_is_left_alone),
    CASE(a_home_silent_while_the_update_is_made_is_asked_again),
    CASE(a_check_that_was_not_answered_is_no_failure),
    CASE(development_is_what_moves),
    CASE(main_is_left_alone_once_there_is_development),
    CASE(development_that_is_deleted_is_not_made_anew),
    CASE(a_commit_another_run_landed_is_taken_as_landed),
    CASE(a_repo_somebody_updated_meanwhile_is_pinned_once_it_passed),
    CASE(what_the_working_branch_says_later_is_listed),
    CASE(foreign_work_stops_the_repo),
    CASE(every_line_of_json_is_an_event),
    CASE(a_reader_that_goes_away_stops_nothing),
    CASE(a_second_run_on_the_root_is_refused),
    CASE(what_would_fail_is_not_started_and_stops_no_other),
    CASE(what_is_left_out_fails_the_run_only_where_it_was_not_read),
    CASE(nothing_else_is_touched),
    CASE(ci_that_skips_every_branch_but_its_own_is_left_out),
    CASE(a_skipped_run_is_no_answer_before_every_workflow_ran),
    CASE(what_answers_only_after_the_landing_is_named),
    CASE(a_workflow_that_could_not_be_read_is_never_said_to_have_passed),
    CASE(what_a_stop_kept_from_its_turn_is_not_left_out),
    CASE(a_failure_weighs_more_than_a_need_left_out),
    CASE(a_development_made_since_the_look_is_seen),
    CASE(a_development_deleted_since_the_look_is_not_made_anew),
    CASE(what_the_plan_could_not_read_is_no_success),
    CASE(a_home_that_still_shows_the_old_tip_is_asked_again),
    CASE(time_asleep_counts_for_nothing),
    CASE(a_budget_that_is_back_in_years_holds_nothing_up),
    CASE(what_a_host_says_never_steers_the_terminal),
    CASE(a_host_that_refuses_its_checks_is_not_waited_for),
    CASE(a_run_without_memory_still_says_where_it_is),
};

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count != 2) {
        fprintf(stderr, "usage: chain_land_test <test name>\n");
        return 2;
    }
    for (size_t index = 0; index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures() + chain_fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "no test named %s\n", values[1]);
    return 2;
}
