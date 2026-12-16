#include <string.h>

#include "check.h"
#include "naula/git.h"
#include "parallel.h"

#define ITEMS 1000
#define PROGRAMS 40

static void count_one(void *context, size_t index) {
    ((int *)context)[index]++;
}

static void every_index_is_worked_once(void) {
    static int worked[ITEMS];
    cli_for_each(ITEMS, 8, count_one, worked);
    size_t once = 0;
    for (size_t index = 0; index < ITEMS; index++) {
        once += worked[index] == 1;
    }
    CHECK(once == ITEMS);
}

static void more_workers_than_items_is_fine(void) {
    int worked[2] = {0, 0};
    cli_for_each(2, 64, count_one, worked);
    CHECK(worked[0] == 1 && worked[1] == 1);
    cli_for_each(2, 0, count_one, worked);
    CHECK(worked[0] == 2 && worked[1] == 2);
}

static void nothing_is_worked_for_no_items(void) {
    int worked = 0;
    cli_for_each(0, 8, count_one, &worked);
    CHECK(worked == 0);
}

static void ask_git_its_version(void *context, size_t index) {
    const char *arguments[] = {"--version", NULL};
    naula_run_result result;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_git_run(NULL, arguments, NULL, 0, &result, &refusal) == NAULA_OK) {
        ((int *)context)[index] = result.exit_code == 0 && strncmp(result.output, "git version", 11) == 0;
        naula_run_result_release(&result);
    }
}

static void many_programs_run_at_once(void) {
    int answered[PROGRAMS] = {0};
    cli_for_each(PROGRAMS, 12, ask_git_its_version, answered);
    for (size_t index = 0; index < PROGRAMS; index++) {
        CHECK(answered[index]);
    }
}

int main(void) {
    CHECK(cli_worker_count() >= 1 && cli_worker_count() <= 64);
    every_index_is_worked_once();
    more_workers_than_items_is_fine();
    nothing_is_worked_for_no_items();
    many_programs_run_at_once();
    return check_summary("parallel_test");
}
