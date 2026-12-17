#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"
#include "naula/memory.h"

#define ANY_PUSH "on: push\n"
#define DEVELOPMENT_ALONE "on:\n  push:\n    branches: [main, development]\n"
#define SOME_PATHS "on:\n  push:\n    paths: ['src/**']\n"
#define WORKFLOW ".github/workflows/test.yml"
#define RUN(state) "[{\"workflow\":\"" WORKFLOW "\",\"branch\":\"main\",\"event\":\"push\",\"state\":\"" state "\"}]"
#define EVERY(state) "{\"*\":[" RUN(state) "]}"

static cJSON *planned;

/** The forge's own repos lie in the case folder `forge`, beside the root of checkouts. */
static void folder_of(const char *name, char *path) {
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    path_in(path, relative);
}

static void tip_of(const char *name, char tip[65]) {
    char path[1024];
    folder_of(name, path);
    revision(path, "HEAD", tip);
}

static void clone_into_root(const char *name, const char *folder) {
    char relative[256];
    char url[1100];
    char path[1100];
    char below[300];
    snprintf(relative, sizeof relative, "forge/%s", name);
    snprintf(below, sizeof below, "root/%s", folder);
    forge_url(relative, url);
    path_in(path, below);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

/** Serves `name` of the account `org` at `number`, with `extra` members in its file, and clones it to `root/org/name`. */
static void publish_with(unsigned number, const char *name, const char *extra, const char *workflow, const char *checks) {
    char file[TEXT_SIZE];
    char relative[256];
    char folder[256];
    app_file(file, name, "org", extra);
    const char *files[] = {"repo.json", file, workflow == NULL ? NULL : WORKFLOW, workflow, NULL};
    snprintf(relative, sizeof relative, "forge/%s", name);
    make_repo(relative, files);
    serve(number, "org", name, relative, NULL);
    snprintf(served(number)->checks, CHECKS_SIZE, "%s", checks == NULL ? "" : checks);
    snprintf(folder, sizeof folder, "org/%s", name);
    clone_into_root(name, folder);
}

static void publish(unsigned number, const char *name, const char *extra) {
    publish_with(number, name, extra, ANY_PUSH, EVERY("passed"));
}

/** A fork of `name` on the forge, one commit ahead of it. */
static void fork_repo(unsigned number, const char *name, const char *fork, unsigned parent) {
    char path[1024];
    char url[1100];
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    forge_url(relative, url);
    folder_of(fork, path);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    snprintf(relative, sizeof relative, "forge/%s", fork);
    commit_file(relative, "mine.txt", "mine\n");
    serve(number, "stranger", name, relative, NULL);
    served(number)->fork_parent = parent;
}

/** One entry of a `dependencies` list: `name`, served at `number`, at its newest commit now. */
static void pin(char *out, size_t size, const char *name, unsigned number, const char *more) {
    char path[1024];
    char root[65];
    char tip[65];
    folder_of(name, path);
    root_commit(path, root);
    tip_of(name, tip);
    snprintf(out, size, "{\"id\":\"git:%s\",\"at\":[\"forge:%u\"],\"commit\":\"%s\"%s}", root, number, tip,
             more == NULL ? "" : more);
}

static void depend(char *out, size_t size, const char *first, const char *second) {
    snprintf(out, size, ",\"dependencies\":[%s%s%s]", first, second == NULL ? "" : ",", second == NULL ? "" : second);
}

static void advance(const char *name) {
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    commit_file(relative, "more.txt", "more\n");
}

/** `base`; `left` and `right` on it; `top` on both; and `apart` on none. base then gets a newer commit. */
static void make_diamond(void) {
    char base[512];
    char left[512];
    char right[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    publish(403, "right", list);
    pin(left, sizeof left, "left", 402, NULL);
    pin(right, sizeof right, "right", 403, NULL);
    depend(list, sizeof list, left, right);
    publish(404, "top", list);
    publish(405, "apart", NULL);
    advance("base");
}

/** Drops the carriage returns a text stream adds on Windows, so whole lines compare on every system. */
static void drop_returns(char *text) {
    char *kept = text;
    for (; text != NULL && *text != '\0'; text++) {
        if (*text != '\r') {
            *kept++ = *text;
        }
    }
    if (kept != NULL) {
        *kept = '\0';
    }
}

static int plan(const char *first, const char *second, const char *third) {
    char root[1024];
    path_in(root, "root");
    int code = naula("update", "--chain", "--root", root, first, second, third, NULL);
    drop_returns(here.last.output);
    return code;
}

/** The plan as JSON, good until the next call. */
static const cJSON *json_plan(const char *first, int expected, const char *label) {
    const char *reason = NULL;
    cJSON_Delete(planned);
    planned = NULL;
    expect_exit(plan("--json", first, NULL), expected, label);
    if (here.last.output == NULL || naula_json_parse((const uint8_t *)here.last.output, strlen(here.last.output), &planned,
                                                     &reason) != NAULA_OK) {
        fprintf(stderr, "%s: the plan is no JSON: %s\n", label, here.last.output == NULL ? "" : here.last.output);
        check_failures++;
    }
    return planned;
}

static const cJSON *member(const cJSON *object, const char *name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

static const char *text_at(const cJSON *object, const char *name) {
    const cJSON *found = member(object, name);
    return cJSON_IsString(found) ? found->valuestring : "";
}

/** The entry of `list` whose `name` is `name`, NULL for none. */
static const cJSON *named(const cJSON *list, const char *name) {
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, list) {
        if (strcmp(text_at(entry, "name"), name) == 0) {
            return entry;
        }
    }
    return NULL;
}

static const cJSON *step_at(const cJSON *whole, int step) {
    return cJSON_GetArrayItem(member(whole, "steps"), step - 1);
}

static void expect_step(const cJSON *whole, const char *name, int step) {
    int found = 0;
    for (int index = 1; index <= cJSON_GetArraySize(member(whole, "steps")); index++) {
        found = named(step_at(whole, index), name) != NULL ? index : found;
    }
    if (found != step) {
        fprintf(stderr, "%s is in step %d, expected %d:\n%s\n", name, found, step, here.last.output);
        check_failures++;
    }
}

static void expect_entry(const cJSON *whole, const char *list, const char *name, const char *key, const char *wanted) {
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, member(whole, list)) {
        if (strcmp(text_at(entry, "name"), name) == 0 && strstr(text_at(entry, key), wanted) != NULL) {
            return;
        }
    }
    fprintf(stderr, "%s holds no %s whose %s says \"%s\":\n%s\n", list, name, key, wanted, here.last.output);
    check_failures++;
}

static void expect_count(const cJSON *whole, const char *list, int count) {
    if (cJSON_GetArraySize(member(whole, list)) != count || !cJSON_IsArray(member(whole, list))) {
        fprintf(stderr, "%s does not hold %d:\n%s\n", list, count, here.last.output);
        check_failures++;
    }
}

static void the_plan_follows_the_dependencies(void) {
    char base[1024];
    char before[65];
    char after[65];
    char line[200];
    make_diamond();
    folder_of("base", base);
    revision(base, "HEAD~1", before);
    tip_of("base", after);
    expect_exit(plan("base", NULL, NULL), 0, "a plan");
    expect_output("chain from org/base, 3 repos in 2 steps; 1 already current\n", 1, "the heading");
    snprintf(line, sizeof line, "  1  org/left   base %.7s to %.7s\n     org/right  base %.7s to %.7s\n", before, after,
             before, after);
    expect_output(line, 1, "the first step, whose commit is known");
    expect_output("  2  org/top    left, right\n", 1, "the second, whose commits are not known yet");
    expect_output("run it with --land\n", 1, "what comes next");
    expect_output("apart", 0, "a repo the chain does not reach");
    expect_output("left out", 0, "no heading without an entry");
    expect_output("not moved", 0, "no heading without an entry");
    expect_output("would fail", 0, "no heading without an entry");
}

static void the_plan_as_json_holds_the_same(void) {
    char tip[65];
    make_diamond();
    tip_of("base", tip);
    const cJSON *whole = json_plan("base", 0, "a plan as JSON");
    expect_step(whole, "org/left", 1);
    expect_step(whole, "org/right", 1);
    expect_step(whole, "org/top", 2);
    expect_step(whole, "org/base", 0);
    const cJSON *left = named(step_at(whole, 1), "org/left");
    const cJSON *top = named(step_at(whole, 2), "org/top");
    check_text(text_at(left, "home"), "forge:402", "the home");
    CHECK(strncmp(text_at(left, "id"), "git:", 4) == 0);
    const cJSON *known = named(member(left, "moves"), "org/base");
    check_text(text_at(known, "to"), tip, "a known commit in full");
    CHECK(strlen(text_at(known, "from")) == 40);
    CHECK(cJSON_IsNull(member(named(member(top, "moves"), "org/left"), "to")));
    CHECK(cJSON_GetArraySize(member(top, "moves")) == 2);
    expect_count(whole, "left_out", 0);
    expect_count(whole, "not_moved", 0);
    expect_count(whole, "would_fail", 0);
    CHECK(cJSON_GetNumberValue(member(whole, "current")) == 1.0);
    CHECK(cJSON_IsTrue(member(whole, "complete")));
}

static void expect_git(const char *path, const char *const *arguments, const char *wanted, const char *label) {
    const char *environment[] = {"GIT_OPTIONAL_LOCKS=0", NULL};
    naula_run_result result;
    if (run_in(path, arguments, environment, &result)) {
        check_text(result.output, wanted, label);
        naula_run_result_release(&result);
    }
}

static void expect_untouched(const char *name, const char tip[65]) {
    char path[1100];
    char below[300];
    char now[65];
    snprintf(below, sizeof below, "root/org/%s", name);
    path_in(path, below);
    revision(path, "HEAD", now);
    check_text(now, tip, "the checkout stays at its commit");
    const char *changed[] = {"git", "status", "--porcelain", "--ignored", NULL};
    expect_git(path, changed, "", "the checkout holds nothing new");
    const char *refs[] = {"git", "for-each-ref", "--format=%(refname)", NULL};
    expect_git(path, refs, "refs/heads/main\nrefs/remotes/origin/HEAD\nrefs/remotes/origin/main\n", "no ref is new");
}

static void the_plan_changes_nothing(void) {
    static const char *const names[] = {"left", "right", "top", "apart"};
    char tips[4][65];
    char after[65];
    make_diamond();
    for (size_t index = 0; index < 4; index++) {
        tip_of(names[index], tips[index]);
    }
    expect_exit(plan(NULL, NULL, NULL), 0, "a plan of the whole root");
    expect_output("run it with --land", 1, "there is something it could have changed");
    check_text(here.log, "[]", "no write reached the forge");
    for (size_t index = 0; index < 4; index++) {
        char path[1024];
        tip_of(names[index], after);
        check_text(after, tips[index], "the forge's repo stays");
        folder_of(names[index], path);
        const char *refs[] = {"git", "for-each-ref", "--format=%(refname)", NULL};
        expect_git(path, refs, "refs/heads/main\n", "no branch was pushed");
        expect_untouched(names[index], tips[index]);
    }
}

/** With no repo named every repo starts the chain, the one that depends on nothing included. */
static void without_a_repo_named_all_are_planned(void) {
    make_diamond();
    expect_exit(plan(NULL, NULL, NULL), 0, "a plan of the whole root");
    expect_output("chain of every repo, 3 repos in 2 steps; 2 already current\n", 1, "the heading");
    const cJSON *whole = json_plan(NULL, 0, "the same as JSON");
    expect_step(whole, "org/left", 1);
    expect_step(whole, "org/top", 2);
}

static void expect_base_named_by(const char *word) {
    expect_exit(plan(word, NULL, NULL), 0, word);
    expect_output("chain from org/base, 3 repos in 2 steps", 1, word);
}

static void a_repo_is_named_by_its_name(void) {
    make_diamond();
    expect_base_named_by("base");
    expect_base_named_by("Org/Base");
}

static void a_repo_is_named_by_its_folder_or_id(void) {
    char base[1024];
    char root[65];
    char id[80];
    char path[1100];
    make_diamond();
    folder_of("base", base);
    root_commit(base, root);
    snprintf(id, sizeof id, "git:%s", root);
    path_in(path, "root/org/base");
    expect_base_named_by(id);
    expect_base_named_by(path);
}

static void two_repos_start_one_chain(void) {
    make_diamond();
    expect_exit(plan("left", "right", NULL), 0, "two repos");
    expect_output("chain from org/left and org/right, nothing to move; 3 already current", 1, "two repos");
    expect_exit(plan("nobody", NULL, NULL), 1, "a name no repo has");
    expect_output("repo-unknown", 1, "a name no repo has");
}

static void a_name_two_repos_share_is_ambiguous(void) {
    make_diamond();
    clone_into_root("left", "other/base");
    expect_exit(plan("base", NULL, NULL), 1, "a name two repos share");
    expect_output("repo-ambiguous", 1, "the code");
    expect_output("org/base", 1, "the first it could be");
    expect_output("org/left", 1, "the second it could be");
    expect_exit(plan("org/base", NULL, NULL), 0, "the longer name");
}

static void words_that_make_no_plan(void) {
    char root[1024];
    make_diamond();
    path_in(root, "root");
    expect_exit(naula("update", "--land", NULL), 2, "--land alone");
    expect_exit(naula("update", "--json", NULL), 2, "--json alone");
    expect_exit(naula("update", "--root", root, NULL), 2, "--root alone");
    expect_exit(naula("update", "--chain", "--repo", root, NULL), 2, "--repo with --chain");
    expect_exit(plan("--land", "base", NULL), 1, "--land");
    expect_output("not-built", 1, "--land says what it is");
    check_text(here.log, "[]", "no write reached the forge");
}

/** The fork's folder is found first, and one clone more of the same repo stands elsewhere. */
static void clones_and_forks_of_one_repo_are_one(void) {
    make_diamond();
    fork_repo(499, "left", "left-fork", 402);
    clone_into_root("left-fork", "aaa/left");
    clone_into_root("left", "zzz/left");
    const cJSON *whole = json_plan("base", 0, "a fork and two clones");
    CHECK(cJSON_GetArraySize(step_at(whole, 1)) == 2);
    check_text(text_at(named(step_at(whole, 1), "org/left"), "home"), "forge:402", "the home custody admits");
    expect_count(whole, "left_out", 0);
    expect_exit(plan("left", NULL, NULL), 0, "one name for all of them");
}

/** Where the files leave their homes to their org, only the remotes say where each checkout is from. */
static void a_fork_of_a_repo_that_states_no_home_is_no_entry_of_its_own(void) {
    const char *files[] = {"repo.json", "{\"format\":3,\"name\":\"bare\",\"importName\":\"bare\"}\n", NULL};
    start_case();
    make_repo("forge/bare", files);
    serve(410, "org", "bare", "forge/bare", NULL);
    fork_repo(498, "bare", "bare-fork", 410);
    clone_into_root("bare-fork", "aaa/bare");
    clone_into_root("bare", "org/bare");
    const cJSON *whole = json_plan(NULL, 0, "a fork of a repo that states no home");
    expect_count(whole, "left_out", 0);
    CHECK(cJSON_GetNumberValue(member(whole, "current")) == 1.0);
    expect_exit(plan("bare", NULL, NULL), 0, "one name for both");
    expect_output("chain from org/bare, nothing to move", 1, "the home custody admits");
}

/** The fork is a second remote of the one checkout, as a person working on a pull request has it. */
static void a_fork_beside_the_origin_is_passed_over(void) {
    const char *files[] = {"repo.json", "{\"format\":3,\"name\":\"bare\",\"importName\":\"bare\"}\n", NULL};
    char path[1100];
    char url[1100];
    start_case();
    make_repo("forge/bare", files);
    serve(410, "org", "bare", "forge/bare", NULL);
    fork_repo(498, "bare", "bare-fork", 410);
    clone_into_root("bare", "org/bare");
    path_in(path, "root/org/bare");
    forge_url("forge/bare-fork", url);
    git(path, "remote", "add", "mine", url, NULL);
    expect_exit(plan("bare", NULL, NULL), 0, "a fork beside the origin");
    expect_output("chain from org/bare, nothing to move", 1, "the home custody admits");
}

/** Nothing says which of two repos that are no fork of each other is the real one, so neither is guessed. */
static void two_repos_of_one_id_are_never_chosen_from(void) {
    const char *files[] = {"repo.json", "{\"format\":3,\"name\":\"bare\",\"importName\":\"bare\"}\n", NULL};
    start_case();
    make_repo("forge/bare", files);
    serve(410, "org", "bare", "forge/bare", NULL);
    fork_repo(498, "bare", "copy", 0);
    clone_into_root("bare", "org/bare");
    clone_into_root("copy", "stranger/bare");
    const cJSON *whole = json_plan(NULL, 1, "two repos of one id");
    expect_count(whole, "left_out", 1);
    const char *reason = text_at(cJSON_GetArrayItem(member(whole, "left_out"), 0), "reason");
    CHECK(strstr(reason, "org/bare and stranger/bare") != NULL);
}

static void a_copied_entry_is_left_with_the_command_that_folds_it(void) {
    char base[512];
    char left[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    pin(left, sizeof left, "left", 402, ",\"path\":\"siblings/left\"");
    pin(base, sizeof base, "base", 401, ",\"path\":\"siblings/left/siblings/base\"");
    depend(list, sizeof list, left, base);
    publish(403, "copier", list);
    advance("base");
    expect_exit(plan("base", NULL, NULL), 0, "a copied entry");
    expect_output("not moved\n  base  copied at siblings/left/siblings/base in org/copier; "
                  "naula update left there folds it\n", 1, "the copy and its command");
    const cJSON *whole = json_plan("base", 0, "a copied entry as JSON");
    expect_step(whole, "org/copier", 2);
    CHECK(cJSON_GetArraySize(member(named(step_at(whole, 2), "org/copier"), "moves")) == 1);
    expect_entry(whole, "not_moved", "org/base", "reason", "naula update left there folds it");
}

static void a_pin_its_task_holds_is_left_out(void) {
    char base[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, ",\"pinned\":\"S-157\"");
    depend(list, sizeof list, base, NULL);
    publish(402, "held", list);
    expect_exit(plan("base", NULL, NULL), 0, "a pin that is current");
    expect_output("S-157", 0, "a pin the chain would not move needs no word");
    advance("base");
    expect_exit(plan("base", NULL, NULL), 0, "a pin held by its task");
    expect_output("chain from org/base, nothing to move; 1 already current\n", 1, "nothing moves");
    expect_output("left out\n  org/held  base, pinned by S-157\n", 1, "the task");
    expect_output("run it with --land", 0, "nothing is there to land");
}

static void a_repo_whose_ci_cannot_answer_is_left_out(void) {
    static const char *const workflows[] = {NULL, DEVELOPMENT_ALONE, SOME_PATHS, "on: [push\n"};
    static const char *const reasons[] = {"no CI, so it is never landed",
                                          "its CI runs for named branches or other events alone, so it is never landed",
                                          "its CI runs for some paths alone, so it is never landed",
                                          "naula cannot read what starts its CI, so it is never landed"};
    for (size_t index = 0; index < sizeof workflows / sizeof workflows[0]; index++) {
        char base[512];
        char middle[512];
        char list[1100];
        naula_run_result_release(&here.last);
        start_case();
        publish_with(401, "base", NULL, DEVELOPMENT_ALONE, EVERY("passed"));
        pin(base, sizeof base, "base", 401, NULL);
        depend(list, sizeof list, base, NULL);
        publish_with(402, "middle", list, workflows[index], EVERY("passed"));
        publish(404, "beside", list);
        pin(middle, sizeof middle, "middle", 402, NULL);
        depend(list, sizeof list, middle, NULL);
        publish(403, "last", list);
        advance("base");
        const cJSON *whole = json_plan("base", 0, reasons[index]);
        expect_entry(whole, "left_out", "org/middle", "reason", reasons[index]);
        expect_entry(whole, "left_out", "org/last", "reason", "waits for org/middle, which is left out");
        expect_count(whole, "left_out", 2);
        expect_step(whole, "org/beside", 1);
        expect_step(whole, "org/middle", 0);
        expect_step(whole, "org/last", 0);
        CHECK(cJSON_IsTrue(member(whole, "complete")));
    }
}

static void a_host_that_says_nothing_of_ci_lands_nothing(void) {
    make_diamond();
    here.environment[0] = "NAULA_TEST_FORGE_WITHOUT_CHECKS=1";
    const cJSON *whole = json_plan("base", 0, "a host without checks");
    here.environment[0] = NULL;
    expect_count(whole, "steps", 0);
    expect_entry(whole, "left_out", "org/left", "reason", "its host says nothing of CI, so it is never landed");
}

static void a_silent_home_is_left_out_and_stops_no_plan(void) {
    make_diamond();
    served(402)->timed_out = 1;
    const cJSON *whole = json_plan("base", 1, "a home that is silent");
    expect_count(whole, "left_out", 2);
    expect_step(whole, "org/right", 1);
    CHECK(cJSON_IsFalse(member(whole, "complete")));
    expect_exit(plan("base", NULL, NULL), 1, "the same as text");
    expect_output("chain-incomplete", 1, "the exit is explained");
}

static void a_rewritten_history_names_what_accepts_it(void) {
    char path[1024];
    char tip[65];
    char option[160];
    make_diamond();
    advance("right");
    expect_exit(plan("base", NULL, NULL), 0, "a run that remembers the tips");
    folder_of("right", path);
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_file("forge/right", "other.txt", "other\n");
    tip_of("right", tip);
    snprintf(option, sizeof option, "--accept-rewrite %s", tip);
    const cJSON *whole = json_plan("base", 1, "a rewritten history");
    expect_count(whole, "left_out", 2);
    expect_entry(whole, "left_out", "org/right", "reason", option);
    expect_entry(whole, "left_out", "org/top", "reason", "waits for org/right, which is left out");
    expect_step(whole, "org/left", 1);
    expect_exit(plan("base", "--accept-rewrite", tip), 0, "the rewrite accepted");
    expect_output("org/right", 1, "the repo is back");
    expect_output("left out", 0, "nothing is left out");
}

static void a_dependency_outside_the_chain_is_listed_where_it_is_behind(void) {
    const char *files[] = {"code.c", "int a;\n", NULL};
    char base[512];
    char outside[512];
    char list[1100];
    start_case();
    make_repo("forge/outside", files);
    serve(430, "strangers", "outside", "forge/outside", NULL);
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    pin(outside, sizeof outside, "outside", 430, ",\"path\":\"siblings/outside\"");
    depend(list, sizeof list, base, outside);
    publish(402, "left", list);
    publish(403, "right", list);
    expect_exit(plan("base", NULL, NULL), 0, "a dependency that is current");
    expect_output("outside", 0, "one that is current needs no word");
    advance("base");
    advance("outside");
    expect_exit(plan("base", NULL, NULL), 0, "a dependency outside the chain");
    expect_output("not moved\n  outside  1 commit behind in 2 repos; naula update outside moves it\n", 1, "what moves it");
    const cJSON *whole = json_plan("base", 0, "the same as JSON");
    const cJSON *entry = cJSON_GetArrayItem(member(whole, "not_moved"), 0);
    check_text(text_at(entry, "name"), "strangers/outside", "its name");
    CHECK(cJSON_GetNumberValue(member(entry, "behind")) == 1.0);
    CHECK(cJSON_GetArraySize(member(entry, "repos")) == 2);
    served(430)->gone = 1;
    whole = json_plan("base", 1, "a dependency whose home is gone");
    expect_step(whole, "org/left", 1);
    expect_count(whole, "not_moved", 1);
    CHECK(cJSON_IsFalse(member(whole, "complete")));
}

static void a_dependency_named_by_url_is_listed(void) {
    char base[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base,
           "{\"url\":\"https://host.invalid/a.git\",\"commit\":\"1111111111111111111111111111111111111111\","
           "\"path\":\"siblings/a\"}");
    publish(402, "left", list);
    advance("base");
    expect_exit(plan("base", NULL, NULL), 1, "a dependency named by url, whose standard nobody can tell");
    expect_output("https://host.invalid/a.git  named by url, so naula cannot tell whether it is behind; ", 1,
                  "why it is left");
    expect_output("; in org/left\n", 1, "where it is");
    const char *line = strstr(here.last.output, "https://host.invalid/a.git  ");
    CHECK(line != NULL && strstr(line + 1, "https://host.invalid/a.git  ") == NULL);
}

static void answer_for(unsigned number, const char *commit, const char *state) {
    char *checks = served(number)->checks;
    size_t length = strlen(checks);
    length -= length > 0;
    snprintf(checks + length, CHECKS_SIZE - length,
             "%s\"%s\":[[{\"workflow\":\"" WORKFLOW "\",\"branch\":\"main\",\"event\":\"push\",\"state\":\"%s\"}]]}",
             length == 0 ? "{" : ",", commit, state);
}

/** base's tip is red and the commit before it green, so one pin moves to that and a pin already there stays. */
static void a_start_gives_its_newest_commit_that_passed(void) {
    char base[512];
    char list[1100];
    char passed[65];
    char failed[65];
    start_case();
    publish_with(401, "base", NULL, ANY_PUSH, NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "old", list);
    commit_file("forge/base", "a.txt", "a");
    tip_of("base", passed);
    answer_for(401, passed, "passed");
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(403, "new", list);
    commit_file("forge/base", "b.txt", "b");
    tip_of("base", failed);
    answer_for(401, failed, "failed");
    const cJSON *whole = json_plan("base", 0, "a red tip");
    const cJSON *old = named(step_at(whole, 1), "org/old");
    check_text(text_at(named(member(old, "moves"), "org/base"), "to"), passed, "the newest that passed");
    expect_step(whole, "org/new", 0);
    expect_entry(whole, "not_moved", "org/base", "reason", "no newer commit passed CI (failed https://forge.example/401/");
    served(401)->checks_forbidden = 1;
    whole = json_plan("base", 1, "checks no one may read");
    expect_step(whole, "org/old", 0);
    expect_entry(whole, "left_out", "org/old", "reason", "passed CI could not be read");
    CHECK(cJSON_IsFalse(member(whole, "complete")));
}

/** base lost its CI: its tip is taken for a pin that had none either, and never for one whose commit CI had judged. */
static void a_start_that_lost_its_ci_is_taken_only_for_a_pin_without_one(void) {
    char base[512];
    char list[1100];
    char judged[65];
    char path[1024];
    start_case();
    publish_with(401, "base", NULL, NULL, NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "early", list);
    commit_file("forge/base", WORKFLOW, ANY_PUSH);
    tip_of("base", judged);
    answer_for(401, judged, "passed");
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(403, "late", list);
    folder_of("base", path);
    git(path, "rm", "--quiet", WORKFLOW, NULL);
    git(path, "commit", "--quiet", "-m", "drop the CI", NULL);
    const cJSON *whole = json_plan("base", 0, "a start that lost its CI");
    const cJSON *early = named(step_at(whole, 1), "org/early");
    char tip[65];
    tip_of("base", tip);
    check_text(text_at(named(member(early, "moves"), "org/base"), "to"), tip, "the tip, for a pin that had no CI");
    expect_step(whole, "org/late", 0);
    expect_entry(whole, "not_moved", "org/base", "reason", "no newer commit passed CI");
}

/** A start that has a pin to move itself lands first, so what depends on it waits for a commit not made yet. */
static void a_start_that_moves_itself_has_no_commit_yet(void) {
    make_diamond();
    advance("left");
    const cJSON *whole = json_plan(NULL, 0, "every repo");
    const cJSON *top = named(step_at(whole, 2), "org/top");
    CHECK(top != NULL);
    CHECK(cJSON_IsNull(member(named(member(top, "moves"), "org/left"), "to")));
}

static void a_pin_the_branch_does_not_hold_stays(void) {
    char base[512];
    char list[1100];
    char path[1024];
    start_case();
    publish(401, "base", NULL);
    folder_of("base", path);
    git(path, "checkout", "--quiet", "-b", "aside", NULL);
    commit_file("forge/base", "aside.txt", "aside");
    pin(base, sizeof base, "base", 401, NULL);
    git(path, "checkout", "--quiet", "main", NULL);
    advance("base");
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    const cJSON *whole = json_plan("base", 0, "a pin beside the branch");
    expect_step(whole, "org/left", 0);
    expect_entry(whole, "not_moved", "org/base", "reason", "its development branch does not hold the commit pinned now");
}

static void a_cycle_is_refused_and_named(void) {
    char pins[512];
    char list[1100];
    char file[TEXT_SIZE];
    start_case();
    publish(401, "one", NULL);
    pin(pins, sizeof pins, "one", 401, NULL);
    depend(list, sizeof list, pins, NULL);
    publish(402, "two", list);
    pin(pins, sizeof pins, "two", 402, NULL);
    depend(list, sizeof list, pins, NULL);
    app_file(file, "one", "org", list);
    commit_file("forge/one", "repo.json", file);
    expect_exit(plan("one", NULL, NULL), 1, "a cycle");
    expect_output("dependency-cycle", 1, "the code");
    expect_output("org/one", 1, "the first of it");
    expect_output("org/two", 1, "the second of it");
}

/** left implements a kit at 1 whose version is 3, and its pin to base is behind a standard base owns: only that moves. */
static void what_check_would_refuse_is_listed(void) {
    char base[512];
    char kit[512];
    char list[2400];
    char path[1024];
    char root[65];
    char file[TEXT_SIZE];
    start_case();
    publish(401, "base", NULL);
    publish(406, "kit", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]");
    folder_of("kit", path);
    root_commit(path, root);
    snprintf(kit, sizeof kit,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[\"forge:406\"],"
             "\"standards\":[{\"name\":\"kit\",\"version\":1}]}]",
             root);
    pin(base, sizeof base, "base", 401, NULL);
    snprintf(list, sizeof list, "%s,\"dependencies\":[%s]", kit, base);
    publish(402, "left", list);
    app_file(file, "base", "org", ",\"standards\":[{\"name\":\"base\",\"version\":1,\"oldest\":1}]");
    commit_file("forge/base", "repo.json", file);
    expect_exit(plan("base", NULL, NULL), 0, "a repo behind a standard");
    expect_output("would fail\n  org/left  implements[0] implements version 1 of org/kit kit, and", 1, "what fails");
    expect_output("dependencies[0]", 0, "a pin the chain moves is no finding");
    const cJSON *whole = json_plan("base", 0, "the same as JSON");
    expect_count(whole, "would_fail", 1);
    expect_entry(whole, "would_fail", "org/left", "code", "standard-behind");
    expect_entry(whole, "would_fail", "org/left", "fix", "pinned");
    expect_step(whole, "org/left", 0);
}

/** Only a checkout with a repo.json and a remote counts, and one in the archive is folded away. */
static void what_is_no_repo_of_the_root_is_passed_over(void) {
    const char *loose[] = {"repo.json", "{\"format\":3,\"name\":\"loose\",\"importName\":\"loose\"}\n", NULL};
    const char *plain[] = {"a.txt", "a\n", NULL};
    make_diamond();
    make_repo("root/loose", loose);
    make_repo("root/plain", plain);
    publish(407, "old", NULL);
    char old[1100];
    path_in(old, "root/org/old");
    remove_folder(old);
    clone_into_root("old", "org/archive/old");
    const cJSON *whole = json_plan(NULL, 0, "folders that are no repos of the chain");
    expect_count(whole, "left_out", 0);
    CHECK(cJSON_GetNumberValue(member(whole, "current")) == 2.0);
    expect_exit(plan("loose", NULL, NULL), 1, "a repo without a remote");
    expect_output("repo-unknown", 1, "a repo without a remote");
}

/** The checkout is of an old commit; what counts is the file at the home. */
static void files_are_read_from_the_home(void) {
    char base[512];
    char list[1100];
    char file[TEXT_SIZE];
    start_case();
    publish(401, "base", NULL);
    publish(402, "left", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    app_file(file, "left", "org", list);
    commit_file("forge/left", "repo.json", file);
    advance("base");
    expect_step(json_plan("base", 0, "a dependency only the home's file states"), "org/left", 1);
}

static void in_root(const char *name, char *path) {
    char below[300];
    snprintf(below, sizeof below, "root/org/%s", name);
    path_in(path, below);
}

/** `last` on `middle` on `base`, which is one commit ahead. */
static void make_line(void) {
    char pinned[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(pinned, sizeof pinned, "base", 401, NULL);
    depend(list, sizeof list, pinned, NULL);
    publish(402, "middle", list);
    pin(pinned, sizeof pinned, "middle", 402, NULL);
    depend(list, sizeof list, pinned, NULL);
    publish(403, "last", list);
    advance("base");
}

static void expect_complete(const cJSON *whole, int wanted) {
    if (cJSON_IsTrue(member(whole, "complete")) != wanted) {
        fprintf(stderr, "the plan is %scomplete:\n%s\n", wanted ? "in" : "", here.last.output);
        check_failures++;
    }
}

/** What an unread left means for the diamond: right goes on alone, and top, which needs left, waits. */
static void expect_top_waits_for_left(const char *start, const char *label) {
    const cJSON *whole = json_plan(start, 1, label);
    expect_complete(whole, 0);
    expect_step(whole, "org/right", 1);
    expect_step(whole, "org/top", 0);
    expect_count(whole, "left_out", 2);
    expect_entry(whole, "left_out", "org/left", "reason", "");
    expect_entry(whole, "left_out", "org/top", "reason", "waits for org/left, which is left out");
}

static void what_needs_a_silent_repo_waits(void) {
    make_diamond();
    served(402)->timed_out = 1;
    expect_top_waits_for_left("base", "a silent repo, from base");
    expect_top_waits_for_left(NULL, "a silent repo, every repo");
}

static void what_reaches_the_start_through_a_silent_repo_waits(void) {
    make_line();
    served(402)->timed_out = 1;
    const cJSON *whole = json_plan("base", 1, "a silent repo on the only way");
    expect_count(whole, "steps", 0);
    expect_entry(whole, "left_out", "org/last", "reason", "waits for org/middle, which is left out");
}

static void what_needs_a_repo_with_a_file_naula_cannot_read_waits(void) {
    static const char *const files[] = {"{ broken", "{\"format\":1,\"importName\":\"left\"}\n"};
    for (size_t index = 0; index < sizeof files / sizeof files[0]; index++) {
        naula_run_result_release(&here.last);
        make_diamond();
        commit_file("forge/left", "repo.json", files[index]);
        expect_top_waits_for_left("base", files[index]);
        expect_entry(planned, "left_out", "org/left", "reason", "repo-file");
    }
}

/** Its home says for certain that it holds no repo.json, so it is a dependency like any outside the root. */
static void a_repo_without_a_repo_json_holds_nothing_back(void) {
    char left[1024];
    make_diamond();
    folder_of("left", left);
    git(left, "rm", "--quiet", "repo.json", NULL);
    git(left, "commit", "--quiet", "-m", "leave naula", NULL);
    const cJSON *whole = json_plan("base", 0, "a repo that left naula");
    expect_step(whole, "org/right", 1);
    expect_step(whole, "org/top", 2);
    expect_count(whole, "left_out", 0);
    expect_entry(whole, "not_moved", "org/left", "reason", "1 commit behind in 1 repo");
    expect_complete(whole, 1);
}

static void expect_the_whole_diamond(const char *label) {
    const cJSON *whole = json_plan("base", 0, label);
    expect_step(whole, "org/left", 1);
    expect_step(whole, "org/right", 1);
    expect_step(whole, "org/top", 2);
    expect_count(whole, "left_out", 0);
}

/** What is checked out in a folder says nothing of the repo, be it another branch or a history of its own. */
static void the_branch_checked_out_decides_nothing(void) {
    char left[1100];
    make_diamond();
    in_root("left", left);
    git(left, "checkout", "--quiet", "-b", "bare", NULL);
    git(left, "rm", "--quiet", "repo.json", NULL);
    git(left, "commit", "--quiet", "-m", "no file", NULL);
    expect_the_whole_diamond("a branch without repo.json");
    git(left, "checkout", "--quiet", "--orphan", "pages", NULL);
    git(left, "commit", "--quiet", "--allow-empty", "-m", "pages", NULL);
    expect_the_whole_diamond("an orphan branch without repo.json");
    in_root("right", left);
    git(left, "checkout", "--quiet", "--orphan", "pages", NULL);
    git(left, "commit", "--quiet", "-m", "pages", NULL);
    expect_the_whole_diamond("an orphan branch that kept repo.json");
}

/** A silent home is still known by the id of what was fetched from it, whatever is checked out. */
static void a_silent_repo_on_an_orphan_branch_holds_back_what_needs_it(void) {
    char left[1100];
    make_diamond();
    in_root("left", left);
    git(left, "checkout", "--quiet", "--orphan", "pages", NULL);
    git(left, "commit", "--quiet", "-m", "pages", NULL);
    served(402)->timed_out = 1;
    expect_top_waits_for_left("base", "a silent repo on an orphan branch");
}

/** top pins base, and left at a commit beside its branch; left moves and top does not wait for it. */
static void a_pin_beside_the_branch_stays_where_its_repo_moves(void) {
    char base[512];
    char left[512];
    char list[1100];
    char path[1024];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    folder_of("left", path);
    git(path, "checkout", "--quiet", "-b", "aside", NULL);
    commit_file("forge/left", "aside.txt", "aside");
    pin(left, sizeof left, "left", 402, NULL);
    git(path, "checkout", "--quiet", "main", NULL);
    depend(list, sizeof list, left, NULL);
    publish(403, "only", list);
    depend(list, sizeof list, left, base);
    publish(404, "top", list);
    advance("base");
    const cJSON *whole = json_plan("base", 0, "a pin beside the branch of a repo that moves");
    expect_step(whole, "org/left", 1);
    expect_step(whole, "org/only", 0);
    expect_step(whole, "org/top", 1);
    CHECK(cJSON_GetArraySize(member(named(step_at(whole, 1), "org/top"), "moves")) == 1);
    expect_entry(whole, "not_moved", "org/left", "reason", "its development branch does not hold the commit pinned now");
    expect_entry(whole, "not_moved", "org/left", "reason", "org/only, org/top");
}

/** `name` at two homes, `number` and `mirror`, the second left one commit behind by the file `later`. */
static void publish_mirrored(unsigned number, unsigned mirror, const char *name, const char *later) {
    char file[TEXT_SIZE];
    char url[1100];
    char path[1024];
    char folder[256];
    char copy[256];
    homes_file(file, name, "org", "mirror", NULL);
    const char *files[] = {"repo.json", file, WORKFLOW, ANY_PUSH, NULL};
    snprintf(folder, sizeof folder, "forge/%s", name);
    snprintf(copy, sizeof copy, "forge/%s-mirror", name);
    make_repo(folder, files);
    forge_url(folder, url);
    path_in(path, copy);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    serve(number, "org", name, folder, NULL);
    serve(mirror, "mirror", name, copy, NULL);
    snprintf(served(number)->checks, CHECKS_SIZE, "%s", EVERY("passed"));
    snprintf(served(mirror)->checks, CHECKS_SIZE, "%s", EVERY("passed"));
    if (later != NULL) {
        homes_file(file, name, "org", "mirror", later);
        commit_file(folder, "repo.json", file);
    } else {
        commit_file(folder, "later.txt", "later\n");
    }
}

/** The home that is ahead is silent and the cache is cold, so the mirror's older file is all that can be read. */
static void a_repo_with_a_silent_home_is_unread(void) {
    char base[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish_mirrored(402, 452, "left", list);
    clone_into_root("left", "org/left");
    clone_into_root("left-mirror", "mirror/left");
    advance("base");
    served(402)->timed_out = 1;
    const cJSON *whole = json_plan("base", 1, "a home that may be ahead is silent");
    expect_count(whole, "left_out", 1);
    CHECK(strstr(text_at(cJSON_GetArrayItem(member(whole, "left_out"), 0), "reason"), "timed_out") != NULL);
    expect_complete(whole, 0);
}

/** One entry pinning `name` at its newest commit, found at both of its homes. */
static void pin_mirrored(char *out, size_t size, const char *name, unsigned number, unsigned mirror) {
    char one[512];
    char at[40];
    char both[60];
    pin(one, sizeof one, name, number, NULL);
    snprintf(at, sizeof at, "[\"forge:%u\"]", number);
    snprintf(both, sizeof both, "[\"forge:%u\",\"forge:%u\"]", number, mirror);
    char *found = strstr(one, at);
    CHECK(found != NULL);
    if (found != NULL) {
        snprintf(out, size, "%.*s%s%s", (int)(found - one), one, both, found + strlen(at));
    }
}

static void a_dependency_outside_with_a_silent_home_is_said(void) {
    char base[512];
    char lib[512];
    char list[1100];
    char path[1024];
    char old[65];
    start_case();
    publish(401, "base", NULL);
    publish_mirrored(406, 456, "lib", NULL);
    folder_of("lib", path);
    revision(path, "HEAD~1", old);
    pin(base, sizeof base, "base", 401, NULL);
    pin_mirrored(lib, sizeof lib, "lib", 406, 456);
    memcpy(strstr(lib, "\"commit\":\"") + 10, old, 40);
    depend(list, sizeof list, base, lib);
    publish(402, "left", list);
    advance("base");
    served(406)->timed_out = 1;
    const cJSON *whole = json_plan("base", 1, "a dependency outside the root with a silent home");
    expect_step(whole, "org/left", 1);
    expect_entry(whole, "not_moved", "mirror/lib", "reason", "may be further ahead");
    expect_complete(whole, 0);
}

/** base's red tip raised its standard past what its newest green commit states, so the move cures nothing. */
static void a_move_that_cures_no_standard_would_fail(void) {
    char base[512];
    char left[512];
    char list[1100];
    char file[TEXT_SIZE];
    char commit[65];
    start_case();
    publish_with(401, "base", ",\"standards\":[{\"name\":\"base\",\"version\":1,\"oldest\":1}]", ANY_PUSH, NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    pin(left, sizeof left, "left", 402, NULL);
    depend(list, sizeof list, left, NULL);
    publish(403, "top", list);
    commit_file("forge/base", "a.txt", "a");
    tip_of("base", commit);
    answer_for(401, commit, "passed");
    app_file(file, "base", "org", ",\"standards\":[{\"name\":\"base\",\"version\":2,\"oldest\":2}]");
    commit_file("forge/base", "repo.json", file);
    tip_of("base", commit);
    answer_for(401, commit, "failed");
    const cJSON *whole = json_plan("base", 0, "a move that cures nothing");
    expect_entry(whole, "would_fail", "org/left", "code", "standard-unsupported");
    expect_step(whole, "org/left", 0);
    expect_entry(whole, "left_out", "org/top", "reason", "waits for org/left, which would fail");
}

static void a_repo_that_names_the_start_by_url_alone_is_listed(void) {
    char other[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    publish(404, "other", NULL);
    pin(other, sizeof other, "other", 404, NULL);
    depend(list, sizeof list, other,
           "{\"url\":\"https://forge.example/org/base.git\",\"commit\":\"1111111111111111111111111111111111111111\","
           "\"path\":\"siblings/base\"}");
    publish(402, "left", list);
    advance("base");
    const cJSON *whole = json_plan("base", 0, "a repo that names the start by url");
    expect_entry(whole, "not_moved", "https://forge.example/org/base.git", "reason", "named by url");
    expect_entry(whole, "not_moved", "https://forge.example/org/base.git", "reason", "org/left");
}

static void two_entries_of_one_repo_are_told_apart(void) {
    char first[512];
    char second[512];
    char list[1100];
    char from[65];
    char to[65];
    char line[200];
    start_case();
    publish(401, "base", NULL);
    tip_of("base", from);
    pin(first, sizeof first, "base", 401, ",\"path\":\"siblings/a\"");
    pin(second, sizeof second, "base", 401, ",\"path\":\"siblings/b\"");
    depend(list, sizeof list, first, second);
    publish(402, "left", list);
    advance("base");
    tip_of("base", to);
    expect_exit(plan("base", NULL, NULL), 0, "one repo at two paths");
    snprintf(line, sizeof line, "  1  org/left  base %.7s to %.7s\n", from, to);
    expect_output(line, 1, "the same move is said once");
    const cJSON *moves = member(named(step_at(json_plan("base", 0, "the same as JSON"), 1), "org/left"), "moves");
    CHECK(cJSON_GetArraySize(moves) == 2);
    check_text(text_at(cJSON_GetArrayItem(moves, 0), "path"), "siblings/a", "the first entry's path");
    check_text(text_at(cJSON_GetArrayItem(moves, 1), "path"), "siblings/b", "the second entry's path");
}

/** left out means one thing: the repo is not touched. A repo that lands and keeps one pin stands under held. */
static void a_held_pin_of_a_repo_that_lands_is_held(void) {
    char first[512];
    char second[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(first, sizeof first, "base", 401, ",\"path\":\"siblings/a\"");
    advance("base");
    pin(second, sizeof second, "base", 401, ",\"path\":\"siblings/b\",\"pinned\":\"S-1\"");
    depend(list, sizeof list, first, second);
    publish(402, "left", list);
    commit_file("forge/base", "z.txt", "z");
    expect_exit(plan("base", NULL, NULL), 0, "a held pin beside a free one");
    expect_output("held\n  org/left  base, pinned by S-1\n", 1, "the heading of its own");
    expect_output("left out", 0, "the repo lands");
    const cJSON *whole = json_plan("base", 0, "the same as JSON");
    expect_step(whole, "org/left", 1);
    expect_count(whole, "left_out", 0);
    expect_entry(whole, "held", "org/left", "reason", "base, pinned by S-1");
}

/** lib's mirror lags, so no one knows that the standard read there is its current one; `check` only warns of it. */
static void a_standard_nobody_can_vouch_for_makes_the_plan_incomplete(void) {
    char base[512];
    char lib[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    publish_mirrored(406, 456, "lib", ",\"standards\":[{\"name\":\"lib\",\"version\":1,\"oldest\":1}]");
    pin(base, sizeof base, "base", 401, NULL);
    pin_mirrored(lib, sizeof lib, "lib", 406, 456);
    depend(list, sizeof list, base, lib);
    publish(402, "left", list);
    advance("base");
    const cJSON *whole = json_plan("base", 1, "a standard nobody can vouch for");
    expect_complete(whole, 0);
    expect_step(whole, "org/left", 1);
    expect_entry(whole, "not_moved", "org/lib", "reason", "not every home of the standard was heard");
}

/**
 * lib lives at two homes, and at the first a commit on top names the other alone, which never got it. From that commit,
 * which away pins, custody finds nobody who serves the true tip; from the one before, which stays pins, the other does.
 * The cache cannot keep what custody found here, as it would answer in place of either pin.
 */
static void an_outside_dependency_is_resolved_from_each_pin(void) {
    char base[512];
    char lib[512];
    char list[1100];
    char file[TEXT_SIZE];
    char path[1024];
    char url[1100];
    char old[65];
    start_case();
    path_in(path, "cache/identities");
    write_text(path, "no folder\n");
    publish(401, "base", NULL);
    homes_file(file, "lib", "org", "other", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("forge/lib", files);
    forge_url("forge/lib", url);
    folder_of("lib-other", path);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    serve(406, "org", "lib", "forge/lib", NULL);
    serve(407, "other", "lib", "forge/lib-other", NULL);
    tip_of("lib", old);
    app_file(file, "lib", "other", NULL);
    commit_file("forge/lib", "repo.json", file);
    pin(base, sizeof base, "base", 401, NULL);
    pin(lib, sizeof lib, "lib", 406, ",\"path\":\"siblings/lib\"");
    depend(list, sizeof list, base, lib);
    publish(402, "away", list);
    memcpy(strstr(lib, "\"commit\":\"") + 10, old, 40);
    depend(list, sizeof list, base, lib);
    publish(403, "stays", list);
    advance("base");
    const cJSON *whole = json_plan("base", 1, "two pins of one outside dependency");
    expect_count(whole, "not_moved", 1);
    expect_entry(whole, "not_moved", "lib", "reason", "in org/away");
    CHECK(cJSON_GetArraySize(member(cJSON_GetArrayItem(member(whole, "not_moved"), 0), "repos")) == 1);
}

/** A repo of somebody else's that naula never met holds no repo.json, at home or here: no word of it is needed. */
static void a_clone_of_a_repo_without_a_file_is_passed_over(void) {
    const char *files[] = {"code.c", "int a;\n", NULL};
    make_diamond();
    make_repo("forge/foreign", files);
    serve(430, "strangers", "foreign", "forge/foreign", NULL);
    clone_into_root("foreign", "strangers/foreign");
    char reads[1100];
    char counted[1200];
    char said[TEXT_SIZE];
    path_in(reads, "reads.txt");
    snprintf(counted, sizeof counted, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = counted;
    expect_the_whole_diamond("a clone of a repo without a file");
    here.environment[0] = NULL;
    read_text(reads, said, sizeof said);
    expect_text(said, " 430\n", 0, "a clone that shows it holds none costs no request");
    advance("foreign");
    served(430)->timed_out = 1;
    const cJSON *whole = json_plan("base", 1, "the same, silent");
    expect_count(whole, "left_out", 1);
    expect_step(whole, "org/top", 2);
}

/** The clone was made before the repo had a repo.json, so nothing in it says that it is on naula now. */
static void a_repo_that_came_to_naula_after_its_clone_is_planned(void) {
    const char *files[] = {"code.c", "int a;\n", WORKFLOW, ANY_PUSH, NULL};
    char base[512];
    char list[1100];
    char file[TEXT_SIZE];
    start_case();
    publish(401, "base", NULL);
    make_repo("forge/late", files);
    serve(402, "org", "late", "forge/late", NULL);
    clone_into_root("late", "org/late");
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    app_file(file, "late", "org", list);
    commit_file("forge/late", "repo.json", file);
    advance("base");
    expect_step(json_plan("base", 0, "a repo adopted after it was cloned"), "org/late", 1);
}

/** The update branch is pushed to the home that serves the true tip, so CI at a mirror answers for nothing there. */
static void ci_at_another_home_lands_nothing(void) {
    char base[512];
    char list[1100];
    char file[TEXT_SIZE];
    char url[1100];
    char path[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    snprintf(file, sizeof file,
             "{\"format\":3,\"name\":\"left\",\"importName\":\"left\","
             "\"homes\":[{\"provider\":\"quiet\",\"account\":\"org\"},"
             "{\"provider\":\"forge\",\"account\":\"mirror\"}]%s}\n",
             list);
    const char *files[] = {"repo.json", file, WORKFLOW, ANY_PUSH, NULL};
    make_repo("forge/left", files);
    forge_url("forge/left", url);
    folder_of("left-mirror", path);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    serve(402, "org", "left", "forge/left", NULL);
    serve(452, "mirror", "left", "forge/left-mirror", NULL);
    clone_into_root("left", "org/left");
    in_root("left", path);
    git(path, "config", "remote.origin.naula-at", "quiet:402", NULL);
    advance("base");
    here.environment[0] = "NAULA_TEST_FORGE_QUIET=1";
    const cJSON *whole = json_plan("base", 0, "CI at the mirror alone");
    here.environment[0] = NULL;
    expect_count(whole, "steps", 0);
    expect_entry(whole, "left_out", "org/left", "home", "quiet:402");
    expect_entry(whole, "left_out", "org/left", "reason",
                 "its CI answers at forge:452 alone, and an update is pushed to quiet:402, so it is never landed");
}

/** Folders are found in whatever order the system lists them, and the plan is sorted by name all the same. */
static void the_plan_is_sorted_by_name(void) {
    static const char *const names[] = {"c", "a", "d", "b"};
    char base[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    for (unsigned index = 0; index < 4; index++) {
        publish_with(410 + index, names[index], list, index < 2 ? ANY_PUSH : NULL, EVERY("passed"));
        char folder[1100];
        in_root(names[index], folder);
        remove_folder(folder);
        char other[40];
        snprintf(other, sizeof other, "%u/%s", index, names[index]);
        clone_into_root(names[index], other);
    }
    advance("base");
    const cJSON *whole = json_plan("base", 0, "folders in another order than the names");
    check_text(text_at(cJSON_GetArrayItem(step_at(whole, 1), 0), "name"), "org/a", "the first to land");
    check_text(text_at(cJSON_GetArrayItem(step_at(whole, 1), 1), "name"), "org/c", "the second to land");
    check_text(text_at(cJSON_GetArrayItem(member(whole, "left_out"), 0), "name"), "org/b", "the first left out");
    check_text(text_at(cJSON_GetArrayItem(member(whole, "left_out"), 1), "name"), "org/d", "the second left out");
}

static void expect_left_passed_over(const char *file) {
    make_diamond();
    if (file != NULL) {
        commit_file("forge/left", "repo.json", file);
    }
    clone_into_root("left", "again/left");
    served(402)->archived = 1;
    expect_exit(plan("base", NULL, NULL), 0, "an archived repo");
    expect_output("\npassed over: 1 archived repo\n", 1, "one line says so, however often it is checked out");
    expect_output("left out", 0, "nothing waits for it");
    const cJSON *whole = json_plan("base", 0, "the same as JSON");
    expect_complete(whole, 1);
    expect_step(whole, "org/left", 0);
    expect_step(whole, "org/right", 1);
    expect_step(whole, "org/top", 2);
    CHECK(cJSON_GetNumberValue(member(whole, "archived")) == 1.0);
}

/** An archived repo takes no push and no commit, so whatever its file is like, nobody waits for it. */
static void an_archived_repo_is_passed_over(void) {
    expect_left_passed_over(NULL);
    expect_exit(plan("left", NULL, NULL), 1, "a chain from an archived repo");
    expect_output("repo-archived", 1, "a chain from an archived repo");
}

static void an_archived_repo_of_format_one_is_passed_over(void) {
    expect_left_passed_over("{\"format\":1,\"importName\":\"left\"}\n");
}

static void an_archived_repo_with_a_broken_file_is_passed_over(void) {
    expect_left_passed_over("{ broken");
}

/** left moved to another account and its old home was archived, as `naula retire` leaves it; the clone is of that one. */
static void a_repo_whose_old_home_is_archived_is_planned(void) {
    char base[512];
    char list[1100];
    char file[TEXT_SIZE];
    char url[1100];
    char path[1024];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    homes_file(file, "left", "org", "other", list);
    const char *files[] = {"repo.json", file, WORKFLOW, ANY_PUSH, NULL};
    make_repo("forge/left", files);
    homes_file(file, "left", "other", NULL, list);
    commit_file("forge/left", "repo.json", file);
    forge_url("forge/left", url);
    folder_of("left-other", path);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    serve(402, "org", "left", "forge/left", NULL);
    serve(452, "other", "left", "forge/left-other", NULL);
    served(402)->archived = 1;
    clone_into_root("left", "org/left");
    advance("base");
    const cJSON *whole = json_plan("base", 0, "a clone of the archived old home");
    expect_step(whole, "other/left", 1);
    CHECK(cJSON_GetNumberValue(member(whole, "archived")) == 0.0);
}

static void a_clone_made_over_ssh_is_planned(void) {
    static const char *const urls[] = {"git@forge.invalid:org/left.git", "ssh://git@forge.invalid:2222/org/left"};
    char left[1100];
    make_diamond();
    in_root("left", left);
    for (size_t index = 0; index < 2; index++) {
        git(left, "remote", "set-url", "origin", urls[index], NULL);
        expect_the_whole_diamond(urls[index]);
    }
}

/** Nobody can say that such a folder is a repo of these at all, so it is named and the plan stands. */
static void a_folder_git_cannot_read_is_a_warning(void) {
    char path[1100];
    make_diamond();
    path_in(path, "root/broken/.git");
    write_text(path, "gitdir: nowhere\n");
    path_in(path, "root/broken/repo.json");
    write_text(path, "{\"format\":3,\"name\":\"broken\"}\n");
    expect_exit(plan("base", NULL, NULL), 0, "a broken .git");
    const char *named = here.last.error == NULL ? NULL : strstr(here.last.error, "warning: broken: ");
    CHECK(named != NULL && strstr(named + 1, "warning: broken: ") == NULL);
    expect_output("left out", 0, "it is no repo of the plan");
    const cJSON *whole = json_plan("base", 0, "the same as JSON");
    expect_complete(whole, 1);
    expect_count(whole, "left_out", 0);
    expect_count(whole, "unreadable", 1);
    const char *said = cJSON_GetStringValue(cJSON_GetArrayItem(member(whole, "unreadable"), 0));
    CHECK(said != NULL && strncmp(said, "broken: ", 8) == 0);
}

/** Gives the checkout of `name` the remote `remote` to the forge's repo `to`. */
static void add_remote(const char *name, const char *remote, const char *to) {
    char path[1100];
    char url[1100];
    char relative[256];
    in_root(name, path);
    snprintf(relative, sizeof relative, "forge/%s", to);
    forge_url(relative, url);
    git(path, "remote", "add", remote, url, NULL);
}

/** Makes `second` the origin of the checkout of `name`, its own origin becoming `upstream`. */
static void put_origin_second(const char *name, const char *second) {
    char path[1100];
    in_root(name, path);
    git(path, "remote", "rename", "origin", "upstream", NULL);
    git(path, "remote", "rename", second, "origin", NULL);
}

static void serve_foreign(void) {
    const char *files[] = {"code.c", "int a;\n", NULL};
    make_repo("forge/foreign", files);
    serve(430, "strangers", "foreign", "forge/foreign", NULL);
}

/** As a fork made before its upstream joined naula is the origin, with the upstream beside it. */
static void a_repo_behind_a_remote_without_a_file_is_planned(void) {
    make_diamond();
    serve_foreign();
    add_remote("left", "mine", "foreign");
    expect_the_whole_diamond("a second remote without a file");
    put_origin_second("left", "mine");
    expect_the_whole_diamond("an origin without a file");
}

/** One checkout that leads to two repos on naula is a checkout of both, and either starts a chain. */
static void each_repo_a_remote_serves_is_an_entry(void) {
    char right[1100];
    make_diamond();
    add_remote("left", "mine", "right");
    put_origin_second("left", "mine");
    in_root("right", right);
    remove_folder(right);
    expect_the_whole_diamond("two repos behind one checkout");
    expect_exit(plan("org/left", NULL, NULL), 1, "the folder of both");
    expect_output("repo-ambiguous", 1, "the folder of both");
}

static void a_silent_remote_is_never_lost_beside_another(void) {
    make_diamond();
    serve_foreign();
    add_remote("left", "mine", "foreign");
    served(402)->timed_out = 1;
    expect_top_waits_for_left("base", "a silent origin beside a remote without a file");
}

/** A shallow clone cannot say its id, and its home is silent; what pins a commit of that home waits all the same. */
static void an_unread_repo_without_an_id_holds_back_by_its_home(void) {
    char left[1100];
    char url[1100];
    make_diamond();
    advance("left");
    in_root("left", left);
    remove_folder(left);
    forge_url("forge/left", url);
    git(NULL, "clone", "--quiet", "--depth", "1", url, left, NULL);
    served(402)->timed_out = 1;
    expect_top_waits_for_left("base", "a silent shallow clone");
    served(402)->timed_out = 0;
    served(402)->forbidden = 1;
    expect_top_waits_for_left("base", "a shallow clone of a forbidden home");
}

/** What stops it is what check would refuse, so it stands there alone, and the pins its task keeps are held. */
static void a_repo_that_would_fail_is_listed_there_alone(void) {
    char base[512];
    char held[512];
    char kit[512];
    char list[2400];
    char path[1024];
    char root[65];
    start_case();
    publish(401, "base", NULL);
    publish(406, "kit", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":3}]");
    folder_of("kit", path);
    root_commit(path, root);
    snprintf(kit, sizeof kit,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[\"forge:406\"],"
             "\"standards\":[{\"name\":\"kit\",\"version\":1}]}]",
             root);
    pin(base, sizeof base, "base", 401, ",\"path\":\"siblings/a\"");
    pin(held, sizeof held, "base", 401, ",\"path\":\"siblings/b\",\"pinned\":\"S-47\"");
    snprintf(list, sizeof list, "%s,\"dependencies\":[%s,%s]", kit, base, held);
    publish(402, "left", list);
    advance("base");
    const cJSON *whole = json_plan("base", 0, "a repo that would fail and has a held pin");
    expect_count(whole, "steps", 0);
    expect_count(whole, "left_out", 0);
    expect_entry(whole, "would_fail", "org/left", "code", "standard-unsupported");
    expect_entry(whole, "held", "org/left", "reason", "base, pinned by S-47");
}

#define CASE(name) {#name, name}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    CASE(the_plan_follows_the_dependencies),
    CASE(the_plan_as_json_holds_the_same),
    CASE(the_plan_changes_nothing),
    CASE(without_a_repo_named_all_are_planned),
    CASE(a_repo_is_named_by_its_name),
    CASE(a_repo_is_named_by_its_folder_or_id),
    CASE(two_repos_start_one_chain),
    CASE(a_name_two_repos_share_is_ambiguous),
    CASE(words_that_make_no_plan),
    CASE(clones_and_forks_of_one_repo_are_one),
    CASE(a_fork_of_a_repo_that_states_no_home_is_no_entry_of_its_own),
    CASE(a_fork_beside_the_origin_is_passed_over),
    CASE(two_repos_of_one_id_are_never_chosen_from),
    CASE(a_copied_entry_is_left_with_the_command_that_folds_it),
    CASE(a_pin_its_task_holds_is_left_out),
    CASE(a_repo_whose_ci_cannot_answer_is_left_out),
    CASE(a_host_that_says_nothing_of_ci_lands_nothing),
    CASE(a_silent_home_is_left_out_and_stops_no_plan),
    CASE(a_rewritten_history_names_what_accepts_it),
    CASE(a_dependency_outside_the_chain_is_listed_where_it_is_behind),
    CASE(a_dependency_named_by_url_is_listed),
    CASE(a_start_gives_its_newest_commit_that_passed),
    CASE(a_start_that_lost_its_ci_is_taken_only_for_a_pin_without_one),
    CASE(a_start_that_moves_itself_has_no_commit_yet),
    CASE(a_pin_the_branch_does_not_hold_stays),
    CASE(a_cycle_is_refused_and_named),
    CASE(what_check_would_refuse_is_listed),
    CASE(what_is_no_repo_of_the_root_is_passed_over),
    CASE(files_are_read_from_the_home),
    CASE(what_needs_a_silent_repo_waits),
    CASE(what_reaches_the_start_through_a_silent_repo_waits),
    CASE(what_needs_a_repo_with_a_file_naula_cannot_read_waits),
    CASE(a_repo_without_a_repo_json_holds_nothing_back),
    CASE(the_branch_checked_out_decides_nothing),
    CASE(a_silent_repo_on_an_orphan_branch_holds_back_what_needs_it),
    CASE(a_pin_beside_the_branch_stays_where_its_repo_moves),
    CASE(a_repo_with_a_silent_home_is_unread),
    CASE(a_dependency_outside_with_a_silent_home_is_said),
    CASE(a_move_that_cures_no_standard_would_fail),
    CASE(a_repo_that_names_the_start_by_url_alone_is_listed),
    CASE(two_entries_of_one_repo_are_told_apart),
    CASE(a_held_pin_of_a_repo_that_lands_is_held),
    CASE(a_standard_nobody_can_vouch_for_makes_the_plan_incomplete),
    CASE(an_outside_dependency_is_resolved_from_each_pin),
    CASE(a_clone_of_a_repo_without_a_file_is_passed_over),
    CASE(a_repo_that_came_to_naula_after_its_clone_is_planned),
    CASE(ci_at_another_home_lands_nothing),
    CASE(the_plan_is_sorted_by_name),
    CASE(an_archived_repo_is_passed_over),
    CASE(an_archived_repo_of_format_one_is_passed_over),
    CASE(an_archived_repo_with_a_broken_file_is_passed_over),
    CASE(a_repo_whose_old_home_is_archived_is_planned),
    CASE(a_clone_made_over_ssh_is_planned),
    CASE(a_folder_git_cannot_read_is_a_warning),
    CASE(a_repo_behind_a_remote_without_a_file_is_planned),
    CASE(each_repo_a_remote_serves_is_an_entry),
    CASE(a_silent_remote_is_never_lost_beside_another),
    CASE(an_unread_repo_without_an_id_holds_back_by_its_home),
    CASE(a_repo_that_would_fail_is_listed_there_alone),
};

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count != 2) {
        fprintf(stderr, "usage: chain_command_test <test name>\n");
        return 2;
    }
    for (size_t index = 0; index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            cJSON_Delete(planned);
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "no test named %s\n", values[1]);
    return 2;
}
