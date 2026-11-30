#include <stdio.h>
#include <string.h>

#include "naula/id.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define REPO_FILE "repo.json"
#define PLACE_TEXT_SIZE 160

static const naula_history *history_of(const resolver *subject) {
    return &subject->session->history;
}

static candidate *at(const resolver *subject, size_t index) {
    return subject->candidates[index];
}

static naula_commit fresh_commit(void) {
    naula_commit commit;
    memset(&commit, 0, sizeof commit);
    commit.size = sizeof commit;
    return commit;
}

/** Whether `ref` holds `commit` on `home`; a commit or ref it does not hold answers 0. */
static naula_status holds(const resolver *subject, size_t home, const char *ref, const char *commit, int *held,
                          naula_refusal *refusal) {
    *held = 0;
    if (strcmp(ref, commit) == 0) {
        *held = 1;
        return NAULA_OK;
    }
    const naula_history *history = history_of(subject);
    naula_status status = history->contains(history->context, &at(subject, home)->place, ref, commit, held, refusal);
    if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_commit_or_ref") == 0) {
        *held = 0;
        return NAULA_OK;
    }
    return status;
}

static naula_status first_parent(const resolver *subject, size_t home, const char *commit,
                                 char parent[NAULA_COMMIT_SIZE], naula_refusal *refusal) {
    const naula_history *history = history_of(subject);
    naula_commit found = fresh_commit();
    naula_status status = history->commit(history->context, &at(subject, home)->place, commit, &found, refusal);
    snprintf(parent, NAULA_COMMIT_SIZE, "%s", status == NAULA_OK ? found.first_parent : "");
    return status;
}

static naula_status keep_version(resolver *subject, const char *commit, version_read **kept) {
    if (subject->version_count == subject->version_capacity) {
        size_t capacity = subject->version_capacity == 0 ? 8 : subject->version_capacity * 2;
        version_read **grown = naula_memory_reallocate(subject->versions, capacity * sizeof *grown);
        if (grown == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        subject->versions = grown;
        subject->version_capacity = capacity;
    }
    *kept = naula_memory_allocate(sizeof **kept);
    if (*kept == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(*kept, 0, sizeof **kept);
    (*kept)->file.size = sizeof (*kept)->file;
    snprintf((*kept)->commit, sizeof (*kept)->commit, "%s", commit);
    subject->versions[subject->version_count++] = *kept;
    return NAULA_OK;
}

/** Whether a parsed file is a version of this id: it states no id, or states this one (the fork exception). */
static naula_status names_this_id(const resolver *subject, const naula_repo_file *file, int *ours) {
    *ours = 1;
    if (file->id == NULL) {
        return NAULA_OK;
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_status status = naula_id_parse(file->id, strlen(file->id), &id, NULL);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    *ours = status == NAULA_OK && id.kind == NAULA_ID_GIT && id.segment_count == 0 && strcmp(id.commit, subject->hex) == 0;
    naula_id_release(&id);
    return NAULA_OK;
}

/**
 * The version at `commit` as `home` serves it, read once in a run: NULL when the commit holds no repo.json that is a
 * format 2 file of this id. A read that fails for any other reason is answered, so no version is skipped unread.
 */
naula_status naula_custody_version(resolver *subject, size_t home, const char *commit, const naula_repo_file **file,
                                   naula_refusal *refusal) {
    *file = NULL;
    for (size_t index = 0; index < subject->version_count; index++) {
        if (strcmp(subject->versions[index]->commit, commit) == 0) {
            *file = subject->versions[index]->parsed ? &subject->versions[index]->file : NULL;
            return NAULA_OK;
        }
    }
    const naula_history *history = history_of(subject);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status =
        history->read_file(history->context, &at(subject, home)->place, commit, REPO_FILE, &bytes, &length, refusal);
    int absent = status == NAULA_REFUSED && strcmp(refusal->code, "missing_file_or_ref") == 0;
    if (status != NAULA_OK && !absent) {
        return status;
    }
    version_read *kept = NULL;
    status = keep_version(subject, commit, &kept);
    if (status == NAULA_OK && !absent) {
        naula_refusal ignored = naula_resolver_fresh_refusal();
        naula_status parsed = naula_repo_file_parse(bytes, length, &kept->file, &ignored);
        int ours = 0;
        status = parsed == NAULA_OUT_OF_MEMORY ? parsed : NAULA_OK;
        if (status == NAULA_OK && parsed == NAULA_OK) {
            status = names_this_id(subject, &kept->file, &ours);
        }
        kept->parsed = parsed == NAULA_OK && ours;
        if (!kept->parsed) {
            naula_repo_file_release(&kept->file);
            kept->file.size = sizeof kept->file;
        }
    }
    naula_memory_release(bytes);
    *file = status == NAULA_OK && kept != NULL && kept->parsed ? &kept->file : NULL;
    return status;
}

static naula_status set_add(admitted_set *set, size_t index) {
    for (size_t member = 0; member < set->count; member++) {
        if (set->members[member] == index) {
            return NAULA_OK;
        }
    }
    size_t *grown = naula_memory_reallocate(set->members, (set->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    set->members = grown;
    set->members[set->count++] = index;
    return NAULA_OK;
}

int naula_custody_is_member(const admitted_set *set, size_t index) {
    for (size_t member = 0; member < set->count; member++) {
        if (set->members[member] == index) {
            return 1;
        }
    }
    return 0;
}

void naula_custody_release_set(admitted_set *set) {
    naula_memory_release(set->members);
    memset(set, 0, sizeof *set);
}

static int is_named(const naula_repo_file *file, const candidate *home) {
    for (size_t entry = 0; entry < file->home_count; entry++) {
        if (naula_home_names(&file->homes[entry], home)) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether `file` moves `home` to another account of its provider: it names no account `home` answers to, and states
 * an account there under which its provider finds no repository yet (spec 7.2). `pending` is that account.
 */
static naula_status moves_home(resolver *subject, const naula_repo_file *file, size_t home, const naula_home **pending) {
    const candidate *subject_home = at(subject, home);
    *pending = NULL;
    if (subject_home->place.kind != NAULA_HOME_PROVIDER || is_named(file, subject_home)) {
        return NAULA_OK;
    }
    for (size_t entry = 0; entry < file->home_count && *pending == NULL; entry++) {
        const naula_home *stated = &file->homes[entry];
        if (stated->kind != NAULA_HOME_PROVIDER || strcmp(stated->provider, subject_home->place.provider) != 0 ||
            !naula_resolver_same_host(stated->provider, stated->host, subject_home->place.host)) {
            continue;
        }
        size_t index = 0;
        int missing = 0;
        naula_status status = naula_resolver_stated_home(subject, stated, file->name, &index, &missing);
        if (status != NAULA_OK) {
            return status;
        }
        *pending = missing ? stated : NULL;
    }
    return NAULA_OK;
}

/** Whether a heard provider home is the stated account's: its provider answers that account and it holds the id. */
static naula_status serves_stated(resolver *subject, size_t index, const naula_home *stated, int *serves) {
    candidate *home = at(subject, index);
    *serves = 0;
    if (home->place.kind == NAULA_HOME_WEB) {
        *serves = 1;
        return NAULA_OK;
    }
    if (!naula_home_names(stated, home)) {
        naula_candidate_settle(home, "number-changed", "repository %llu answers account %s, not %s as stated",
                               (unsigned long long)home->place.number, home->repository.account, stated->account);
        return NAULA_OK;
    }
    int holds_id = 0;
    naula_status status = naula_resolver_holds_id(subject, index, &holds_id);
    if (status == NAULA_OK && !holds_id) {
        naula_candidate_settle(home, "not-in-history", "its working branch does not hold %s", subject->hex);
    }
    *serves = status == NAULA_OK && holds_id;
    return status;
}

static naula_status admit_stated(resolver *subject, const naula_repo_file *file, size_t entry, admitted_set *set) {
    const naula_home *stated = &file->homes[entry];
    size_t index = 0;
    int missing = 0;
    naula_status status = naula_resolver_stated_home(subject, stated, file->name, &index, &missing);
    if (status != NAULA_OK || index == NAULA_NO_CANDIDATE) {
        return status;
    }
    status = naula_resolver_read_home(subject, index);
    candidate *home = at(subject, index);
    if (status != NAULA_OK) {
        return status;
    }
    if (home->reach == REACH_UNHEARD) {
        return set_add(set, index);
    }
    if (home->reach != REACH_HEARD) {
        return NAULA_OK;
    }
    int serves = 0;
    status = serves_stated(subject, index, stated, &serves);
    return status == NAULA_OK && serves ? set_add(set, index) : status;
}

/** A known home a version moves to an account where nothing is created yet stays admitted by number, `move-pending`. */
static naula_status admit_pending_moves(resolver *subject, const naula_repo_file *file, const admitted_set *previous,
                                        admitted_set *set) {
    for (size_t index = 0; index < subject->count; index++) {
        candidate *home = at(subject, index);
        int was_admitted = home->known || (previous != NULL && naula_custody_is_member(previous, index));
        if (!was_admitted || naula_custody_is_member(set, index)) {
            continue;
        }
        naula_status read = naula_resolver_read_home(subject, index);
        if (read != NAULA_OK) {
            return read;
        }
        if (home->reach != REACH_HEARD) {
            continue;
        }
        const naula_home *pending = NULL;
        naula_status status = moves_home(subject, file, index, &pending);
        if (status == NAULA_OK && pending != NULL) {
            naula_memory_release(home->pending_account);
            home->pending_account = naula_memory_duplicate_text(pending->account);
            status = home->pending_account == NULL ? NAULA_OUT_OF_MEMORY : set_add(set, index);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status set_from_version(resolver *subject, const naula_repo_file *file, const admitted_set *previous,
                                     admitted_set *set) {
    set->stated = 1;
    naula_status status = NAULA_OK;
    for (size_t entry = 0; status == NAULA_OK && entry < file->home_count; entry++) {
        status = admit_stated(subject, file, entry, set);
    }
    return status == NAULA_OK ? admit_pending_moves(subject, file, previous, set) : status;
}

/** Before any version states `homes`, the homes the reader knows: by `at`, its cache, or a stating version. */
static naula_status set_from_known(resolver *subject, admitted_set *set) {
    set->stated = 0;
    for (size_t index = 0; index < subject->count; index++) {
        candidate *home = at(subject, index);
        if (!home->known || (home->place.kind == NAULA_HOME_PROVIDER && home->place.number == 0) ||
            home->place.kind == NAULA_HOME_URL) {
            continue;
        }
        naula_status status = naula_resolver_read_home(subject, index);
        int holds_id = home->reach == REACH_UNHEARD;
        if (status == NAULA_OK && home->reach == REACH_HEARD) {
            status = naula_resolver_holds_id(subject, index, &holds_id);
        }
        if (status == NAULA_OK && holds_id) {
            status = set_add(set, index);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

/**
 * The homes admitted at `version`, computed along its own first-parent line: what the newest version there that
 * states `homes` states, else the known homes. A drop is sticky: a later version that states no `homes` keeps it.
 */
naula_status naula_custody_set_at(resolver *subject, const char *version, size_t holder, const admitted_set *previous,
                                  admitted_set *set, naula_refusal *refusal) {
    char commit[NAULA_COMMIT_SIZE];
    memset(set, 0, sizeof *set);
    snprintf(commit, sizeof commit, "%s", version);
    for (;;) {
        const naula_repo_file *file = NULL;
        naula_status status = naula_custody_version(subject, holder, commit, &file, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (file != NULL && file->home_count > 0) {
            return set_from_version(subject, file, previous, set);
        }
        status = first_parent(subject, holder, commit, commit, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (commit[0] == '\0') {
            return set_from_known(subject, set);
        }
    }
}

/** Makes every home a walked version states known (spec 5.3 rule 3): a known home served that version. */
static naula_status know_stated_homes(resolver *subject, const naula_repo_file *file) {
    for (size_t entry = 0; entry < file->home_count; entry++) {
        size_t index = 0;
        int missing = 0;
        naula_status status = naula_resolver_stated_home(subject, &file->homes[entry], file->name, &index, &missing);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static int names_or_moves(resolver *subject, const naula_repo_file *file, size_t home, naula_status *status) {
    if (is_named(file, at(subject, home))) {
        return 1;
    }
    const naula_home *pending = NULL;
    *status = moves_home(subject, file, home, &pending);
    return pending != NULL;
}

/** Whether `commit` sits on `version`'s first-parent line, as `home` serves both. */
static naula_status on_first_parent_line(resolver *subject, size_t home, const char *version, const char *commit,
                                         int *on_line, naula_refusal *refusal) {
    char walked[NAULA_COMMIT_SIZE];
    snprintf(walked, sizeof walked, "%s", version);
    *on_line = 0;
    while (walked[0] != '\0') {
        if (strcmp(walked, commit) == 0) {
            *on_line = 1;
            return NAULA_OK;
        }
        int held = 0;
        naula_status status = holds(subject, home, walked, commit, &held, refusal);
        if (status != NAULA_OK || !held) {
            return status;
        }
        status = first_parent(subject, home, walked, walked, refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

/**
 * Whether `home` may publish its tip T, which holds the true tip V: every version on T's first-parent chain down to
 * the first commit V holds names it, and that commit sits on V's first-parent line, so T's first-parent root is V's.
 * A merge whose second parent is V is a successor; side branches merged in are not walked. `reason` says why not.
 */
naula_status naula_custody_judge(resolver *subject, size_t home, int *admitted, char *reason, size_t reason_size,
                                 naula_refusal *refusal) {
    char walked[NAULA_COMMIT_SIZE];
    snprintf(walked, sizeof walked, "%s", at(subject, home)->tip);
    *admitted = 0;
    for (;;) {
        int in_true = 0;
        naula_status status = holds(subject, home, subject->true_tip, walked, &in_true, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (in_true) {
            break;
        }
        const naula_repo_file *file = NULL;
        status = naula_custody_version(subject, home, walked, &file, refusal);
        if (status == NAULA_OK && file != NULL) {
            status = know_stated_homes(subject, file);
        }
        if (status == NAULA_OK && file != NULL && file->home_count > 0 && !names_or_moves(subject, file, home, &status)) {
            snprintf(reason, reason_size, "the version %s it serves does not state it", walked);
            return status;
        }
        if (status == NAULA_OK) {
            status = first_parent(subject, home, walked, walked, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (walked[0] == '\0') {
            snprintf(reason, reason_size, "its first-parent line never meets the true tip's history");
            return NAULA_OK;
        }
    }
    int on_line = 0;
    naula_status status = on_first_parent_line(subject, home, subject->true_tip, walked, &on_line, refusal);
    if (status == NAULA_OK && !on_line) {
        snprintf(reason, reason_size, "its first-parent line meets the true tip's history off its first-parent line");
    }
    *admitted = status == NAULA_OK && on_line;
    return status;
}
