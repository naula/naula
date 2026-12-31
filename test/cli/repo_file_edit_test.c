#include <stdio.h>
#include <string.h>

#include "check.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repo_file_edit.h"

#define A "1111111111111111111111111111111111111111"
#define B "2222222222222222222222222222222222222222"
#define C "3333333333333333333333333333333333333333"

static naula_refusal refusal;

static void parse(const char *text, naula_repo_file *file) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_repo_file_parse((const uint8_t *)text, strlen(text), file, &refusal) != NAULA_OK) {
        fprintf(stderr, "the fixture is no repo.json: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
}

static void move(naula_repo_file *file, size_t index, const char *commit) {
    naula_memory_release(file->dependencies[index].commit);
    file->dependencies[index].commit = naula_memory_duplicate_text(commit);
}

static void add_home(naula_repo_file *file, size_t index, uint64_t number) {
    naula_reference *reference = &file->dependencies[index].reference;
    naula_place *grown = naula_memory_reallocate(reference->at, (reference->at_count + 1) * sizeof *grown);
    CHECK(grown != NULL);
    reference->at = grown;
    naula_place *added = &grown[reference->at_count++];
    memset(added, 0, sizeof *added);
    added->size = sizeof *added;
    added->kind = NAULA_HOME_PROVIDER;
    added->provider = naula_memory_duplicate_text("github");
    added->url = naula_memory_duplicate_text(number == 70 ? "https://github.com/org/r70.git" : "https://github.com/org/r71.git");
    added->number = number;
}

/** Moves the first dependency of `before` to C, naming `homes` more homes of it, and expects exactly `after`. */
static void expect_edit(const char *before, size_t homes, const char *after, const char *label) {
    naula_repo_file file;
    char *edited = NULL;
    size_t length = 0;
    parse(before, &file);
    move(&file, 0, C);
    for (size_t index = 0; index < homes; index++) {
        add_home(&file, 0, 70 + index);
    }
    naula_status status = repo_file_move_pins((const uint8_t *)before, strlen(before), &file, &edited, &length, &refusal);
    if (status != NAULA_OK || length != strlen(after) || strcmp(edited, after) != 0) {
        fprintf(stderr, "%s: answered %d %s %s\n--- got\n%s\n--- wanted\n%s\n", label, (int)status, refusal.code,
                refusal.detail, edited == NULL ? "" : edited, after);
        check_failures++;
    }
    naula_memory_release(edited);
    naula_repo_file_release(&file);
}

#define PLACE(number) "{ \"url\": \"https://github.com/org/r" number ".git\", \"number\": \"github:" number "\" }"
#define HEAD "{ \"format\" : 4,\n\t\"name\":\"app\"  ,\"importName\": \"app\",\n"
#define HOMES "  \"homes\": [{\"provider\":\"github\",\"account\":\"org\"}],\n"
#define ONE_LINE(commit, at) \
    HEAD HOMES "\"dependencies\":[{\"commit\":\"" commit "\",\"id\":\"git:" A "\",\"at\":[" at "]}]}"

static void only_the_commit_changes(void) {
    expect_edit(ONE_LINE(B, PLACE("5")), 0, ONE_LINE(C, PLACE("5")), "odd spacing and no newline at the end");
    expect_edit(ONE_LINE(B, PLACE("5")) "\n\n", 0, ONE_LINE(C, PLACE("5")) "\n\n", "two newlines at the end");
}

static void a_home_is_spaced_as_the_others(void) {
    expect_edit(ONE_LINE(B, PLACE("5")), 2, ONE_LINE(C, PLACE("5") ", " PLACE("70") ", " PLACE("71")), "one on a line");
    expect_edit(ONE_LINE(B, PLACE("5") "," PLACE("6")), 1, ONE_LINE(C, PLACE("5") "," PLACE("6") "," PLACE("70")),
                "two without a space");
    expect_edit(ONE_LINE(B, "\n   " PLACE("5") "\n  "), 1, ONE_LINE(C, "\n   " PLACE("5") ",\n   " PLACE("70") "\n  "),
                "one to a line");
}

static void carriage_returns_stay(void) {
    expect_edit("{\r\n  \"format\": 4,\r\n  \"name\": \"app\",\r\n  \"importName\": \"app\",\r\n  \"dependencies\": [\r\n    {\r\n"
                "      \"id\": \"git:" A "\",\r\n      \"at\": [\r\n        " PLACE("5") "\r\n      ],\r\n      \"commit\": \"" B
                "\"\r\n    }\r\n  ]\r\n}\r\n",
                1,
                "{\r\n  \"format\": 4,\r\n  \"name\": \"app\",\r\n  \"importName\": \"app\",\r\n  \"dependencies\": [\r\n    {\r\n"
                "      \"id\": \"git:" A "\",\r\n      \"at\": [\r\n        " PLACE("5") ",\r\n        " PLACE("70") "\r\n      ],\r\n"
                "      \"commit\": \"" C "\"\r\n    }\r\n  ]\r\n}\r\n",
                "carriage returns");
}

/** The text names the old commit, a `dependencies` and a `commit` in places that are none of the dependency's own. */
static void the_same_words_elsewhere_stay(void) {
#define DECOYS(commit)                                                                                               \
    "{\"format\":4,\"name\":\"app\",\"importName\":\"app\",\"description\":\"\\\"dependencies\\\":[{\\\"commit\\\":\\\"" B  \
    "\\\"}] \\\\\",\"access\":{\"dependencies\":[{\"commit\":\"" B "\"}],\"list\":[[],{},\"]}\",-1.50e+3,null,true]},"     \
    "\"dependencies\":[{\"nested\":[\"commit\",\"at\"],\"id\":\"git:" A "\",\"at\":[" PLACE("5") "],\"commit\":\"" commit     \
    "\"},{\"id\":\"git:" B "\",\"at\":[" PLACE("6") "],\"commit\":\"" B "\"}]}\n"
    expect_edit(DECOYS(B), 0, DECOYS(C), "the same words elsewhere");
}

static void a_file_of_a_past_format_is_refused(void) {
    const char *before = "{\"format\":3,\"name\":\"app\",\"importName\":\"app\",\"dependencies\":[{\"id\":\"git:" A
                         "\",\"at\":[\"github:5\"],\"commit\":\"" B "\"}]}\n";
    naula_repo_file file;
    char *edited = NULL;
    size_t length = 0;
    parse(ONE_LINE(B, PLACE("5")), &file);
    CHECK(repo_file_move_pins((const uint8_t *)before, strlen(before), &file, &edited, &length, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format-past", "the old form");
    CHECK(edited == NULL);
    naula_repo_file_release(&file);
}

static void two_entries_move_and_one_between_stays(void) {
#define THREE(first, last)                                                                                                \
    "{\"format\":4,\"name\":\"app\",\"importName\":\"app\",\"dependencies\":[{\"id\":\"git:" A                               \
    "\",\"at\":[" PLACE("5") "],\"commit\":\"" first "\"},{\"id\":\"git:" B "\",\"at\":[" PLACE("6") "],\"commit\":\"" B           \
    "\"},{\"id\":\"git:" C "\",\"at\":[" PLACE("7") "],\"commit\":\"" last "\"}]}"
    naula_repo_file file;
    char *edited = NULL;
    size_t length = 0;
    parse(THREE(B, B), &file);
    move(&file, 0, C);
    move(&file, 2, A);
    CHECK(repo_file_move_pins((const uint8_t *)THREE(B, B), strlen(THREE(B, B)), &file, &edited, &length, &refusal) ==
          NAULA_OK);
    check_text(edited, THREE(C, A), "the first and the last");
    naula_memory_release(edited);
    naula_repo_file_release(&file);
}

/** What the edit cannot carry over is refused and never half done. */
static void any_other_change_is_refused(void) {
    const char *before = ONE_LINE(B, PLACE("5"));
    const char *escaped = HEAD HOMES "\"dependencies\":[{\"\\u0063ommit\":\"" B "\",\"id\":\"git:" A
                                     "\",\"at\":[" PLACE("5") "]}]}";
    naula_repo_file file;
    char *edited = NULL;
    size_t length = 0;
    parse(before, &file);
    naula_memory_release(file.name);
    file.name = naula_memory_duplicate_text("other");
    CHECK(repo_file_move_pins((const uint8_t *)before, strlen(before), &file, &edited, &length, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-unwritable", "another member changed");
    CHECK(edited == NULL);
    naula_repo_file_release(&file);
    parse(escaped, &file);
    move(&file, 0, C);
    CHECK(repo_file_move_pins((const uint8_t *)escaped, strlen(escaped), &file, &edited, &length, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-unwritable", "a name spelled with an escape");
    CHECK(edited == NULL);
    naula_repo_file_release(&file);
}

static void no_memory_leaves_nothing(void) {
    const char *before = ONE_LINE(B, PLACE("5"));
    naula_repo_file file;
    parse(before, &file);
    move(&file, 0, C);
    add_home(&file, 0, 70);
    uint64_t held = naula_memory_live_blocks();
    for (uint64_t fail_at = 1; fail_at < 4000; fail_at++) {
        char *edited = NULL;
        size_t length = 0;
        naula_memory_fail_at(fail_at);
        naula_status status = repo_file_move_pins((const uint8_t *)before, strlen(before), &file, &edited, &length, &refusal);
        naula_memory_fail_at(0);
        naula_memory_release(edited);
        CHECK(naula_memory_live_blocks() == held);
        if (status == NAULA_OK) {
            naula_repo_file_release(&file);
            CHECK(fail_at > 1);
            return;
        }
        CHECK(status == NAULA_OUT_OF_MEMORY && edited == NULL);
    }
    CHECK(0);
}

int main(void) {
    naula_json_use_allocator();
    only_the_commit_changes();
    a_home_is_spaced_as_the_others();
    carriage_returns_stay();
    the_same_words_elsewhere_stay();
    a_file_of_a_past_format_is_refused();
    two_entries_move_and_one_between_stays();
    any_other_change_is_refused();
    no_memory_leaves_nothing();
    return check_summary("repo_file_edit");
}
