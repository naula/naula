#include <stdio.h>
#include <string.h>

#include "check.h"
#include "workflow_triggers.h"

#define DEVELOPMENT "development"
#define UPDATE_BRANCH "naula-update/0123456789ab"

typedef struct trigger_case {
    const char *label;
    const char *text;
    const char *branch;
    workflow_start expected;
} trigger_case;

static const char *start_name(workflow_start start) {
    static const char *const names[] = {"STARTS_NOT", "STARTS", "MAY_START", "UNREADABLE"};
    return names[start];
}

static void run_case(const trigger_case *item) {
    workflow_start actual = workflow_starts_on_push((const uint8_t *)item->text, strlen(item->text), item->branch);
    if (actual != item->expected) {
        fprintf(stderr, "%s on %s: expected %s, got %s\n", item->label, item->branch, start_name(item->expected),
                start_name(actual));
        check_failures++;
    }
}

static const trigger_case cases[] = {
    {"word", "on: push\njobs:\n  a:\n    runs-on: x\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"word on update branch", "on: push\n", UPDATE_BRANCH, WORKFLOW_STARTS},
    {"other word", "on: pull_request\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"quoted word", "on: 'push'\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"flow list", "on: [push, pull_request]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"flow list without push", "on: [pull_request, workflow_dispatch]\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"block list", "on:\n  - pull_request\n  - push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"block list at the key's column", "on:\n- push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"mapping without push", "on:\n  pull_request:\n    branches: [main]\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"mapping with push empty", "on:\n  push:\n  pull_request:\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"mapping with push last", "on:\n  pull_request:\n  push:\n", UPDATE_BRANCH, WORKFLOW_STARTS},
    {"branches list", "on:\n  push:\n    branches: [main, development]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"branches list misses", "on:\n  push:\n    branches: [main, development]\n", UPDATE_BRANCH, WORKFLOW_STARTS_NOT},
    {"branches word", "on:\n  push:\n    branches: development\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"branches block list", "on:\n  push:\n    branches:\n      - main\n      - development\n",
     DEVELOPMENT, WORKFLOW_STARTS},
    {"branches block list at key column", "on:\n  push:\n    branches:\n    - main\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"double star", "on:\n  push:\n    branches: ['**']\n", UPDATE_BRANCH, WORKFLOW_STARTS},
    {"single star stops at slash", "on:\n  push:\n    branches: ['*']\n", UPDATE_BRANCH, WORKFLOW_STARTS_NOT},
    {"single star on a plain name", "on:\n  push:\n    branches: ['*']\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"prefix star", "on:\n  push:\n    branches: ['naula-update/*']\n", UPDATE_BRANCH, WORKFLOW_STARTS},
    {"prefix star is not deep", "on:\n  push:\n    branches: ['naula-update/*']\n", "naula-update/a/b",
     WORKFLOW_STARTS_NOT},
    {"prefix double star is deep", "on:\n  push:\n    branches: ['naula-update/**']\n", "naula-update/a/b",
     WORKFLOW_STARTS},
    {"negation after wildcard", "on:\n  push:\n    branches: ['!main', '**']\n", "main", WORKFLOW_STARTS},
    {"negation last wins", "on:\n  push:\n    branches: ['**', '!main']\n", "main", WORKFLOW_STARTS_NOT},
    {"negation spares others", "on:\n  push:\n    branches: ['**', '!main']\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"re-included after negation", "on:\n  push:\n    branches: ['**', '!release/**', 'release/1']\n", "release/1",
     WORKFLOW_STARTS},
    {"only negative patterns", "on:\n  push:\n    branches: ['!main']\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"branches-ignore hits", "on:\n  push:\n    branches-ignore: [development]\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"branches-ignore misses", "on:\n  push:\n    branches-ignore: [main]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"branches-ignore wildcard", "on:\n  push:\n    branches-ignore:\n      - 'naula-update/**'\n", UPDATE_BRANCH,
     WORKFLOW_STARTS_NOT},
    {"branches beside branches-ignore", "on:\n  push:\n    branches: [main]\n    branches-ignore: [x]\n", "main",
     WORKFLOW_UNREADABLE},
    {"question mark takes one", "on:\n  push:\n    branches: ['releas?e']\n", "release", WORKFLOW_STARTS},
    {"question mark takes none", "on:\n  push:\n    branches: ['releas?e']\n", "releae", WORKFLOW_STARTS},
    {"question mark takes at most one", "on:\n  push:\n    branches: ['releas?e']\n", "releasse", WORKFLOW_STARTS_NOT},
    {"plus", "on:\n  push:\n    branches: ['v[12].[0-9]+.[0-9]+']\n", "v1.10.1", WORKFLOW_STARTS},
    {"plus needs one", "on:\n  push:\n    branches: ['v[12].[0-9]+.[0-9]+']\n", "v3.1.1", WORKFLOW_STARTS_NOT},
    {"set", "on:\n  push:\n    branches: ['[CB]at']\n", "Bat", WORKFLOW_STARTS},
    {"set misses", "on:\n  push:\n    branches: ['[CB]at']\n", "Hat", WORKFLOW_STARTS_NOT},
    {"set with caret is unknown", "on:\n  push:\n    branches: ['[^a]x']\n", "bx", WORKFLOW_UNREADABLE},
    {"unterminated set", "on:\n  push:\n    branches: ['[ab']\n", "a", WORKFLOW_UNREADABLE},
    {"leading star in a word", "on:\n  push:\n    branches: ['*feature']\n", "ver-10-feature", WORKFLOW_STARTS},
    {"escaped star", "on:\n  push:\n    branches: ['a\\*']\n", "a*", WORKFLOW_STARTS},
    {"tags only", "on:\n  push:\n    tags: ['v*']\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"tags-ignore only", "on:\n  push:\n    tags-ignore: ['v*']\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"tags beside branches", "on:\n  push:\n    tags: ['v*']\n    branches: [development]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"tags beside branches that miss", "on:\n  push:\n    tags: ['v*']\n    branches: [main]\n", DEVELOPMENT,
     WORKFLOW_STARTS_NOT},
    {"paths alone", "on:\n  push:\n    paths: ['src/**']\n", DEVELOPMENT, WORKFLOW_MAY_START},
    {"paths-ignore alone", "on:\n  push:\n    paths-ignore: ['docs/**']\n", DEVELOPMENT, WORKFLOW_MAY_START},
    {"paths with a matching branch", "on:\n  push:\n    branches: [development]\n    paths:\n      - 'src/**'\n",
     DEVELOPMENT,
     WORKFLOW_MAY_START},
    {"paths with another branch", "on:\n  push:\n    branches: [main]\n    paths: ['src/**']\n", DEVELOPMENT,
     WORKFLOW_STARTS_NOT},
    {"paths with tags only", "on:\n  push:\n    tags: ['v*']\n    paths: ['src/**']\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"paths beside paths-ignore", "on:\n  push:\n    paths: [a]\n    paths-ignore: [b]\n",
     DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on quoted single", "'on': [push]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"on quoted double", "\"on\":\n  push:\n    branches: [development]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"list over several lines",
     "on:\n  push:\n    branches: [\n      main,\n      development,\n    ]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"several lines miss", "on:\n  push:\n    branches: [\n      main,\n      'x'\n    ]\n", DEVELOPMENT,
     WORKFLOW_STARTS_NOT},
    {"top list over several lines", "on: [\n  pull_request,\n  push\n]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"comments",
     "# header\non: # why\n  # note\n  push: # here\n    branches: # which\n      - development # one\n      # - main\n",
     DEVELOPMENT, WORKFLOW_STARTS},
    {"comment hides a branch", "on:\n  push:\n    branches:\n      - main\n      # - development\n", DEVELOPMENT,
     WORKFLOW_STARTS_NOT},
    {"hash inside quotes", "on:\n  push:\n    branches: ['a#b']\n", "a#b", WORKFLOW_STARTS},
    {"on inside a run block",
     "on: [pull_request]\njobs:\n  a:\n    steps:\n      - run: |\n          on:\n            push:\n", DEVELOPMENT,
     WORKFLOW_STARTS_NOT},
    {"on only inside a run block",
     "jobs:\n  a:\n    steps:\n      - run: |\n          on: push\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"keys before and after on", "name: x\non:\n  push:\n    branches: [development]\nenv:\n  A: b\n",
     DEVELOPMENT, WORKFLOW_STARTS},
    {"document marker first", "---\non: push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"second document", "on: push\n---\non: push\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"crlf", "on:\r\n  push:\r\n    branches: [development]\r\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"crlf miss", "on:\r\n  push:\r\n    branches:\r\n      - main\r\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"byte order mark", "\xEF\xBB\xBFon: push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"no final newline", "on: push", DEVELOPMENT, WORKFLOW_STARTS},
    {"empty file", "", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"only comments", "# nothing\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"no on", "name: x\njobs: {}\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on twice", "on: push\non: pull_request\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on null", "on:\njobs:\n  a: b\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"anchor", "on: &events [push]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"alias", "events: &e [push]\non: *e\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"alias in a list", "on:\n  push:\n    branches: [*main]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"anchor on push", "on:\n  push: &p\n    branches: [development]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab indent", "on:\n\tpush:\n\t\tbranches: [development]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"flow mapping on", "on: {push: {branches: [development]}}\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"flow mapping push", "on:\n  push: {branches: [development]}\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"unquoted negation", "on:\n  push:\n    branches:\n      - !main\n      - '**'\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"unquoted star", "on:\n  push:\n    branches: [*]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"unknown key under push", "on:\n  push:\n    branch: [development]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"push twice", "on:\n  push:\n  push:\n    tags: [x]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"branches twice", "on:\n  push:\n    branches: [a]\n    branches: [b]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"block scalar", "on:\n  push:\n    branches: |\n      development\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"empty branches", "on:\n  push:\n    branches: []\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"unterminated list", "on:\n  push:\n    branches: [development\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"double quote escape", "on:\n  push:\n    branches: [\"a\\n\"]\n", "a", WORKFLOW_UNREADABLE},
    {"nothing after a list", "on:\n  push:\n    branches: [development] x\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
};

static void run_nul_case(void) {
    static const uint8_t bytes[] = {'o', 'n', ':', ' ', 'p', 'u', 's', 'h', '\n', 0, 'x'};
    CHECK(workflow_starts_on_push(bytes, sizeof bytes, DEVELOPMENT) == WORKFLOW_UNREADABLE);
}

int main(void) {
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        run_case(&cases[index]);
    }
    run_nul_case();
    CHECK(workflow_starts_on_push(NULL, 0, DEVELOPMENT) == WORKFLOW_UNREADABLE);
    CHECK(workflow_starts_on_push((const uint8_t *)"on: push\n", 9, NULL) == WORKFLOW_UNREADABLE);
    return check_summary("workflow_triggers_test");
}
