#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "cli.h"
#include "naula/memory.h"

#define WORKING_BRANCH "development"

static const char *const BEHIND_FIX =
    "move to the standard's current version and declare it, or write \"pinned\": \"<task id>\" on the entry naming "
    "the task that does";
static const char *const BELOW_OLDEST_FIX =
    "migrate to a version the standard still accepts and declare it: \"pinned\" does not hold a version below its "
    "oldest";
static const char *const AHEAD_FIX = "declare the version the implementation follows, which the standard must have";
static const char *const NO_STANDARD_FIX =
    "name the repo that owns the standard, or declare \"standard\" in that repo's repo.json";
static const char *const UNHEARD_FIX = "run the check again once its homes answer";

/**
 * @implNote Behind is an error only on a push to the working branch, so nothing reaches the default branch behind
 * its standard; a pin naming its task is noted everywhere, so a held-back pin never fails.
 */
static check_level behind_level(const check_run *run, const char *pinned) {
    const char *branch = check_pushed_branch(run);
    int on_working_branch = branch != NULL && strcmp(branch, WORKING_BRANCH) == 0;
    return pinned == NULL && on_working_branch ? CHECK_ERROR : CHECK_NOTE;
}

static void held_by(char *text, size_t capacity, const char *pinned) {
    if (pinned == NULL) {
        text[0] = '\0';
    } else {
        snprintf(text, capacity, "; held back by task %s", pinned);
    }
}

static void judge_implementation(check_run *run, size_t index, const naula_implementation *entry,
                                 const naula_standard *standard) {
    const char *id = entry->reference.id;
    if (standard == NULL) {
        check_add(&run->findings, CHECK_ERROR, "standard-unsupported", NO_STANDARD_FIX,
                  "implements[%zu] names %s, which declares no standard at its tip", index, id);
    } else if (entry->version > standard->version) {
        check_add(&run->findings, CHECK_ERROR, "standard-unsupported", AHEAD_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32
                  ", above the standard: its current version is %" PRIu32,
                  index, id, entry->version, standard->version);
    } else if (entry->version < standard->oldest) {
        check_add(&run->findings, CHECK_ERROR, "standard-unsupported", BELOW_OLDEST_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32 ", and the oldest accepted is %" PRIu32
                  " (the current version is %" PRIu32 ")",
                  index, id, entry->version, standard->oldest, standard->version);
    } else if (entry->version < standard->version) {
        char held[128];
        held_by(held, sizeof held, entry->pinned);
        check_add(&run->findings, behind_level(run, entry->pinned), "standard-behind", BEHIND_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32 ", and the standard's current version is %" PRIu32
                  "%s",
                  index, id, entry->version, standard->version, held);
    }
}

static void report_unread(check_run *run, size_t index, const char *id, naula_status status,
                          const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        run->findings.out_of_memory = 1;
    } else if (status == NAULA_OK || check_is_unheard(status)) {
        check_add(&run->findings, CHECK_WARNING, "standard-unverifiable", UNHEARD_FIX,
                  "implements[%zu] (%s): the standard its repo declares could not be read: %s", index, id,
                  status == NAULA_OK ? "answered only from the cache" : refusal->detail);
    } else {
        check_add(&run->findings, CHECK_ERROR, "standard-unresolved", refusal->fix, "implements[%zu] (%s): %s: %s",
                  index, id, refusal->code, refusal->detail);
    }
}

void check_implementations(check_run *run, cli_context *context) {
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(&run->file, &count);
    for (size_t index = 0; index < count; index++) {
        naula_resolution resolution;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = cli_resolve(context, &entries[index].reference, &resolution, &refusal);
        if (status == NAULA_OK && resolution.state == NAULA_CURRENT) {
            judge_implementation(run, index, &entries[index], naula_repo_file_standard(&resolution.file));
        } else {
            report_unread(run, index, entries[index].reference.id, status, &refusal);
        }
        naula_resolution_release(&resolution);
    }
}

/** The standard version the repo.json at `commit` states, 0 where that commit carries none naula reads. */
static naula_status pinned_version(cli_context *context, const naula_resolution *resolution, const char *commit,
                                   uint32_t *version, naula_refusal *refusal) {
    *version = 0;
    size_t serving = cli_serving_home(resolution);
    if (serving == resolution->home_count) {
        naula_refuse(refusal, "home-unheard", UNHEARD_FIX, "no admitted home serves its true tip");
        return NAULA_UNREACHABLE;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = cli_read_home_file(context, &resolution->homes[serving], commit, &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        return status;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_refusal ignored = cli_fresh_refusal();
    status = naula_repo_file_parse(bytes, length, &file, &ignored);
    naula_memory_release(bytes);
    if (status == NAULA_OK) {
        const naula_standard *standard = naula_repo_file_standard(&file);
        *version = standard == NULL ? 0 : standard->version;
        naula_repo_file_release(&file);
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static void report_pin_unread(check_run *run, size_t index, const naula_dependency *dependency, naula_status status,
                              const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        run->findings.out_of_memory = 1;
        return;
    }
    check_add(&run->findings, CHECK_WARNING, "standard-unverifiable", UNHEARD_FIX,
              "dependencies[%zu] (%s): the standard version its pinned commit states could not be read: %s: %s", index,
              cli_dependency_label(dependency), refusal->code, refusal->detail);
}

void check_dependency_standard(check_run *run, cli_context *context, size_t index,
                               const naula_resolution *resolution) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    const naula_standard *current = naula_repo_file_standard(&resolution->file);
    int pinned_at_tip = strcmp(dependency->commit, resolution->true_tip) == 0;
    if (resolution->state != NAULA_CURRENT || current == NULL || pinned_at_tip) {
        return;
    }
    uint32_t version = 0;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = pinned_version(context, resolution, dependency->commit, &version, &refusal);
    if (status != NAULA_OK) {
        report_pin_unread(run, index, dependency, status, &refusal);
        return;
    }
    if (version >= current->version) {
        return;
    }
    const char *pinned = naula_dependency_pinned(dependency);
    char held[128];
    held_by(held, sizeof held, pinned);
    char stated[48] = "no version";
    if (version > 0) {
        snprintf(stated, sizeof stated, "version %" PRIu32, version);
    }
    check_add(&run->findings, behind_level(run, pinned), "standard-behind", BEHIND_FIX,
              "dependencies[%zu] (%s) is pinned at %s, whose repo.json states %s of the standard it declares, and the "
              "current version is %" PRIu32 "%s",
              index, cli_dependency_label(dependency), dependency->commit, stated, current->version, held);
}
