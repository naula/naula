#include <stdio.h>
#include <string.h>

#include "naula/id.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define REPO_FILE "repo.json"
#define NAULA_PENDING_DEPTH 64u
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


/** The commits one walk has met, so a home answering a cycle ends it, and the run's bound on every walk together. */
typedef struct walk_seen {
    char (*commits)[NAULA_COMMIT_SIZE];
    size_t count;
} walk_seen;

static void walk_release(walk_seen *seen) {
    naula_memory_release(seen->commits);
    seen->commits = NULL;
    seen->count = 0;
}

static naula_status walk_step(resolver *subject, walk_seen *seen, const char *commit, naula_refusal *refusal) {
    for (size_t index = 0; index < seen->count; index++) {
        if (strcmp(seen->commits[index], commit) == 0) {
            naula_refuse(refusal, "unverifiable", "find out why the home answers a commit as its own ancestor",
                         "a home answered %s as its own ancestor", commit);
            return NAULA_REFUSED;
        }
    }
    if (++subject->walk_steps > NAULA_WALK_LIMIT) {
        naula_refuse(refusal, "unverifiable", "resolve from a newer pinned commit",
                     "custody walked more than %u commits in one run", NAULA_WALK_LIMIT);
        return NAULA_REFUSED;
    }
    char (*grown)[NAULA_COMMIT_SIZE] = naula_memory_reallocate(seen->commits, (seen->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    seen->commits = grown;
    snprintf(seen->commits[seen->count++], NAULA_COMMIT_SIZE, "%s", commit);
    return NAULA_OK;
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
 * file of format 2 or later of this id. A read that fails for any other reason is answered, so no version is skipped unread.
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
        naula_status parsed = naula_repo_file_parse_past(bytes, length, &kept->file, &ignored);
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
    if (kept != NULL && kept->parsed) {
        kept->bytes = bytes;
        kept->length = length;
    } else {
        naula_memory_release(bytes);
    }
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
        snprintf(home->expects, sizeof home->expects, "%s", stated->account);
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

static int states_account(const naula_repo_file *file, const naula_place *place, const char *account) {
    for (size_t entry = 0; entry < file->home_count; entry++) {
        const naula_home *home = &file->homes[entry];
        if (home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, place->provider) == 0 &&
            naula_resolver_same_host(home->provider, home->host, place->host) &&
            naula_resolver_equals_ignoring_case(home->account, account)) {
            return 1;
        }
    }
    return 0;
}

/**
 * A stated account where the provider finds no repository yet (spec 7.2) pairs, one to one, with a home admitted at
 * the previous version on this line whose provider still answers an account this version no longer states: that home
 * stays admitted by number, `move-pending`. Nothing else pairs, so a dropped home is never readmitted this way.
 */
static naula_status pair_moves(resolver *subject, const naula_repo_file *file, const admitted_set *previous,
                               admitted_set *set) {
    for (size_t entry = 0; entry < file->home_count; entry++) {
        const naula_home *stated = &file->homes[entry];
        size_t index = 0;
        int missing = 0;
        naula_status status = stated->kind == NAULA_HOME_PROVIDER
                                  ? naula_resolver_stated_home(subject, stated, file->name, &index, &missing)
                                  : NAULA_OK;
        if (status != NAULA_OK) {
            return status;
        }
        for (size_t member = 0; missing && member < previous->count; member++) {
            size_t candidate_index = previous->members[member];
            candidate *home = at(subject, candidate_index);
            const char *account = home->repository.account;
            int pairs = home->reach == REACH_HEARD && home->place.kind == NAULA_HOME_PROVIDER && account != NULL &&
                        home->pending_account == NULL && !naula_custody_is_member(set, candidate_index) &&
                        strcmp(home->place.provider, stated->provider) == 0 &&
                        naula_resolver_same_host(stated->provider, stated->host, home->place.host) &&
                        !states_account(file, &home->place, account);
            if (pairs) {
                home->pending_account = naula_memory_duplicate_text(stated->account);
                status = home->pending_account == NULL ? NAULA_OUT_OF_MEMORY : set_add(set, candidate_index);
                missing = 0;
            }
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}

static int has_missing_account(resolver *subject, const naula_repo_file *file, naula_status *status) {
    for (size_t entry = 0; entry < file->home_count; entry++) {
        size_t index = 0;
        int missing = 0;
        if (file->homes[entry].kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        *status = naula_resolver_stated_home(subject, &file->homes[entry], file->name, &index, &missing);
        if (*status != NAULA_OK || missing) {
            return missing;
        }
    }
    return 0;
}

static int same_home(const naula_home *left, const naula_home *right) {
    return left->kind == right->kind && naula_resolver_equals_ignoring_case(left->provider, right->provider) &&
           naula_resolver_equals_ignoring_case(left->host, right->host) &&
           naula_resolver_equals_ignoring_case(left->account, right->account) &&
           naula_resolver_equals_ignoring_case(left->domain, right->domain) &&
           naula_resolver_equals_ignoring_case(left->url, right->url);
}

static int same_homes(const naula_repo_file *left, const naula_repo_file *right) {
    if (left->home_count != right->home_count) {
        return 0;
    }
    for (size_t index = 0; index < left->home_count; index++) {
        if (!same_home(&left->homes[index], &right->homes[index])) {
            return 0;
        }
    }
    return 1;
}

/**
 * The newest version below `commit` on its first-parent line that states other `homes` than `file`: every commit in
 * between repeats the list (the whole file is copied forward), so the move was asked there. Empty for none.
 */
static naula_status previous_differing_version(resolver *subject, size_t holder, const char *commit,
                                               const naula_repo_file *file, char found[NAULA_COMMIT_SIZE],
                                               naula_refusal *refusal) {
    char walked[NAULA_COMMIT_SIZE];
    walk_seen seen = {NULL, 0};
    found[0] = '\0';
    naula_status status = first_parent(subject, holder, commit, walked, refusal);
    while (status == NAULA_OK && walked[0] != '\0') {
        status = walk_step(subject, &seen, walked, refusal);
        const naula_repo_file *earlier = NULL;
        if (status == NAULA_OK) {
            status = naula_custody_version(subject, holder, walked, &earlier, refusal);
        }
        if (status == NAULA_OK && earlier != NULL && earlier->home_count > 0 && !same_homes(earlier, file)) {
            snprintf(found, NAULA_COMMIT_SIZE, "%s", walked);
            break;
        }
        if (status == NAULA_OK) {
            status = first_parent(subject, holder, walked, walked, refusal);
        }
    }
    walk_release(&seen);
    return status;
}

static void clear_pending(resolver *subject) {
    for (size_t index = 0; index < subject->count; index++) {
        naula_memory_release(at(subject, index)->pending_account);
        at(subject, index)->pending_account = NULL;
    }
}

static naula_status set_on_line(resolver *subject, const char *version, size_t holder, admitted_set *set,
                                char stated[NAULA_COMMIT_SIZE], unsigned depth, naula_refusal *refusal);

/**
 * The home the reader reached through its own `at`, by number, heard and holding the id: what a first `homes`
 * version's move pairs against when no earlier version states any (spec 7.2). Never a home known from a cache, from
 * a home's own file or from a version, so the pairing trusts nothing first contact did not; and only when `at`
 * reached exactly one home, heard or not, since with two nothing says which of them the move is.
 */
static naula_status set_from_at(resolver *subject, admitted_set *set) {
    size_t counted = 0;
    size_t only = NAULA_NO_CANDIDATE;
    int only_serves = 0;
    for (size_t index = 0; index < subject->count; index++) {
        candidate *home = at(subject, index);
        if (!home->from_at || home->place.kind != NAULA_HOME_PROVIDER || home->place.number == 0) {
            continue;
        }
        naula_status status = naula_resolver_read_home(subject, index);
        int holds_id = 0;
        if (status == NAULA_OK && home->reach == REACH_HEARD) {
            status = naula_resolver_holds_id(subject, index, &holds_id);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (holds_id || home->reach == REACH_UNHEARD) {
            counted++;
            only = index;
            only_serves = holds_id;
        }
    }
    return counted == 1 && only_serves ? set_add(set, only) : NAULA_OK;
}

/**
 * The set a version stating `homes` gives, at `commit`; a pending move pairs against the previous version's set, or,
 * where no earlier version on the line states `homes`, against the homes the reader's own `at` reached.
 */
static naula_status set_from_version(resolver *subject, const naula_repo_file *file, const char *commit, size_t holder,
                                     admitted_set *set, unsigned depth, naula_refusal *refusal) {
    set->stated = 1;
    naula_status status = NAULA_OK;
    int pending = has_missing_account(subject, file, &status);
    admitted_set previous;
    memset(&previous, 0, sizeof previous);
    char earlier[NAULA_COMMIT_SIZE] = "";
    if (status == NAULA_OK && pending && depth >= NAULA_PENDING_DEPTH) {
        naula_refuse(refusal, "unverifiable", "let the moves land, then resolve again",
                     "more than %u moves are pending one on another along %s's line", NAULA_PENDING_DEPTH, commit);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && pending) {
        status = previous_differing_version(subject, holder, commit, file, earlier, refusal);
    }
    if (status == NAULA_OK && pending && earlier[0] != '\0') {
        char ignored[NAULA_COMMIT_SIZE];
        status = set_on_line(subject, earlier, holder, &previous, ignored, depth + 1, refusal);
    } else if (status == NAULA_OK && pending) {
        status = set_from_at(subject, &previous);
    }
    clear_pending(subject);
    for (size_t entry = 0; status == NAULA_OK && entry < file->home_count; entry++) {
        status = admit_stated(subject, file, entry, set);
    }
    if (status == NAULA_OK && pending) {
        status = pair_moves(subject, file, &previous, set);
    }
    naula_custody_release_set(&previous);
    return status;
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
 * The set the cache recorded for its true tip, from the version it names as the last to state `homes`, once the tip
 * holds that version; a record naming one the tip does not hold is not used.
 */
static naula_status set_from_record(resolver *subject, size_t holder, admitted_set *set, char stated[NAULA_COMMIT_SIZE],
                                    unsigned depth, int *used, naula_refusal *refusal) {
    *used = 0;
    snprintf(stated, NAULA_COMMIT_SIZE, "%s", subject->cache.stated);
    if (stated[0] == '\0') {
        *used = 1;
        return set_from_known(subject, set);
    }
    int held = 0;
    naula_status status = holds(subject, holder, subject->cache.tip, stated, &held, refusal);
    const naula_repo_file *file = NULL;
    if (status == NAULA_OK && held) {
        status = naula_custody_version(subject, holder, stated, &file, refusal);
    }
    if (status != NAULA_OK || file == NULL || file->home_count == 0) {
        return status;
    }
    *used = 1;
    return set_from_version(subject, file, stated, holder, set, depth, refusal);
}

static naula_status set_on_line(resolver *subject, const char *version, size_t holder, admitted_set *set,
                                char stated[NAULA_COMMIT_SIZE], unsigned depth, naula_refusal *refusal) {
    char commit[NAULA_COMMIT_SIZE];
    walk_seen seen = {NULL, 0};
    memset(set, 0, sizeof *set);
    stated[0] = '\0';
    snprintf(commit, sizeof commit, "%s", version);
    naula_status status = NAULA_OK;
    for (;;) {
        status = walk_step(subject, &seen, commit, refusal);
        if (status != NAULA_OK) {
            break;
        }
        if (subject->cache.present && subject->cache.stated_known && strcmp(commit, subject->cache.tip) == 0) {
            int used = 0;
            status = set_from_record(subject, holder, set, stated, depth, &used, refusal);
            if (status != NAULA_OK || used) {
                break;
            }
        }
        const naula_repo_file *file = NULL;
        status = naula_custody_version(subject, holder, commit, &file, refusal);
        if (status == NAULA_OK && file != NULL && file->home_count > 0) {
            snprintf(stated, NAULA_COMMIT_SIZE, "%s", commit);
            status = set_from_version(subject, file, commit, holder, set, depth, refusal);
            break;
        }
        if (status == NAULA_OK) {
            status = first_parent(subject, holder, commit, commit, refusal);
        }
        if (status != NAULA_OK) {
            break;
        }
        if (commit[0] == '\0') {
            status = set_from_known(subject, set);
            break;
        }
    }
    walk_release(&seen);
    return status;
}

/**
 * The homes admitted at `version`, computed along its own first-parent line: what the newest version there that
 * states `homes` states, else the known homes. A drop is sticky: a later version that states no `homes` keeps it.
 */
naula_status naula_custody_set_at(resolver *subject, const char *version, size_t holder, admitted_set *set,
                                  char stated[NAULA_COMMIT_SIZE], naula_refusal *refusal) {
    return set_on_line(subject, version, holder, set, stated, 0, refusal);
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

static naula_status remember_walked(candidate *home, const char *commit) {
    char (*grown)[NAULA_COMMIT_SIZE] = naula_memory_reallocate(home->walked, (home->walked_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    home->walked = grown;
    snprintf(home->walked[home->walked_count++], NAULA_COMMIT_SIZE, "%s", commit);
    return NAULA_OK;
}

naula_status naula_custody_know_walked(resolver *subject, size_t home) {
    candidate *publisher = at(subject, home);
    for (size_t index = 0; index < publisher->walked_count; index++) {
        const naula_repo_file *file = NULL;
        naula_refusal ignored = naula_resolver_fresh_refusal();
        naula_status status = naula_custody_version(subject, home, publisher->walked[index], &file, &ignored);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK && file != NULL) {
            status = know_stated_homes(subject, file);
        }
        if (status != NAULA_OK && status != NAULA_REFUSED) {
            return status;
        }
    }
    return NAULA_OK;
}

/**
 * Whether `home` may publish its tip T, which holds the true tip V: every version on T's first-parent chain down to
 * the first commit V holds names it or moves it to an account where nothing exists yet. Whether V holds a commit is
 * asked of the home that holds V, never of the publisher, so a publisher cannot claim its way onto V's history; that
 * T's first-parent root is the id's is checked apart (`holds_the_id`). A merge whose second parent is V is a
 * successor, its base on either side of V; side branches merged in are not walked. `reason` says why not.
 *
 * @implNote The publisher still answers its own commits' parents and files. Against a host that lies about those, full
 * protection for the installer waits for verified commit objects (task 28); the command line and the helper read
 * them through git, which checks every object it receives.
 */
/**
 * Whether the publisher is admitted in the set the version gives: named by it, or paired by its move against the
 * previous set. A version may move its publisher only, so a home that serves a version naming an empty account never
 * moves another home there. The trial pairs on the side: every home's pending move is put back as it was, so a
 * version the judge refuses leaves no move behind.
 */
static naula_status moves_only_itself(resolver *subject, const char *version, size_t publisher, int *names,
                                      naula_refusal *refusal) {
    size_t before = subject->count;
    char **kept = naula_memory_allocate((before + 1) * sizeof *kept);
    if (kept == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < before; index++) {
        kept[index] = at(subject, index)->pending_account;
        at(subject, index)->pending_account = NULL;
    }
    admitted_set set;
    char stated[NAULA_COMMIT_SIZE];
    naula_status status = naula_custody_set_at(subject, version, publisher, &set, stated, refusal);
    *names = status == NAULA_OK && naula_custody_is_member(&set, publisher);
    naula_custody_release_set(&set);
    clear_pending(subject);
    for (size_t index = 0; index < before; index++) {
        at(subject, index)->pending_account = kept[index];
    }
    naula_memory_release(kept);
    return status;
}

naula_status naula_custody_judge(resolver *subject, size_t home, int *admitted, char *reason, size_t reason_size,
                                 naula_refusal *refusal) {
    candidate *publisher = at(subject, home);
    char walked[NAULA_COMMIT_SIZE];
    walk_seen seen = {NULL, 0};
    snprintf(walked, sizeof walked, "%s", publisher->tip);
    *admitted = 0;
    publisher->walked_count = 0;
    naula_status status = NAULA_OK;
    for (;;) {
        status = walk_step(subject, &seen, walked, refusal);
        int in_true = 0;
        if (status == NAULA_OK) {
            status = holds(subject, subject->holder, subject->true_tip, walked, &in_true, refusal);
        }
        if (status != NAULA_OK || in_true) {
            break;
        }
        const naula_repo_file *file = NULL;
        status = naula_custody_version(subject, home, walked, &file, refusal);
        if (status == NAULA_OK) {
            status = remember_walked(publisher, walked);
        }
        int names = 1;
        if (status == NAULA_OK && file != NULL && file->home_count > 0) {
            status = moves_only_itself(subject, walked, home, &names, refusal);
        }
        if (status == NAULA_OK && !names) {
            snprintf(reason, reason_size, "the version %s it serves does not state it", walked);
            walk_release(&seen);
            return NAULA_OK;
        }
        if (status == NAULA_OK) {
            status = first_parent(subject, home, walked, walked, refusal);
        }
        if (status != NAULA_OK) {
            break;
        }
        if (walked[0] == '\0') {
            snprintf(reason, reason_size, "its first-parent line never meets the true tip's history");
            walk_release(&seen);
            return NAULA_OK;
        }
    }
    walk_release(&seen);
    *admitted = status == NAULA_OK;
    if (*admitted) {
        snprintf(publisher->boundary, sizeof publisher->boundary, "%s", walked);
    }
    return status;
}

/** The root verified before, else X itself, else a root below a stated X (spec 5.2's fork exception). */
static int is_root_of_the_id(const resolver *subject, const char *root_commit, int stated_and_passed) {
    if (subject->first_root[0] != '\0') {
        return strcmp(root_commit, subject->first_root) == 0;
    }
    return strcmp(root_commit, subject->hex) == 0 || stated_and_passed;
}

static int is_verified(const resolver *subject, const char *commit) {
    if (subject->line[0] != '\0' && strcmp(commit, subject->line) == 0) {
        return 1;
    }
    for (size_t index = 0; index < subject->verified_count; index++) {
        if (strcmp(subject->verified[index], commit) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status keep_verified(resolver *subject, const walk_seen *seen) {
    char (*grown)[NAULA_COMMIT_SIZE] =
        naula_memory_reallocate(subject->verified, (subject->verified_count + seen->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    subject->verified = grown;
    for (size_t index = 0; index < seen->count; index++) {
        memcpy(subject->verified[subject->verified_count++], seen->commits[index], NAULA_COMMIT_SIZE);
    }
    return NAULA_OK;
}

naula_status naula_custody_reaches_the_root(resolver *subject, size_t home, const char *commit, int *ours,
                                            naula_refusal *refusal) {
    char walked[NAULA_COMMIT_SIZE];
    char previous[NAULA_COMMIT_SIZE] = "";
    walk_seen seen = {NULL, 0};
    int passed_id = 0;
    *ours = 0;
    snprintf(walked, sizeof walked, "%s", commit);
    naula_status status = NAULA_OK;
    while (walked[0] != '\0') {
        if (is_verified(subject, walked)) {
            *ours = 1;
            break;
        }
        status = walk_step(subject, &seen, walked, refusal);
        if (status != NAULA_OK) {
            break;
        }
        passed_id |= strcmp(walked, subject->hex) == 0;
        snprintf(previous, sizeof previous, "%s", walked);
        status = first_parent(subject, home, walked, walked, refusal);
        if (status != NAULA_OK) {
            break;
        }
        if (walked[0] == '\0') {
            const naula_repo_file *file = NULL;
            int stated = 0;
            if (passed_id && strcmp(previous, subject->hex) != 0) {
                status = naula_custody_version(subject, home, commit, &file, refusal);
                stated = status == NAULA_OK && file != NULL && file->id != NULL;
            }
            *ours = status == NAULA_OK && is_root_of_the_id(subject, previous, stated);
        }
    }
    if (status == NAULA_OK && *ours) {
        status = keep_verified(subject, &seen);
    }
    walk_release(&seen);
    return status;
}
