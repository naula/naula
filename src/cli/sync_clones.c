#include <inttypes.h>
#include <stdio.h>

#include "naula/memory.h"
#include "sync_internal.h"

#define KILOBYTE 1000.0
#define NAMED_FROM_BYTES INT64_C(1000000000)
#define SIZE_TEXT_LENGTH 32

/** The size in the largest unit that leaves at least one of it, as `3.2 GB`. */
static void write_size(int64_t bytes, char text[SIZE_TEXT_LENGTH]) {
    static const char *const units[] = {"KB", "MB", "GB", "TB"};
    double size = (double)bytes / KILOBYTE;
    size_t unit = 0;
    while (size >= KILOBYTE && unit + 1 < sizeof units / sizeof units[0]) {
        size /= KILOBYTE;
        unit++;
    }
    snprintf(text, SIZE_TEXT_LENGTH, "%.1f %s", size, units[unit]);
}

/** What the clones of a run weigh as their hosts state it, `large` a line for each that is worth a name. */
typedef struct clone_weight {
    size_t count;
    size_t unstated;
    int64_t bytes;
    cli_paths large;
} clone_weight;

static naula_status name_large(clone_weight *weight, const char *name, int64_t bytes) {
    char size[SIZE_TEXT_LENGTH];
    write_size(bytes, size);
    char *line = cli_format("  %s is %s", name, size);
    naula_status status = line == NULL ? NAULA_OUT_OF_MEMORY : cli_paths_add(&weight->large, line);
    naula_memory_release(line);
    return status;
}

static naula_status size_of(const sync_model *model, const sync_repo *repo, int64_t *bytes, int *is_stated) {
    sync_facts facts;
    naula_status status = sync_facts_of(model, repo, &facts);
    *is_stated = status == NAULA_OK &&
                 naula_repository_fact_state(&facts.repository, NAULA_FACT_SIZE_BYTES) == NAULA_FACT_STATED;
    *bytes = *is_stated ? facts.repository.size_bytes : 0;
    sync_facts_release(&facts);
    return status;
}

static naula_status weigh(const sync_model *model, char *const *checkouts, clone_weight *weight) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        int64_t bytes = 0;
        int is_stated = 0;
        if (checkouts[index] == NULL) {
            continue;
        }
        status = size_of(model, &model->repos[index], &bytes, &is_stated);
        weight->count++;
        weight->unstated += !is_stated;
        weight->bytes += bytes;
        if (status == NAULA_OK && bytes > NAMED_FROM_BYTES) {
            status = name_large(weight, model->repos[index].layout.name, bytes);
        }
    }
    return status;
}

static void say_weight(const clone_weight *weight, int is_dry) {
    char size[SIZE_TEXT_LENGTH];
    char unstated[64] = "";
    write_size(weight->bytes, size);
    if (weight->unstated > 0) {
        snprintf(unstated, sizeof unstated, ", without %zu whose size no host states", weight->unstated);
    }
    cli_print_plain_lines_format(stdout, "%s %zu repo%s in all, %s as their hosts state it%s\n",
                                 is_dry ? "would clone" : "cloning", weight->count, weight->count == 1 ? "" : "s", size,
                                 unstated);
    for (size_t index = 0; index < weight->large.count; index++) {
        cli_print_plain_lines_format(stdout, "%s\n", weight->large.items[index]);
    }
}

naula_status sync_say_clones(const sync_model *model, char *const *checkouts, int is_dry) {
    clone_weight weight = {0, 0, 0, {NULL, 0}};
    naula_status status = weigh(model, checkouts, &weight);
    if (status == NAULA_OK && weight.count > 0) {
        say_weight(&weight, is_dry);
    }
    cli_paths_release(&weight.large);
    return status;
}
