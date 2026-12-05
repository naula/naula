#include <string.h>

#include "check.h"
#include "check_run.h"
#include "naula/json.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif

static size_t count_code(const check_findings *findings, const char *code, check_level level) {
    size_t count = 0;
    for (size_t index = 0; index < findings->count; index++) {
        count += strcmp(findings->items[index].code, code) == 0 && findings->items[index].level == level;
    }
    return count;
}

/** A place whose branches cannot be listed decides no working branch, and says so instead of falling back silently. */
static void an_unlistable_place_warns_that_the_working_branch_is_undecided(void) {
    static char missing_place[] = NAULA_TEST_SCRATCH "/no-such-place.git";
    static char default_branch[] = "main";
    static char scratch[] = NAULA_TEST_SCRATCH;
    cli_arguments arguments;
    memset(&arguments, 0, sizeof arguments);
    arguments.ref = "refs/heads/main";
    check_run run;
    memset(&run, 0, sizeof run);
    run.arguments = &arguments;
    run.repository = scratch;
    run.home_known = 1;
    run.home_repository.clone_url = missing_place;
    run.home_repository.default_branch = default_branch;
    CHECK(check_on_working_branch(&run) == 0);
    CHECK(count_code(&run.findings, "standard-unverifiable", CHECK_WARNING) == 1);
    CHECK(run.findings.count == 1 && strstr(run.findings.items[0].detail, "working branch") != NULL);
    CHECK(check_on_working_branch(&run) == 0 && run.findings.count == 1);
    check_findings_release(&run.findings);
}

int main(void) {
    naula_json_use_allocator();
    an_unlistable_place_warns_that_the_working_branch_is_undecided();
    return check_summary("check_working_branch_test");
}
