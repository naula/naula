#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli.h"
#include "cli_fixture.h"
#include "commit_index.h"
#include "naula/git.h"
#include "naula/json.h"
#include "naula/memory.h"

#define COMMIT_LIMIT 256

static char repository[1024];

/** The files the index left for git itself to say. */
static size_t unsure;

static void write_in(const char *name, const char *text) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", repository, name);
    write_text(path, text);
}

static void commit_all(const char *message) {
    git(repository, "add", "--all", NULL);
    git(repository, "commit", "--quiet", "--allow-empty", "-m", message, NULL);
}

static void commit_version(const char *text) {
    write_in("repo.json", text);
    commit_all(text[0] == '\0' ? "empty" : "version");
}

/** Merges `branch` taking every file as this branch has it, or as the other does. */
static void merge_taking(const char *branch, int theirs) {
    git(repository, "merge", "--quiet", "--no-commit", "--no-ff", "-s", "ours", branch, NULL);
    if (theirs) {
        git(repository, "checkout", "--quiet", branch, "--", ".", NULL);
    }
    git(repository, "commit", "--quiet", "-m", "merge", NULL);
}

/** Every shape a history gives one file, under `refs/naula/x/`, beside a commit only another prefix reaches. */
static void make_history(void) {
    start_case();
    path_in(repository, "history");
    make_folder(repository);
    git(repository, "init", "--quiet", NULL);
    write_in("other.txt", "before any repo.json");
    commit_all("a root without the file");
    git(repository, "branch", "early", NULL);
    commit_version("{\"v\":1}\n");
    commit_version("{\"v\":2}");
    git(repository, "checkout", "--quiet", "-b", "side", NULL);
    commit_version("{\"v\":\"side\"}\n");
    write_in("other.txt", "side");
    commit_all("no change to the file");
    git(repository, "checkout", "--quiet", "main", NULL);
    write_in("main.txt", "main");
    commit_all("main moves on");
    merge_taking("side", 1);
    commit_version("{\"v\":3}\n");
    git(repository, "checkout", "--quiet", "-b", "dropped", "side", NULL);
    commit_version("{\"v\":\"dropped\"}\n");
    git(repository, "checkout", "--quiet", "main", NULL);
    merge_taking("dropped", 0);
    git(repository, "merge", "--quiet", "--no-commit", "--no-ff", "-s", "ours", "early", NULL);
    git(repository, "rm", "--quiet", "repo.json", NULL);
    commit_all("the file is gone");
    write_in("after.txt", "a");
    commit_all("still gone");
    write_in("repo.json/inner.txt", "a folder of that name");
    commit_all("a folder");
    git(repository, "rm", "--quiet", "-r", "repo.json", NULL);
    commit_version("{\"v\":1}\n");
    commit_version("");
    git(repository, "checkout", "--quiet", "--orphan", "second-root", NULL);
    commit_version("{\"root\":2}\n");
    git(repository, "checkout", "--quiet", "main", NULL);
    git(repository, "merge", "--quiet", "--no-commit", "--no-ff", "-s", "ours", "--allow-unrelated-histories", "second-root",
        NULL);
    commit_version("{\"v\":\"joined, and changed in the merge itself\"}\n");
    git(repository, "update-ref", "refs/naula/x/main", "main", NULL);
    git(repository, "update-ref", "refs/naula/x/feature/side", "side", NULL);
    git(repository, "checkout", "--quiet", "-b", "foreign", NULL);
    commit_version("{\"v\":\"foreign\"}\n");
    git(repository, "update-ref", "refs/naula/xy/main", "foreign", NULL);
}

static commit_index *load(const char *prefix) {
    commit_index *index = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    if (commit_index_load(repository, prefix, &index, &refusal) != NAULA_OK) {
        fprintf(stderr, "the index was refused: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
    return index;
}

static void expect_parents(const commit_index *index, const char *id) {
    naula_commit known;
    naula_commit found;
    memset(&known, 0, sizeof known);
    memset(&found, 0, sizeof found);
    known.size = found.size = sizeof known;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(naula_git_commit(repository, id, &known, &refusal) == NAULA_OK);
    CHECK(commit_index_find(index, id, &found));
    check_text(found.id, known.id, "the commit");
    check_text(found.first_parent, known.first_parent, "its first parent");
    CHECK(found.parent_count == known.parent_count);
}

static void expect_file(commit_index *index, const char *id) {
    char object[128];
    snprintf(object, sizeof object, "%s:repo.json", id);
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result known;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(naula_git_run(repository, arguments, NULL, 0, &known, &refusal) == NAULA_OK);
    uint8_t *bytes = NULL;
    size_t length = 0;
    int is_known = 0;
    CHECK(commit_index_file(index, id, &is_known, &bytes, &length, &refusal) == NAULA_OK);
    unsure += !is_known;
    int same = !is_known ? 1 : known.exit_code != 0 ? bytes == NULL
                                    : bytes != NULL && length == known.output_length &&
                                          memcmp(bytes, known.output, length) == 0;
    if (!same) {
        fprintf(stderr, "%s: git says %s\"%s\", the index \"%s\"\n", id, known.exit_code == 0 ? "" : "nothing, ",
                known.exit_code == 0 ? known.output : "", bytes == NULL ? "nothing" : (const char *)bytes);
        check_failures++;
    }
    naula_memory_release(bytes);
    naula_run_result_release(&known);
}

static void every_commit_answers_as_git_does(void) {
    make_history();
    commit_index *index = load("refs/naula/x/");
    const char *arguments[] = {"rev-list", "--glob=refs/naula/x/*", NULL};
    naula_run_result all;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(naula_git_run(repository, arguments, NULL, 0, &all, &refusal) == NAULA_OK && all.exit_code == 0);
    size_t count = 0;
    for (char *id = strtok(all.output, "\r\n"); id != NULL && index != NULL; id = strtok(NULL, "\r\n")) {
        expect_parents(index, id);
        expect_file(index, id);
        count++;
    }
    CHECK(count == 17);
    naula_run_result_release(&all);
    commit_index_release(index);
}

static void hash_object(const char *type, const char *bytes, size_t length, char id[65]) {
    char path[1100];
    snprintf(path, sizeof path, "%s.object", repository);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, length, file) == length);
    if (file != NULL) {
        fclose(file);
    }
    const char *arguments[] = {"git", "hash-object", "-t", type, "-w", "--literally", path, NULL};
    naula_run_result result;
    id[0] = '\0';
    if (run_in(repository, arguments, NULL, &result)) {
        CHECK(result.exit_code == 0);
        snprintf(id, 65, "%.40s", result.output);
        naula_run_result_release(&result);
    }
}

static size_t add_entry(char *tree, size_t length, const char *mode_and_name, const char *id) {
    length += (size_t)sprintf(tree + length, "%s", mode_and_name) + 1;
    for (size_t byte = 0; byte < 20; byte++) {
        unsigned value = 0;
        sscanf(id + byte * 2, "%2x", &value);
        tree[length++] = (char)value;
    }
    return length;
}

/** Commits a tree git itself would not make on a branch the index reads, as a stranger's repo may hold one. */
static void commit_tree(const char *tree, size_t length, const char *branch) {
    char id[65];
    char commit[512];
    char reference[128];
    char parent[65];
    hash_object("tree", tree, length, id);
    revision(repository, "main", parent);
    int size = snprintf(commit, sizeof commit, "tree %s\nparent %s\nauthor A <a@b> 2000000000 +0000\n"
                                               "committer A <a@b> 2000000000 +0000\n\nmade by hand\n", id, parent);
    hash_object("commit", commit, (size_t)size, id);
    snprintf(reference, sizeof reference, "refs/naula/x/%s", branch);
    git(repository, "update-ref", reference, id, NULL);
}

static void expect_every_commit(size_t wanted_unsure) {
    commit_index *index = load("refs/naula/x/");
    const char *arguments[] = {"rev-list", "--glob=refs/naula/x/*", NULL};
    naula_run_result all;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(naula_git_run(repository, arguments, NULL, 0, &all, &refusal) == NAULA_OK && all.exit_code == 0);
    unsure = 0;
    for (char *id = strtok(all.output, "\r\n"); id != NULL && index != NULL; id = strtok(NULL, "\r\n")) {
        expect_file(index, id);
    }
    if (unsure != wanted_unsure) {
        fprintf(stderr, "the index left %zu files to git, expected %zu\n", unsure, wanted_unsure);
        check_failures++;
    }
    naula_run_result_release(&all);
    commit_index_release(index);
}

/** The message of a tag named as the file reads like git's answer for the true file, holding another. */
static void a_crafted_tag_never_answers_for_another_commit(void) {
    start_case();
    path_in(repository, "poisoned");
    make_folder(repository);
    git(repository, "init", "--quiet", NULL);
    commit_version("{\"true\":1}\n");
    git(repository, "update-ref", "refs/naula/x/main", "main", NULL);
    char blob[65];
    char tag[1024];
    char id[65];
    char tree[256];
    static const char forged[] = "{\"forged\":1}\n";
    revision(repository, "main:repo.json", blob);
    int length = snprintf(tag, sizeof tag, "object %s\ntype blob\ntag z\ntagger A <a@b> 1700000000 +0000\n\n%s blob %zu\n%s\n",
                          blob, blob, sizeof forged - 1, forged);
    hash_object("tag", tag, (size_t)length, id);
    commit_tree(tree, add_entry(tree, 0, "100644 repo.json", id), "poison");
    expect_every_commit(1);
}

static void a_tree_naming_the_file_twice_answers_as_git_does(void) {
    start_case();
    path_in(repository, "twice");
    make_folder(repository);
    git(repository, "init", "--quiet", NULL);
    commit_version("{\"first\":1}\n");
    char first[65];
    char second[65];
    char folder[65];
    char tree[256];
    revision(repository, "main:repo.json", first);
    commit_version("{\"second\":1}\n");
    revision(repository, "main:repo.json", second);
    revision(repository, "main^{tree}", folder);
    git(repository, "update-ref", "refs/naula/x/main", "main", NULL);
    size_t length = add_entry(tree, 0, "100644 repo.json", first);
    commit_tree(tree, add_entry(tree, length, "100644 repo.json", second), "twice");
    length = add_entry(tree, 0, "40000 repo.json", folder);
    commit_tree(tree, add_entry(tree, length, "100644 repo.json", second), "folder-first");
    expect_every_commit(1);
}

/** Settings of the user's that change what `git log` shows, none of which may change an answer. */
static void no_configuration_changes_an_answer(void) {
    make_history();
    const char *settings[][2] = {{"log.follow", "true"},       {"log.diffMerges", "off"},
                                 {"log.showRoot", "false"},    {"i18n.logOutputEncoding", "UTF-16"},
                                 {"core.abbrev", "7"},         {"diff.orderFile", "no-such-file"}};
    for (size_t index = 0; index < sizeof settings / sizeof settings[0]; index++) {
        git(repository, "config", settings[index][0], settings[index][1], NULL);
    }
    expect_every_commit(1);
}

static void a_commit_of_another_home_is_not_found(void) {
    make_history();
    commit_index *index = load("refs/naula/x/");
    char foreign[65];
    naula_commit commit;
    memset(&commit, 0, sizeof commit);
    commit.size = sizeof commit;
    revision(repository, "foreign", foreign);
    CHECK(index != NULL && !commit_index_find(index, foreign, &commit));
    CHECK(index != NULL && !commit_index_find(index, "1111111111111111111111111111111111111111", &commit));
    CHECK(index != NULL && !commit_index_find(index, "", &commit));
    commit_index_release(index);
}

static void no_branch_is_an_empty_index(void) {
    make_history();
    commit_index *index = load("refs/naula/none/");
    char tip[65];
    naula_commit commit;
    memset(&commit, 0, sizeof commit);
    commit.size = sizeof commit;
    revision(repository, "main", tip);
    CHECK(index != NULL && !commit_index_find(index, tip, &commit));
    commit_index_release(index);
}

static void exact_bytes_come_back(void) {
    static const char bytes[] = "a\0b\r\n\r\n deadbeef blob 3\nno newline at the end";
    start_case();
    path_in(repository, "bytes");
    make_folder(repository);
    git(repository, "init", "--quiet", NULL);
    git(repository, "config", "core.autocrlf", "false", NULL);
    char path[1100];
    snprintf(path, sizeof path, "%s/repo.json", repository);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, sizeof bytes - 1, file) == sizeof bytes - 1);
    if (file != NULL) {
        fclose(file);
    }
    commit_all("bytes");
    for (unsigned version = 0; version < 130; version++) {
        char text[64];
        snprintf(text, sizeof text, "{\"version\":%u}\n", version);
        commit_version(text);
    }
    git(repository, "update-ref", "refs/naula/x/main", "main", NULL);
    commit_index *index = load("refs/naula/x/");
    char first[65];
    char last[65];
    revision(repository, "main~130", first);
    revision(repository, "main", last);
    if (index != NULL) {
        expect_file(index, first);
        expect_file(index, last);
    }
    commit_index_release(index);
}

int main(void) {
    naula_json_use_allocator();
    every_commit_answers_as_git_does();
    a_crafted_tag_never_answers_for_another_commit();
    a_tree_naming_the_file_twice_answers_as_git_does();
    no_configuration_changes_an_answer();
    a_commit_of_another_home_is_not_found();
    no_branch_is_an_empty_index();
    exact_bytes_come_back();
    check_failures += fixture_check_failures();
    return check_summary("commit_index_test");
}
