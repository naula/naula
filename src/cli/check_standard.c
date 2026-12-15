#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "cli.h"
#include "naula/memory.h"

static const char *const BEHIND_FIX =
    "move to the standard's current version and declare it, or write \"pinned\": \"<task id>\" on the entry naming "
    "the task that does";
static const char *const BELOW_OLDEST_FIX =
    "migrate to a version the standard still accepts and declare it: an implementation is never pinned below the "
    "oldest";
static const char *const PIN_BELOW_OLDEST_FIX =
    "move the pin to a commit the standard still accepts, or write \"pinned\": \"<task id>\" naming the task that "
    "migrates, archives or deletes this repo";
static const char *const AHEAD_FIX = "declare the version the implementation follows, which the standard must have";
static const char *const NO_STANDARD_FIX =
    "name a standard the repo owns, or declare it in that repo's \"standards\"";
static const char *const UNHEARD_FIX = "run the check again once its homes answer";
static const char *const PIN_LOWERED_FIX =
    "restore the standard's version at its tip: a version only rises, and its own check refuses a change lowering it";
static const char *const DROPPED_FIX =
    "keep the standard in \"standards\": every implementation names it, and would lose the version it follows";
static const char *const LOWERED_FIX =
    "keep the version: a standard's version only rises, and a change implementations must follow raises it";

/** A commit's repo.json, holding no standards where it has none or none could be read, or why it could not be read. */
typedef struct pin_read {
    naula_status status;
    naula_repo_file file;
    naula_refusal refusal;
} pin_read;

static void start_pin_read(pin_read *read) {
    read->status = NAULA_OK;
    memset(&read->file, 0, sizeof read->file);
    read->file.size = sizeof read->file;
    read->refusal = cli_fresh_refusal();
}

static const naula_owned_standard *owned_named(const naula_repo_file *file, const char *name) {
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(file, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(standards[index].name, name) == 0) {
            return &standards[index];
        }
    }
    return NULL;
}

static uint32_t version_named(const naula_repo_file *file, const char *name) {
    const naula_owned_standard *standard = owned_named(file, name);
    return standard == NULL ? 0 : standard->version;
}

/**
 * @implNote Behind is an error only on a push to the working branch, so nothing reaches the default branch behind
 * its standard; a pin naming its task is noted everywhere, so a held-back pin never fails.
 */
static check_level held_level(const check_standard_scope *scope, const char *pinned) {
    return pinned == NULL && scope->on_working_branch(scope->decider) ? CHECK_ERROR : CHECK_NOTE;
}

/** An implementation the gate cannot prove current fails where behind fails; anywhere else it is warned. */
static check_level unproven_level(const check_standard_scope *scope) {
    return scope->on_working_branch(scope->decider) ? CHECK_ERROR : CHECK_WARNING;
}

static void held_by(char *text, size_t capacity, const char *pinned) {
    if (pinned == NULL) {
        text[0] = '\0';
    } else {
        snprintf(text, capacity, "; held back by task %s", pinned);
    }
}

/** Whether every home the resolution knows was heard serving its true tip, so the standard read there is current. */
static int heard_in_full(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (strcmp(resolution->verdicts[index].code, "home-unheard") == 0) {
            return 0;
        }
    }
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (!cli_serves_true_tip(resolution, index)) {
            return 0;
        }
    }
    return 1;
}

static void judge_implemented(const check_standard_scope *scope, size_t index, const char *id,
                              const naula_implemented_standard *item, const naula_owned_standard *standard) {
    const char *name = item->name;
    if (standard == NULL) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", NO_STANDARD_FIX,
                  "implements[%zu] (%s) names %s, which declares no standard \"%s\" at its tip", index, id, id, name);
    } else if (item->version > standard->version) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", AHEAD_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32
                  " of %s, above the standard: its current version is %" PRIu32,
                  index, id, item->version, name, standard->version);
    } else if (item->version < standard->oldest) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", BELOW_OLDEST_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32 " of %s, and the oldest accepted is %" PRIu32
                  " (the current version is %" PRIu32 ")",
                  index, id, item->version, name, standard->oldest, standard->version);
    } else if (item->version < standard->version) {
        char held[128];
        held_by(held, sizeof held, item->pinned);
        check_add(scope->findings, held_level(scope, item->pinned), "standard-behind", BEHIND_FIX,
                  "implements[%zu] (%s) implements version %" PRIu32 " of %s, and the standard's current version is "
                  "%" PRIu32 "%s",
                  index, id, item->version, name, standard->version, held);
    }
}

/** A waived item states no version to judge. */
static void judge_implementation(const check_standard_scope *scope, size_t index, const naula_implementation *entry,
                                 const naula_repo_file *tip) {
    for (size_t item = 0; item < entry->standard_count; item++) {
        const naula_implemented_standard *implemented = &entry->standards[item];
        if (implemented->waived == NULL) {
            judge_implemented(scope, index, entry->reference.id, implemented, owned_named(tip, implemented->name));
        }
    }
}

static void report_unread(const check_standard_scope *scope, size_t index, const char *id, naula_status status,
                          const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        scope->findings->out_of_memory = 1;
    } else if (status == NAULA_OK || check_is_unheard(status)) {
        check_add(scope->findings, unproven_level(scope), "standard-unverifiable", UNHEARD_FIX,
                  "implements[%zu] (%s): the standard its repo declares could not be read: %s", index, id,
                  status == NAULA_OK ? "answered only from the cache" : refusal->detail);
    } else {
        check_add(scope->findings, CHECK_ERROR, "standard-unresolved", refusal->fix, "implements[%zu] (%s): %s: %s",
                  index, id, refusal->code, refusal->detail);
    }
}

static void judge_resolved_implementation(const check_standard_scope *scope, size_t index,
                                          const naula_implementation *entry, const naula_resolution *resolution) {
    char label[48];
    snprintf(label, sizeof label, "implements[%zu]", index);
    check_at_narrow(scope->findings, label, entry->reference.id, &entry->reference, resolution);
    if (!heard_in_full(resolution)) {
        check_add(scope->findings, unproven_level(scope), "standard-unverifiable", UNHEARD_FIX,
                  "implements[%zu] (%s): not every home of the standard was heard serving its true tip, so the "
                  "version read there may not be its current one",
                  index, entry->reference.id);
    }
    judge_implementation(scope, index, entry, &resolution->file);
}

void check_implementations(const check_standard_scope *scope, const naula_repo_file *file) {
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &count);
    for (size_t index = 0; index < count; index++) {
        naula_resolution resolution;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = cli_resolve(scope->context, &entries[index].reference, &resolution, &refusal);
        if (status == NAULA_OK && resolution.state == NAULA_CURRENT) {
            judge_resolved_implementation(scope, index, &entries[index], &resolution);
        } else {
            report_unread(scope, index, entries[index].reference.id, status, &refusal);
        }
        naula_resolution_release(&resolution);
    }
}

static void standards_in(const uint8_t *bytes, size_t length, pin_read *read) {
    naula_refusal ignored = cli_fresh_refusal();
    naula_status parsed = naula_repo_file_parse(bytes, length, &read->file, &ignored);
    read->status = parsed == NAULA_OUT_OF_MEMORY ? parsed : NAULA_OK;
}

/** Reads `commit`'s repo.json through git, fetching the commit from `url` into `repository` when it lacks it. */
static void read_through_git(const char *repository, const char *url, const char *commit, pin_read *read) {
    naula_repo_file_release(&read->file);
    read->status = NAULA_OK;
    if (!check_git_has_commit(repository, commit)) {
        read->status = check_git_fetch_commit(repository, url, commit, &read->refusal);
        if (read->status != NAULA_OK) {
            return;
        }
    }
    check_git_file_at(repository, commit, &read->file);
}

static const char *fetchable_url(const naula_resolution *resolution, size_t index) {
    if (resolution->homes[index].kind == NAULA_HOME_URL) {
        return resolution->homes[index].url;
    }
    return resolution->repositories[index].clone_url;
}

/** With no provider home serving the true tip, the pinned commit is fetched through git from any home with a url. */
static void read_from_any_home(const check_standard_scope *scope, const naula_resolution *resolution,
                               const char *commit, pin_read *read) {
    read->status = NAULA_UNREACHABLE;
    naula_refuse(&read->refusal, "home-unheard", UNHEARD_FIX, "no home of the standard serves a url git can fetch");
    for (size_t index = 0; index < resolution->home_count && read->status != NAULA_OK; index++) {
        const char *url = fetchable_url(resolution, index);
        if (url != NULL) {
            read->refusal = cli_fresh_refusal();
            read_through_git(scope->repository, url, commit, read);
        }
    }
}

static void read_pin(const check_standard_scope *scope, const naula_resolution *resolution, const char *commit,
                     pin_read *read) {
    start_pin_read(read);
    size_t serving = cli_serving_home(resolution);
    if (serving == resolution->home_count || resolution->homes[serving].kind != NAULA_HOME_PROVIDER) {
        read_from_any_home(scope, resolution, commit, read);
        return;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    read->status = cli_read_home_file(scope->context, &resolution->homes[serving], commit, &bytes, &length,
                                      &read->refusal);
    if (read->status == NAULA_NOT_FOUND) {
        read->status = NAULA_OK;
    } else if (read->status == NAULA_OK) {
        standards_in(bytes, length, read);
    }
    naula_memory_release(bytes);
}

static void report_pin_unread(const check_standard_scope *scope, size_t index, const naula_dependency *dependency,
                              const pin_read *read) {
    const char *label = cli_dependency_label(dependency);
    if (read->status == NAULA_OUT_OF_MEMORY) {
        scope->findings->out_of_memory = 1;
    } else if (check_is_unheard(read->status)) {
        check_add(scope->findings, CHECK_WARNING, "standard-unverifiable", UNHEARD_FIX,
                  "dependencies[%zu] (%s): the standard version its pinned commit states could not be read: %s: %s",
                  index, label, read->refusal.code, read->refusal.detail);
    } else {
        check_add(scope->findings, CHECK_ERROR, "standard-unresolved", read->refusal.fix,
                  "dependencies[%zu] (%s): the repo.json at its pinned commit could not be read: %s: %s", index,
                  label, read->refusal.code, read->refusal.detail);
    }
}

static void judge_pin_below(const check_standard_scope *scope, size_t index, const naula_dependency *dependency,
                            uint32_t version, const naula_owned_standard *current) {
    const char *pinned = naula_dependency_pinned(dependency);
    char held[128];
    held_by(held, sizeof held, pinned);
    const char *label = cli_dependency_label(dependency);
    if (version > 0 && version < current->oldest) {
        check_add(scope->findings, pinned == NULL ? CHECK_ERROR : CHECK_NOTE, "standard-unsupported",
                  PIN_BELOW_OLDEST_FIX,
                  "dependencies[%zu] (%s) is pinned at %s, whose repo.json states version %" PRIu32
                  " of its standard %s, and the oldest accepted is %" PRIu32 " (the current version is %" PRIu32 ")%s",
                  index, label, dependency->commit, version, current->name, current->oldest, current->version, held);
        return;
    }
    char stated[48] = "no version";
    if (version > 0) {
        snprintf(stated, sizeof stated, "version %" PRIu32, version);
    }
    check_add(scope->findings, held_level(scope, pinned), "standard-behind", BEHIND_FIX,
              "dependencies[%zu] (%s) is pinned at %s, whose repo.json states %s of its standard %s, and the current "
              "version is %" PRIu32 "%s",
              index, label, dependency->commit, stated, current->name, current->version, held);
}

/**
 * @implNote A pin at a commit stating no standard counts as behind rather than unsupported, so the wave that adds a
 * standard's declaration fails only on the working branch until every pin moves with it. A pin above the tip proves
 * the standard was lowered outside its own gate, the one place an implementation can see that.
 */
static void judge_pin(const check_standard_scope *scope, size_t index, const naula_dependency *dependency,
                      uint32_t version, const naula_owned_standard *current) {
    if (version > current->version) {
        check_add(scope->findings, CHECK_ERROR, "standard-lowered", PIN_LOWERED_FIX,
                  "dependencies[%zu] (%s) is pinned at %s, whose repo.json states version %" PRIu32
                  " of the standard %s, above version %" PRIu32 " its tip states: the standard was lowered",
                  index, cli_dependency_label(dependency), dependency->commit, version, current->name,
                  current->version);
    } else if (version < current->version) {
        judge_pin_below(scope, index, dependency, version, current);
    }
}

/** Each standard the tip owns, judged against the version of the same name the pinned commit states. */
static void judge_pins(const check_standard_scope *scope, size_t index, const naula_dependency *dependency,
                       const naula_repo_file *pinned, const naula_repo_file *tip) {
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(tip, &count);
    for (size_t standard = 0; standard < count; standard++) {
        judge_pin(scope, index, dependency, version_named(pinned, standards[standard].name), &standards[standard]);
    }
}

void check_dependency_standard(const check_standard_scope *scope, const naula_dependency *dependency, size_t index,
                               const naula_resolution *resolution) {
    if (resolution->state != NAULA_CURRENT) {
        check_add(scope->findings, CHECK_WARNING, "standard-unverifiable", UNHEARD_FIX,
                  "dependencies[%zu] (%s) answered only from the cache, so whether it is pinned behind a standard is "
                  "unknown",
                  index, cli_dependency_label(dependency));
        return;
    }
    size_t owned = 0;
    if (naula_repo_file_standards(&resolution->file, &owned) == NULL) {
        return;
    }
    if (!heard_in_full(resolution)) {
        check_add(scope->findings, CHECK_WARNING, "standard-unverifiable", UNHEARD_FIX,
                  "dependencies[%zu] (%s): not every home of the standard was heard serving its true tip, so the "
                  "version read there may not be its current one",
                  index, cli_dependency_label(dependency));
    }
    if (strcmp(dependency->commit, resolution->true_tip) == 0) {
        return;
    }
    pin_read read;
    read_pin(scope, resolution, dependency->commit, &read);
    if (read.status != NAULA_OK) {
        report_pin_unread(scope, index, dependency, &read);
    } else {
        judge_pins(scope, index, dependency, &read.file, &resolution->file);
    }
    naula_repo_file_release(&read.file);
}

/** The tip of a url's working branch: `development` where it has one, else the branch its HEAD names. */
static naula_status url_working_tip(const char *url, char tip[65], naula_refusal *refusal) {
    naula_status status = cli_remote_tip(url, "development", tip, refusal);
    if (status == NAULA_OK) {
        return status;
    }
    *refusal = cli_fresh_refusal();
    return cli_remote_tip(url, NULL, tip, refusal);
}

static void judge_url_pin(const check_standard_scope *scope, const naula_dependency *dependency, size_t index,
                          const naula_repo_file *tip) {
    pin_read read;
    start_pin_read(&read);
    read_through_git(scope->repository, dependency->reference.url, dependency->commit, &read);
    if (read.status != NAULA_OK) {
        read.status = read.status == NAULA_OUT_OF_MEMORY ? NAULA_OUT_OF_MEMORY : NAULA_UNREACHABLE;
        report_pin_unread(scope, index, dependency, &read);
    } else {
        judge_pins(scope, index, dependency, &read.file, tip);
    }
    naula_repo_file_release(&read.file);
}

void check_url_dependency_standard(const check_standard_scope *scope, const naula_dependency *dependency,
                                   size_t index) {
    const char *url = dependency->reference.url;
    pin_read tip_read;
    start_pin_read(&tip_read);
    char tip[65];
    tip_read.status = url_working_tip(url, tip, &tip_read.refusal);
    if (tip_read.status == NAULA_OK) {
        read_through_git(scope->repository, url, tip, &tip_read);
    }
    size_t owned = 0;
    if (tip_read.status != NAULA_OK) {
        tip_read.status = tip_read.status == NAULA_OUT_OF_MEMORY ? NAULA_OUT_OF_MEMORY : NAULA_UNREACHABLE;
        report_pin_unread(scope, index, dependency, &tip_read);
    } else if (naula_repo_file_standards(&tip_read.file, &owned) != NULL && strcmp(tip, dependency->commit) != 0) {
        judge_url_pin(scope, dependency, index, &tip_read.file);
    }
    naula_repo_file_release(&tip_read.file);
}

void check_dependency_standards(const check_standard_scope *scope, const naula_repo_file *file) {
    for (size_t index = 0; index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        if (dependency->reference.id == NULL) {
            check_url_dependency_standard(scope, dependency, index);
            continue;
        }
        naula_resolution resolution;
        naula_refusal refusal = cli_fresh_refusal();
        if (cli_resolve(scope->context, &dependency->reference, &resolution, &refusal) == NAULA_OK) {
            check_dependency_standard(scope, dependency, index, &resolution);
        }
        naula_resolution_release(&resolution);
    }
}

static void judge_standard_change(const naula_owned_standard *before, const naula_owned_standard *after,
                                  check_findings *findings) {
    if (after == NULL) {
        check_add(findings, CHECK_ERROR, "standard-dropped", DROPPED_FIX,
                  "the change drops the standard %s this repo declared at version %" PRIu32, before->name,
                  before->version);
        return;
    }
    if (after->version < before->version) {
        check_add(findings, CHECK_ERROR, "standard-lowered", LOWERED_FIX,
                  "the change lowers the standard %s's version from %" PRIu32 " to %" PRIu32, before->name,
                  before->version, after->version);
    }
    if (after->oldest > before->oldest) {
        check_add(findings, CHECK_NOTE, "standard-window-closed", NULL,
                  "the change raises the standard %s's oldest accepted version from %" PRIu32 " to %" PRIu32
                  ", which closes the migration window: an implementation below version %" PRIu32 " is now refused",
                  before->name, before->oldest, after->oldest, after->oldest);
    }
}

void check_standard_change(const naula_repo_file *base, const naula_repo_file *change, check_findings *findings) {
    size_t count = 0;
    const naula_owned_standard *before = naula_repo_file_standards(base, &count);
    for (size_t index = 0; index < count; index++) {
        judge_standard_change(&before[index], owned_named(change, before[index].name), findings);
    }
}
