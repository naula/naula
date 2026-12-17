#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "cli.h"
#include "naula/memory.h"
#include "resolve_internal.h"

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
static const char *const HIDDEN_FIX =
    "give a credential that can read the repo, or, if the repo is gone, correct its `at` or remove the entry naming it";
static const char *const PIN_LOWERED_FIX =
    "restore the standard's version at its tip: a version only rises, and its own check refuses a change lowering it";
static const char *const DROPPED_FIX =
    "keep the standard in \"standards\": every implementation names it, and would lose the version it follows";
static const char *const LOWERED_FIX =
    "keep the version: a standard's version only rises, and a change implementations must follow raises it";
static const char *const RETIRED_FIX =
    "move to the standard that replaces it and delete this item: a retired standard is implemented by no repo";
static const char *const MISSING_FIX =
    "name it under the implements entry of that repo, with the version followed, or with \"waived\": \"<reason>\" "
    "where it does not fit this repo";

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

static void judge_version(const check_standard_scope *scope, size_t index, const char *id,
                          const naula_implemented_standard *item, const naula_owned_standard *standard) {
    const char *name = item->name;
    if (item->version > standard->version) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", AHEAD_FIX,
                  "implements[%zu] implements version %" PRIu32 " of %s %s, above the standard: its current version "
                  "is %" PRIu32,
                  index, item->version, id, name, standard->version);
    } else if (item->version < standard->oldest) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", BELOW_OLDEST_FIX,
                  "implements[%zu] implements version %" PRIu32 " of %s %s, and the oldest accepted is %" PRIu32
                  " (the current version is %" PRIu32 ")",
                  index, item->version, id, name, standard->oldest, standard->version);
    } else if (item->version < standard->version) {
        char held[128];
        held_by(held, sizeof held, item->pinned);
        check_add(scope->findings, held_level(scope, item->pinned), "standard-behind", BEHIND_FIX,
                  "implements[%zu] implements version %" PRIu32 " of %s %s, and the standard's current version is "
                  "%" PRIu32 "%s",
                  index, item->version, id, name, standard->version, held);
    }
}

static int is_own(const check_standard_scope *scope, const char *id) {
    return strcmp(id, scope->own_id) == 0;
}

/** A waived item states no version to judge, so only its name is, and the waiver is noted on every run. */
static void judge_implemented(const check_standard_scope *scope, size_t index, const char *id,
                              const naula_implemented_standard *item, const naula_owned_standard *standard) {
    if (standard == NULL) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", NO_STANDARD_FIX,
                  "implements[%zu] names %s %s, and %s declares no standard \"%s\"%s", index, id, item->name,
                  is_own(scope, id) ? "this change" : "that repo", item->name, is_own(scope, id) ? "" : " at its tip");
    } else if (standard->retired != NULL) {
        check_add(scope->findings, CHECK_ERROR, "standard-unsupported", RETIRED_FIX,
                  "implements[%zu] names %s %s, which that repo retires by task %s", index, id, item->name,
                  standard->retired);
    } else if (item->waived != NULL) {
        check_add(scope->findings, CHECK_NOTE, "standard-waived", NULL, "implements[%zu] waives %s %s: %s", index, id,
                  item->name, item->waived);
    } else {
        judge_version(scope, index, id, item, standard);
    }
}

static void judge_implementation(const check_standard_scope *scope, size_t index, const naula_implementation *entry,
                                 const naula_repo_file *tip) {
    for (size_t item = 0; item < entry->standard_count; item++) {
        const naula_implemented_standard *implemented = &entry->standards[item];
        judge_implemented(scope, index, entry->reference.id, implemented, owned_named(tip, implemented->name));
    }
}

static int has_hidden_home(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (resolution->verdicts[index].hidden) {
            return 1;
        }
    }
    return 0;
}

static int has_spent_home(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (resolution->verdicts[index].spent) {
            return 1;
        }
    }
    return 0;
}

/** Whether homes that did answer contradict each other, which no home left unread explains. */
static int is_contradicted(const naula_refusal *refusal) {
    return strcmp(refusal->code, "id-contested") == 0 || strcmp(refusal->code, "history-rewritten") == 0;
}

/** Whether asking again later may read the standards: a home was not heard, or its host's request budget is spent. */
static int is_unheard_for_now(naula_status status, const naula_resolution *resolution, const naula_refusal *refusal) {
    return check_is_unheard(status) || (has_spent_home(resolution) && !is_contradicted(refusal));
}

static int is_hidden_from_credential(naula_status status, const naula_resolution *resolution,
                                     const naula_refusal *refusal) {
    return has_hidden_home(resolution) && !is_unheard_for_now(status, resolution, refusal) && !is_contradicted(refusal);
}

/** `subject` names what the standards were read for, `implements[0] (git:...)` or the org's requirement. */
static void report_unread(const check_standard_scope *scope, const char *subject, naula_status status,
                          const naula_resolution *resolution, const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        scope->findings->out_of_memory = 1;
    } else if (is_hidden_from_credential(status, resolution, refusal)) {
        check_add(scope->findings, unproven_level(scope), "standard-unverifiable", HIDDEN_FIX,
                  "%s: the standards its repo declares could not be read: the repo is gone, or this credential cannot "
                  "read it: %s",
                  subject, status == NAULA_OK ? "answered only from the cache" : refusal->detail);
    } else if (status == NAULA_OK || is_unheard_for_now(status, resolution, refusal)) {
        check_add(scope->findings, unproven_level(scope), "standard-unverifiable", UNHEARD_FIX,
                  "%s: the standards its repo declares could not be read: %s", subject,
                  status == NAULA_OK ? "answered only from the cache" : refusal->detail);
    } else {
        check_add(scope->findings, CHECK_ERROR, "standard-unresolved", refusal->fix, "%s: %s: %s", subject,
                  refusal->code, refusal->detail);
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

static void judge_followed_implementation(const check_standard_scope *scope, size_t index,
                                          const naula_implementation *entry) {
    naula_resolution resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(scope->context, &entry->reference, &resolution, &refusal);
    if (status == NAULA_OK && resolution.state == NAULA_CURRENT) {
        judge_resolved_implementation(scope, index, entry, &resolution);
    } else {
        char subject[128];
        snprintf(subject, sizeof subject, "implements[%zu] (%s)", index, entry->reference.id);
        report_unread(scope, subject, status, &resolution, &refusal);
    }
    naula_resolution_release(&resolution);
}

void check_implementations(const check_standard_scope *scope, const naula_repo_file *file) {
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &count);
    for (size_t index = 0; index < count; index++) {
        if (is_own(scope, entries[index].reference.id)) {
            judge_implementation(scope, index, &entries[index], file);
        } else {
            judge_followed_implementation(scope, index, &entries[index]);
        }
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
                  "dependencies[%zu] is pinned at %s, whose repo.json states version %" PRIu32
                  " of %s %s, and the oldest accepted is %" PRIu32 " (the current version is %" PRIu32 ")%s",
                  index, dependency->commit, version, label, current->name, current->oldest, current->version, held);
        return;
    }
    char stated[48] = "no version";
    if (version > 0) {
        snprintf(stated, sizeof stated, "version %" PRIu32, version);
    }
    check_add(scope->findings, held_level(scope, pinned), "standard-behind", BEHIND_FIX,
              "dependencies[%zu] is pinned at %s, whose repo.json states %s of %s %s, and the current version is "
              "%" PRIu32 "%s",
              index, dependency->commit, stated, label, current->name, current->version, held);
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
                  "dependencies[%zu] is pinned at %s, whose repo.json states version %" PRIu32
                  " of %s %s, above version %" PRIu32 " its tip states: the standard was lowered",
                  index, dependency->commit, version, cli_dependency_label(dependency), current->name,
                  current->version);
    } else if (version < current->version) {
        judge_pin_below(scope, index, dependency, version, current);
    }
}

/**
 * Each standard the tip owns and has not retired, judged against the version of the same name the pinned commit
 * states: a retired standard is followed by no repo, so no pin is behind it.
 */
static void judge_pins(const check_standard_scope *scope, size_t index, const naula_dependency *dependency,
                       const naula_repo_file *pinned, const naula_repo_file *tip) {
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(tip, &count);
    for (size_t standard = 0; standard < count; standard++) {
        if (standards[standard].retired == NULL) {
            judge_pin(scope, index, dependency, version_named(pinned, standards[standard].name),
                      &standards[standard]);
        }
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

void check_unresolved_dependency_standard(const check_standard_scope *scope, const naula_dependency *dependency,
                                          size_t index) {
    if (dependency->reference.id == NULL) {
        check_url_dependency_standard(scope, dependency, index);
        return;
    }
    naula_resolution resolution;
    naula_refusal refusal = cli_fresh_refusal();
    if (cli_resolve(scope->context, &dependency->reference, &resolution, &refusal) == NAULA_OK) {
        check_dependency_standard(scope, dependency, index, &resolution);
    }
    naula_resolution_release(&resolution);
}

void check_dependency_standards(const check_standard_scope *scope, const naula_repo_file *file) {
    for (size_t index = 0; index < file->dependency_count; index++) {
        check_unresolved_dependency_standard(scope, &file->dependencies[index], index);
    }
}

/** Only a retired entry may be deleted, so a standard is withdrawn first and its implementations move off it. */
static void judge_standard_change(const char *own_id, const naula_owned_standard *before,
                                  const naula_owned_standard *after, check_findings *findings) {
    if (after == NULL) {
        if (before->retired == NULL) {
            check_add(findings, CHECK_ERROR, "standard-dropped", DROPPED_FIX,
                      "the change drops %s %s, which this repo declared at version %" PRIu32 " and never retired",
                      own_id, before->name, before->version);
        }
        return;
    }
    if (after->version < before->version) {
        check_add(findings, CHECK_ERROR, "standard-lowered", LOWERED_FIX,
                  "the change lowers %s %s from %" PRIu32 " to %" PRIu32, own_id, before->name, before->version,
                  after->version);
    }
    if (after->oldest > before->oldest) {
        check_add(findings, CHECK_NOTE, "standard-window-closed", NULL,
                  "the change raises the oldest version of %s %s accepted from %" PRIu32 " to %" PRIu32
                  ", which closes the migration window: an implementation below version %" PRIu32 " is now refused",
                  own_id, before->name, before->oldest, after->oldest, after->oldest);
    }
}

void check_standard_change(const naula_repo_file *base, const naula_repo_file *change, const char *own_id,
                           check_findings *findings) {
    size_t count = 0;
    const naula_owned_standard *before = naula_repo_file_standards(base, &count);
    for (size_t index = 0; index < count; index++) {
        judge_standard_change(own_id, &before[index], owned_named(change, before[index].name), findings);
    }
}

static const naula_implementation *implementation_of(const naula_repo_file *file, const char *id) {
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(entries[index].reference.id, id) == 0) {
            return &entries[index];
        }
    }
    return NULL;
}

static int implements_name(const naula_implementation *entry, const char *name) {
    for (size_t index = 0; entry != NULL && index < entry->standard_count; index++) {
        if (strcmp(entry->standards[index].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Every standard `tip` marks required and has not retired, which `file` must name, by version or by a waiver. */
static void judge_required_names(const check_standard_scope *scope, const char *id, const naula_repo_file *tip,
                                 const naula_repo_file *file) {
    const naula_implementation *entry = implementation_of(file, id);
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(tip, &count);
    for (size_t index = 0; index < count; index++) {
        const naula_owned_standard *standard = &standards[index];
        if (standard->required && standard->retired == NULL && !implements_name(entry, standard->name)) {
            check_add(scope->findings, held_level(scope, NULL), "standard-missing", MISSING_FIX,
                      "the org requires %s %s, at version %" PRIu32 ", and no implements entry names it", id,
                      standard->name, standard->version);
        }
    }
}

/** Whether `resolution`, of a repo with the judged repo's id, is the judged repo: a copy shares the id, never a home. */
static int admits_judged_place(const check_standard_scope *scope, const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (naula_resolver_same_place(&resolution->homes[index], NULL, scope->place, NULL)) {
            return 1;
        }
    }
    return 0;
}

static void judge_resolved_required_repo(const check_standard_scope *scope, const naula_reference *reference,
                                         const naula_repo_file *file) {
    naula_resolution resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(scope->context, reference, &resolution, &refusal);
    char subject[128];
    snprintf(subject, sizeof subject, "the org's required standards repo %s", reference->id);
    if (status == NAULA_OK && is_own(scope, reference->id) && admits_judged_place(scope, &resolution)) {
        judge_required_names(scope, reference->id, file, file);
    } else if (status == NAULA_OK && resolution.state == NAULA_CURRENT) {
        if (!heard_in_full(&resolution)) {
            check_add(scope->findings, unproven_level(scope), "standard-unverifiable", UNHEARD_FIX,
                      "%s: not every home was heard serving its true tip, so the standards it requires may not be "
                      "its current ones",
                      subject);
        }
        judge_required_names(scope, reference->id, &resolution.file, file);
    } else {
        report_unread(scope, subject, status, &resolution, &refusal);
    }
    naula_resolution_release(&resolution);
}

static void judge_required_repo(const check_standard_scope *scope, const naula_reference *reference,
                                const naula_repo_file *file) {
    if (is_own(scope, reference->id) && scope->place == NULL) {
        judge_required_names(scope, reference->id, file, file);
    } else {
        judge_resolved_required_repo(scope, reference, file);
    }
}

/** Whether a level nearer than `level`, or an earlier entry of it, already requires the repo `id`. */
static int required_nearer(const naula_org_chain *chain, size_t level, size_t entry, const char *id) {
    for (size_t nearer = 0; nearer <= level; nearer++) {
        size_t count = 0;
        const naula_reference *repos = naula_org_standards(chain->levels[nearer], &count);
        size_t before = nearer == level ? entry : count;
        for (size_t index = 0; index < before; index++) {
            if (strcmp(repos[index].id, id) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

void check_required_standards(const check_standard_scope *scope, const check_naming_chain *naming,
                              const naula_repo_file *file) {
    const naula_org_declaration *levels[CHECK_NAMING_LEVEL_LIMIT];
    naula_org_chain chain = {sizeof chain, levels, 0};
    for (size_t index = 0; index < naming->count; index++) {
        if (naming->levels[index].org != NULL) {
            levels[chain.level_count++] = naming->levels[index].org;
        }
    }
    for (size_t level = 0; level < chain.level_count; level++) {
        size_t count = 0;
        const naula_reference *repos = naula_org_standards(levels[level], &count);
        for (size_t entry = 0; entry < count; entry++) {
            if (!required_nearer(&chain, level, entry, repos[entry].id)) {
                judge_required_repo(scope, &repos[entry], file);
            }
        }
    }
}
