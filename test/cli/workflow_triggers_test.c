#include <stdio.h>
#include <string.h>

#include "check.h"
#include "workflow_reader.h"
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

#define PUSH_WITH(filter) "on:\n  push:\n    " filter "\n"

static const trigger_case review_cases[] = {
    {"slash-star-star at the root", PUSH_WITH("branches: ['**/development']"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"slash-star-star below the root", PUSH_WITH("branches: ['**/development']"), "a/development", WORKFLOW_STARTS},
    {"slash-star-star elsewhere", PUSH_WITH("branches: ['**/development']"), "main", WORKFLOW_STARTS_NOT},
    {"slash-star-star then star", PUSH_WITH("branches: ['**/*']"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"slash-star-star before a prefix", PUSH_WITH("branches: ['**/naula-update/**']"), UPDATE_BRANCH,
     WORKFLOW_UNREADABLE},
    {"slash-star-star inside", PUSH_WITH("branches: ['naula-update/**/*']"), UPDATE_BRANCH, WORKFLOW_UNREADABLE},
    {"slash-star-star inside deeper", PUSH_WITH("branches: ['naula-update/**/*']"), "naula-update/a/b", WORKFLOW_STARTS},
    {"slash-star-star ignored", PUSH_WITH("branches-ignore: ['**/development']"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab after a comma", "on: [pull_request,\tpush]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab after the key", "on: \tpush\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab after a dash", "on:\n- \tpush\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab before a colon", "on:\n  push\t:\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab in a branch list", PUSH_WITH("branches: [main,\tdevelopment]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"tab in an ignore list", PUSH_WITH("branches-ignore: [main,\tdevelopment]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"lone carriage return", "on: push\r# c\r", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on tilde", "on: ~\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on null word", "on: null\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"branches tilde", PUSH_WITH("branches: ~"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"branches null", PUSH_WITH("branches: null"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"ignore tilde", PUSH_WITH("branches-ignore: ~"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"merge key", "on:\n  <<: *common\n  pull_request:\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"merge key of a push", "x: &common\n  push:\non:\n  <<: *common\n  pull_request:\n", DEVELOPMENT,
     WORKFLOW_UNREADABLE},
    {"list at the key's column of another event", "on:\n  push:\n  schedule:\n  - cron: '0 1 * * *'\n", DEVELOPMENT,
     WORKFLOW_STARTS},
    {"list of another event before push", "on:\n  schedule:\n  - cron: '0 1 * * *'\n  push:\n", DEVELOPMENT,
     WORKFLOW_STARTS},
    {"list directly under push at its column", "on:\n  push:\n  - x\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"malformed pattern after a match", PUSH_WITH("branches: [main, 'release/[']"), "main", WORKFLOW_UNREADABLE},
    {"malformed pattern before", PUSH_WITH("branches: ['release/[', main]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"quantifier after a star", PUSH_WITH("branches: ['a*?']"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"malformed tag pattern", "on:\n  push:\n    branches: [development]\n    tags: ['[']\n", DEVELOPMENT,
     WORKFLOW_UNREADABLE},
    {"malformed path pattern", PUSH_WITH("paths: ['[']"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"value on the next line", "on:\n  pull_request\n", DEVELOPMENT, WORKFLOW_STARTS_NOT},
    {"push on the next line", "on:\n  push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"flow list on the next line", "on:\n  [push, pull_request]\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"branches list on the next line", "on:\n  push:\n    branches:\n      [main]\n", "main", WORKFLOW_STARTS},
    {"push tilde", "on:\n  push: ~\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"push null", "on:\n  push: null\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"push empty flow mapping", "on:\n  push: {}\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"push null with children", "on:\n  push: ~\n    branches: [x]\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"on quoted with a blank before the colon", "'on' : push\n", DEVELOPMENT, WORKFLOW_STARTS},
    {"number", PUSH_WITH("branches: [1.10]"), "1.1", WORKFLOW_UNREADABLE},
    {"boolean", PUSH_WITH("branches: [true]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"quoted number", PUSH_WITH("branches: ['1.10']"), "1.10", WORKFLOW_STARTS},
    {"release branch with an x", PUSH_WITH("branches: [1.x, development]"), DEVELOPMENT, WORKFLOW_STARTS},
    {"release branch with two points", PUSH_WITH("branches: [3.1.x]"), "3.1.x", WORKFLOW_STARTS},
    {"version of three parts", PUSH_WITH("branches: [1.2.3]"), "1.2.3", WORKFLOW_STARTS},
    {"digit then letter", PUSH_WITH("branches: [7c]"), "7c", WORKFLOW_STARTS},
    {"hexadecimal", PUSH_WITH("branches: [0x1F]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"underscored integer", PUSH_WITH("branches: [1_000]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"exponent", PUSH_WITH("branches: [1e3]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"leading point", PUSH_WITH("branches: [.5]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"signed float", PUSH_WITH("branches: [-1.5]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"date", PUSH_WITH("branches: [2023-01-02]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"base sixty", PUSH_WITH("branches: [1:30]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"infinity", PUSH_WITH("branches: [.inf]"), DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"negated path ignored", PUSH_WITH("paths-ignore: ['**.nix', '!.github/workflows/test-linux.yml']"), DEVELOPMENT,
     WORKFLOW_MAY_START},
    {"negated path", PUSH_WITH("paths: ['src/**', '!src/gen/**']"), DEVELOPMENT, WORKFLOW_MAY_START},
    {"line at column 0 inside an open list",
     "on:\n  pull_request:\n    branches: [\n      main\n]\n  push:\n", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"quote mark and tab in a plain item", PUSH_WITH("branches: [a 'b,\tdevelopment]"), DEVELOPMENT,
     WORKFLOW_UNREADABLE},
    {"quote mark and tab in an ignored plain item", PUSH_WITH("branches-ignore: [a 'b,\tdevelopment]"), DEVELOPMENT,
     WORKFLOW_UNREADABLE},
    {"truncated in a word", "on:\n  push:\n    bra", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"truncated in a list", "on:\n  push:\n    branches: [develo", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"truncated in a quote", "on:\n  push:\n    branches:\n      - 'dev", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"truncated after the key", "on:", DEVELOPMENT, WORKFLOW_UNREADABLE},
    {"truncated in the key", "o", DEVELOPMENT, WORKFLOW_UNREADABLE},
};

static char generated[1 << 16];

static workflow_start run_generated(const char *branch) {
    return workflow_starts_on_push((const uint8_t *)generated, strlen(generated), branch);
}

static void repeat_into(size_t *length, const char *piece, size_t times) {
    for (size_t count = 0; count < times; count++) {
        *length += (size_t)snprintf(generated + *length, sizeof generated - *length, "%s", piece);
    }
}

static void run_pathological_cases(void) {
    size_t length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches: ['");
    repeat_into(&length, "[a-z]?", 30);
    snprintf(generated + length, sizeof generated - length, "#']\n");
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_STARTS_NOT);

    length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches: ['");
    repeat_into(&length, "*a", 8);
    snprintf(generated + length, sizeof generated - length, "b']\n");
    CHECK(run_generated("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == WORKFLOW_STARTS_NOT);

    length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches: ['");
    repeat_into(&length, "z?", 10000);
    snprintf(generated + length, sizeof generated - length, "']\n");
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_UNREADABLE);
}

static void run_limit_cases(void) {
    size_t length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches: ['");
    repeat_into(&length, "a", 256);
    snprintf(generated + length, sizeof generated - length, "']\n");
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_STARTS_NOT);
    length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches: ['");
    repeat_into(&length, "a", 257);
    snprintf(generated + length, sizeof generated - length, "']\n");
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_UNREADABLE);

    length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n    branches:\n");
    repeat_into(&length, "      - x\n", 128);
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_STARTS_NOT);
    repeat_into(&length, "      - x\n", 1);
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_UNREADABLE);

    length = (size_t)snprintf(generated, sizeof generated, "on:\n  push:\n  other:\n");
    repeat_into(&length, "    a: b\n", 509);
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_STARTS);
    repeat_into(&length, "    a: b\n", 2);
    CHECK(run_generated(DEVELOPMENT) == WORKFLOW_UNREADABLE);
}

static void run_nul_case(void) {
    static const uint8_t bytes[] = {'o', 'n', ':', ' ', 'p', 'u', 's', 'h', '\n', 0, 'x'};
    CHECK(workflow_starts_on_push(bytes, sizeof bytes, DEVELOPMENT) == WORKFLOW_UNREADABLE);
}

typedef struct name_case {
    const char *label;
    const char *text;
    workflow_name_answer expected;
    const char *name;
} name_case;

static const name_case name_cases[] = {
    {"a plain name", "name: Test the library\non: push\n", WORKFLOW_NAME_STATED, "Test the library"},
    {"a quoted name", "on: push\nname: \"CI: all\"  # why\n", WORKFLOW_NAME_STATED, "CI: all"},
    {"a name with a slash", "name: a / b\n", WORKFLOW_NAME_STATED, "a / b"},
    {"a name after a list at its key's column", "on:\n- push\nname: x\n", WORKFLOW_NAME_STATED, "x"},
    {"no name", "on: push\njobs:\n  a:\n    name: inner\n", WORKFLOW_NAME_ABSENT, NULL},
    {"a list item is no name", "on:\n- name: x\n", WORKFLOW_NAME_ABSENT, NULL},
    {"an empty name", "name:\non: push\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"an empty quoted name", "name: ''\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a number", "name: 12\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"an escape", "name: \"a\\tb\"\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"an alias", "name: *other\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a block scalar", "name: |\n  x\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a name over two lines", "name: a\n  b\non: push\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a quote left open", "name: \"a\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"two names", "name: a\non: push\nname: b\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a second document", "name: a\n---\nname: b\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a key that may be name", "\"n\\x61me\": a\non: push\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a merge that may hold name", "<<: *base\non: push\n", WORKFLOW_NAME_UNREADABLE, NULL},
    {"a flow mapping", "{name: a, on: push}\n", WORKFLOW_NAME_UNREADABLE, NULL},
};

static void run_name_case(const name_case *item) {
    workflow_word name = {NULL, 0};
    workflow_name_answer actual = workflow_read_name((const uint8_t *)item->text, strlen(item->text), &name);
    int same = item->name == NULL || actual != WORKFLOW_NAME_STATED ||
               (name.length == strlen(item->name) && memcmp(name.text, item->name, name.length) == 0);
    if (actual != item->expected || !same) {
        fprintf(stderr, "%s: expected %d, got %d \"%.*s\"\n", item->label, (int)item->expected, (int)actual,
                (int)name.length, name.text == NULL ? "" : name.text);
        check_failures++;
    }
}

int main(void) {
    for (size_t index = 0; index < sizeof name_cases / sizeof name_cases[0]; index++) {
        run_name_case(&name_cases[index]);
    }
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        run_case(&cases[index]);
    }
    for (size_t index = 0; index < sizeof review_cases / sizeof review_cases[0]; index++) {
        run_case(&review_cases[index]);
    }
    run_pathological_cases();
    run_limit_cases();
    run_nul_case();
    CHECK(workflow_starts_on_push(NULL, 0, DEVELOPMENT) == WORKFLOW_UNREADABLE);
    CHECK(workflow_starts_on_push((const uint8_t *)"on: push\n", 9, NULL) == WORKFLOW_UNREADABLE);
    return check_summary("workflow_triggers_test");
}
