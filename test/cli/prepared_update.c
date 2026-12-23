#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chain_prepare.h"
#include "naula/json.h"
#include "naula/memory.h"

#define PIN_LIMIT 8
#define COMMAND_LIMIT 20

/** What to do at one point of the preparation: run a program, or end as a process that is killed would. */
typedef struct interruption {
    const char *point;
    const char *command[COMMAND_LIMIT + 1];
    int is_repeated;
    int is_done;
} interruption;

static const char *const point_names[] = {"committed", "pushing", "pushed"};

static void interrupt(interruption *what, const char *point) {
    if (what->point == NULL || strcmp(what->point, point) != 0 || (what->is_done && !what->is_repeated)) {
        return;
    }
    what->is_done = 1;
    if (strcmp(what->command[0], "die") == 0) {
        _Exit(70);
    }
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    if (naula_run(what->command, NULL, NULL, &result, &refusal) != NAULA_OK || result.exit_code != 0) {
        fprintf(stderr, "what happens at %s failed: %s %s\n", point, refusal.detail,
                result.error == NULL ? "" : result.error);
        _Exit(3);
    }
    naula_run_result_release(&result);
}

static void at_point(chain_test_point point, void *context) {
    interrupt(context, point_names[point]);
}

/** Reads `--at <point> <command>... --` or `--each <point> <command>... --`, answering the word after it. */
static int read_interruption(int count, char **values, int at, interruption *what) {
    if (at + 2 < count && (strcmp(values[at], "--at") == 0 || strcmp(values[at], "--each") == 0)) {
        what->is_repeated = strcmp(values[at], "--each") == 0;
        what->point = values[at + 1];
        size_t length = 0;
        for (at += 2; at < count && strcmp(values[at], "--") != 0 && length < COMMAND_LIMIT; at++) {
            what->command[length++] = values[at];
        }
        at++;
    }
    return at;
}

static const char *shown(const char *text) {
    return text == NULL || text[0] == '\0' ? "-" : text;
}

static void print(const chain_update *update) {
    static const char *const words[] = {"unprepared", "nothing", "ready", "taken-up", "foreign"};
    printf("%s\nbranch %s\ncommit %s\nstart %s\nworking %s\nhome %s\nclone %s\nurl %s\nbeside %d\n", words[update->prepared],
           shown(update->branch), shown(update->commit), shown(update->start), shown(update->working_branch),
           shown(update->home), shown(update->clone), shown(update->branch_url), update->has_pin_beside);
}

/** Reads every dependency as the plan does before anything lands, so what was read may be older than what is there. */
static void read_dependencies(cli_context *context, const naula_repo_file *file) {
    for (size_t index = 0; index < file->dependency_count; index++) {
        naula_resolution resolution;
        naula_refusal ignored = cli_fresh_refusal();
        cli_resolve_trusting(context, &file->dependencies[index].reference, file->dependencies[index].commit, &resolution,
                             &ignored);
        naula_resolution_release(&resolution);
    }
}

static naula_status prepare(cli_context *context, const char *id, const char *place, const chain_pin *pins, size_t count,
                            interruption *what, naula_refusal *refusal) {
    naula_reference reference;
    chain_repo repo;
    chain_update update;
    memset(&repo, 0, sizeof repo);
    memset(&update, 0, sizeof update);
    repo.id = (char *)id;
    naula_status status = cli_reference_from_arguments(context, id, &place, 1, &reference, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = cli_resolve(context, &reference, &repo.resolution, refusal);
    if (status == NAULA_OK) {
        read_dependencies(context, &repo.resolution.file);
        interrupt(what, "resolved");
        chain_prepare_test_hook(at_point, what);
        status = chain_prepare(context, &repo, pins, count, &update, refusal);
        chain_prepare_test_hook(NULL, NULL);
    }
    if (status == NAULA_OK) {
        print(&update);
    }
    chain_update_release(&update);
    naula_resolution_release(&repo.resolution);
    cli_reference_release(&reference);
    return status;
}

/**
 * Prepares the update of one repo as a landing does, so a test sees what it leaves on the forge, what it says and what a
 * second process finds after it: `<id> <place> [--at <point> <command>... --] [<id of a pin> <commit>]...`.
 */
int main(int count, char **values) {
    chain_pin pins[PIN_LIMIT];
    size_t pin_count = 0;
    interruption what;
    naula_json_use_allocator();
    memset(&what, 0, sizeof what);
    if (count < 3) {
        fputs("usage: prepared_update <id> <place> [--at <point> <command>... --] [<id> <commit>]...\n", stderr);
        return 2;
    }
    for (int at = read_interruption(count, values, 3, &what); at + 1 < count && pin_count < PIN_LIMIT; at += 2) {
        pins[pin_count++] = (chain_pin){values[at], values[at + 1]};
    }
    cli_arguments arguments;
    cli_context context;
    naula_refusal refusal = cli_fresh_refusal();
    memset(&arguments, 0, sizeof arguments);
    naula_status status = cli_context_open(&arguments, &context, &refusal);
    if (status == NAULA_OK) {
        status = prepare(&context, values[1], values[2], pins, pin_count, &what, &refusal);
        cli_context_close(&context);
    }
    return status == NAULA_OK ? 0 : cli_refused(status, &refusal);
}
