#include <stdio.h>
#include <string.h>

#include "check.h"
#include "workflow_pattern.h"

typedef struct pattern_case {
    const char *pattern;
    const char *text;
    workflow_pattern_answer expected;
} pattern_case;

#define YES WORKFLOW_PATTERN_YES
#define NO WORKFLOW_PATTERN_NO
#define UNKNOWN WORKFLOW_PATTERN_UNKNOWN

static const pattern_case cases[] = {
    {"main", "main", YES},
    {"main", "mainx", NO},
    {"feature/*", "feature/my-branch", YES},
    {"feature/*", "feature/a/b", NO},
    {"feature/**", "feature/mona/the/octocat", YES},
    {"*", "main", YES},
    {"*", "releases/1", NO},
    {"**", "releases/1", YES},
    {"*feature", "feature", YES},
    {"v2*", "v2.9", YES},
    {"v[12].[0-9]+.[0-9]+", "v1.10.1", YES},
    {"v[12].[0-9]+.[0-9]+", "v1..1", NO},
    {"[CB]at", "Cat", YES},
    {"[CB]at", "Hat", NO},
    {"releas?e", "release", YES},
    {"releas?e", "releae", YES},
    {"releas?e", "releasse", NO},
    {"a+", "", NO},
    {"a+b", "aaab", YES},
    {"\\*", "*", YES},
    {"\\*", "a", NO},
    {"a*", "a", YES},
    {"*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", NO},
    {"**/development", "a/development", YES},
    {"**/development", "a/b/development", YES},
    {"**/development", "main", NO},
    {"**/development", "development", UNKNOWN},
    {"**/*", "development", UNKNOWN},
    {"docs/**/*.md", "docs/README.md", UNKNOWN},
    {"docs/**/*.md", "docs/a/b.md", YES},
    {"**/a/**/b", "x/a/y/b", YES},
    {"**/a/**/b", "a/b", UNKNOWN},
    {"**/a/**/b", "q", NO},
    {"", "a", UNKNOWN},
    {"[", "a", UNKNOWN},
    {"[]", "a", UNKNOWN},
    {"[a", "a", UNKNOWN},
    {"[^a]", "b", UNKNOWN},
    {"[z-a]", "b", UNKNOWN},
    {"[a-9]", "b", UNKNOWN},
    {"?a", "a", UNKNOWN},
    {"+a", "a", UNKNOWN},
    {"a*?", "a", UNKNOWN},
    {"a\\", "a", UNKNOWN},
};

int main(void) {
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        const pattern_case *item = &cases[index];
        workflow_pattern_answer actual = workflow_pattern_match(item->pattern, strlen(item->pattern), item->text);
        if (actual != item->expected) {
            fprintf(stderr, "\"%s\" on \"%s\": expected %d, got %d\n", item->pattern, item->text, item->expected, actual);
            check_failures++;
        }
    }
    CHECK(workflow_pattern_is_valid("**/development", 14));
    CHECK(!workflow_pattern_is_valid("[", 1));
    CHECK(!workflow_pattern_is_valid("", 0));
    CHECK(!workflow_pattern_is_valid("**/a/**/b/**/c/**/d/**/e", 24));
    return check_summary("workflow_pattern_test");
}
