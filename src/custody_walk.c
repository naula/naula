#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "resolve_internal.h"

#define PLACE_TEXT_SIZE 160

static candidate *at(const resolver *subject, size_t index) {
    return subject->candidates[index];
}

static int has_tip(const candidate *home) {
    return home->reach == REACH_HEARD && home->place.kind == NAULA_HOME_PROVIDER && home->tip[0] != '\0';
}

/**
 * Whether `ref` holds `commit` on `home`. A home that times out or cannot be reached is settled unheard rather than
 * answered as not holding it, so a slow home never reads as one serving another history.
 */
static naula_status holds(const resolver *subject, size_t home, const char *ref, const char *commit, int *held) {
    *held = 0;
    if (strcmp(ref, commit) == 0) {
        *held = 1;
        return NAULA_OK;
    }
    const naula_history *history = &subject->session->history;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    candidate *asked = at(subject, home);
    naula_status status = history->contains(history->context, &asked->place, ref, commit, held, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE) {
        asked->reach = REACH_UNHEARD;
        asked->failure = status;
        naula_candidate_settle(asked, "home-unheard", "%s: %.200s", refusal.code, refusal.detail);
    }
    if (status != NAULA_OK) {
        *held = 0;
    }
    return NAULA_OK;
}

/** Whether the tip `home` serves holds `commit`. */
static naula_status tip_holds(const resolver *subject, size_t home, const char *commit, int *held) {
    *held = 0;
    return has_tip(at(subject, home)) ? holds(subject, home, at(subject, home)->tip, commit, held) : NAULA_OK;
}

static naula_status read_known(resolver *subject) {
    for (size_t index = 0; index < subject->count; index++) {
        if (at(subject, index)->known) {
            naula_status status = naula_resolver_read_home(subject, index);
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}

/** A known home whose tip holds `commit`, homes of `at` first; NAULA_NO_CANDIDATE when none heard does. */
static naula_status holder_of(resolver *subject, const char *commit, size_t *holder) {
    *holder = NAULA_NO_CANDIDATE;
    for (int pass = 0; pass < 2 && *holder == NAULA_NO_CANDIDATE; pass++) {
        for (size_t index = 0; index < subject->count && *holder == NAULA_NO_CANDIDATE; index++) {
            candidate *home = at(subject, index);
            if (!home->known || home->from_at != (pass == 0) || !has_tip(home)) {
                continue;
            }
            int held = 0;
            naula_status status = tip_holds(subject, index, commit, &held);
            if (status != NAULA_OK) {
                return status;
            }
            *holder = held ? index : NAULA_NO_CANDIDATE;
        }
    }
    return NAULA_OK;
}

/** Whether a successor's first-parent line, from where it met the true tip's history, reaches the id's root. */
static naula_status reaches_the_root(resolver *subject, size_t home, const char *commit, int *ours) {
    naula_refusal refusal = naula_resolver_fresh_refusal();
    naula_status status = naula_custody_reaches_the_root(subject, home, commit, ours, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        *ours = 0;
    }
    return NAULA_OK;
}

/**
 * Whether `commit`'s first-parent root is X, asked of a history that answers it in one call; one that cannot leaves
 * `ours` as it is.
 */
static naula_status roots_at_the_id(resolver *subject, size_t home, const char *commit, int *ours) {
    const naula_history *history = &subject->session->history;
    if (history->root == NULL) {
        return NAULA_OK;
    }
    char root[NAULA_COMMIT_SIZE] = "";
    naula_refusal refusal = naula_resolver_fresh_refusal();
    candidate *asked = at(subject, home);
    naula_status status = history->root(history->context, &asked->place, commit, root, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    *ours = status == NAULA_OK && strncmp(root, subject->hex, sizeof root) == 0;
    if (status != NAULA_OK) {
        int unheard = status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE;
        asked->reach = unheard ? REACH_UNHEARD : REACH_REFUSED;
        asked->failure = status;
        naula_candidate_settle(asked, unheard ? "home-unheard" : "unverifiable",
                               "its first-parent root could not be read: %s: %.180s", refusal.code, refusal.detail);
    }
    return NAULA_OK;
}

/**
 * Whether a commit custody starts from is a commit of this id as `home` serves it: its first-parent root is X, or the
 * version at it states X as the repo's own id (spec 5.2's fork exception). Once it holds, `commit` is the verified line
 * and X, for a root, the recorded root; a history merged in is never the id of the repo that merged it.
 *
 * @implNote A history without `root` (the installer's, one request per commit) cannot afford the walk to the root on
 * first use (spec 5.5): there X must be parentless and held, and only a successor's line is walked, from where it meets
 * the history already verified.
 */
static naula_status holds_the_id(resolver *subject, size_t home, const char *commit, int *ours) {
    *ours = 0;
    int held = 0;
    naula_status status = holds(subject, home, commit, subject->hex, &held);
    if (status != NAULA_OK || !held) {
        return status;
    }
    naula_refusal refusal = naula_resolver_fresh_refusal();
    const naula_repo_file *file = NULL;
    status = naula_custody_version(subject, home, commit, &file, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    int stated = status == NAULA_OK && file != NULL && file->id != NULL;
    if (!stated) {
        const naula_history *history = &subject->session->history;
        naula_commit root;
        memset(&root, 0, sizeof root);
        root.size = sizeof root;
        refusal = naula_resolver_fresh_refusal();
        status = history->commit(history->context, &at(subject, home)->place, subject->hex, &root, &refusal);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        *ours = status == NAULA_OK && root.parent_count == 0;
        status = *ours ? roots_at_the_id(subject, home, commit, ours) : NAULA_OK;
        if (status != NAULA_OK) {
            return status;
        }
    }
    *ours |= stated;
    if (*ours) {
        snprintf(subject->line, sizeof subject->line, "%s", commit);
        snprintf(subject->first_root, sizeof subject->first_root, "%s", stated ? "" : subject->hex);
    }
    return NAULA_OK;
}

static naula_status move_tip(resolver *subject, const char *commit, size_t holder) {
    snprintf(subject->true_tip, sizeof subject->true_tip, "%s", commit);
    subject->holder = holder;
    return NAULA_OK;
}

static naula_status start_at(resolver *subject, const char *commit, size_t holder, naula_trust_start start) {
    subject->start = start;
    return move_tip(subject, commit, holder);
}

/** The first home of `at` that answers, is no fork of a repo serving the id, and serves the id. */
static naula_status start_from_first_contact(resolver *subject) {
    for (size_t index = 0; index < subject->at_count; index++) {
        candidate *home = at(subject, index);
        if (!has_tip(home)) {
            continue;
        }
        int copy = 0;
        int ours = 0;
        naula_status status = naula_resolver_check_fork(subject, index, &copy);
        if (status == NAULA_OK && !copy) {
            status = holds_the_id(subject, index, home->tip, &ours);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (!copy && !ours && home->reach == REACH_HEARD) {
            home->reach = REACH_REFUSED;
            naula_candidate_settle(home, "not-in-history", "its working branch does not hold %s as its root",
                                   subject->hex);
        }
        if (ours) {
            return start_at(subject, home->tip, index, NAULA_START_FIRST_CONTACT);
        }
    }
    return NAULA_OK;
}

/** The newest of the lineage's true tips a home of `at` holds, when they lie on one line. */
static naula_status start_from_lineage(resolver *subject) {
    const char *newest = NULL;
    size_t newest_holder = NAULA_NO_CANDIDATE;
    for (size_t record = 0; record < subject->lineage_count; record++) {
        const char *tip = subject->lineage[record].tip;
        size_t holder = NAULA_NO_CANDIDATE;
        naula_status status = tip[0] == '\0' ? NAULA_OK : holder_of(subject, tip, &holder);
        if (status != NAULA_OK) {
            return status;
        }
        if (holder == NAULA_NO_CANDIDATE || !at(subject, holder)->from_at) {
            continue;
        }
        int newer = newest == NULL;
        if (!newer) {
            status = holds(subject, holder, tip, newest, &newer);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (newer) {
            newest = tip;
            newest_holder = holder;
        }
    }
    int ours = 0;
    naula_status status = newest == NULL ? NAULA_OK : holds_the_id(subject, newest_holder, newest, &ours);
    return status != NAULA_OK || !ours ? status : start_at(subject, newest, newest_holder, NAULA_START_LINEAGE);
}

naula_status naula_custody_start(resolver *subject, const char *trusted) {
    naula_status status = read_known(subject);
    if (status == NAULA_OK) {
        status = naula_custody_settle_contested(subject);
    }
    if (status != NAULA_OK || subject->contested) {
        return status;
    }
    if (subject->cache.present && subject->cache.tip[0] != '\0') {
        size_t holder = NAULA_NO_CANDIDATE;
        status = holder_of(subject, subject->cache.tip, &holder);
        snprintf(subject->line, sizeof subject->line, "%s", subject->cache.line);
        snprintf(subject->first_root, sizeof subject->first_root, "%s", subject->cache.root);
        return status == NAULA_OK ? start_at(subject, subject->cache.tip, holder, NAULA_START_RECORD) : status;
    }
    status = start_from_lineage(subject);
    if (status != NAULA_OK || subject->true_tip[0] != '\0') {
        return status;
    }
    size_t holder = NAULA_NO_CANDIDATE;
    if (trusted != NULL && trusted[0] != '\0') {
        status = holder_of(subject, trusted, &holder);
    }
    int ours = 0;
    if (status == NAULA_OK && holder != NAULA_NO_CANDIDATE) {
        status = holds_the_id(subject, holder, trusted, &ours);
    }
    if (status != NAULA_OK || ours) {
        return status == NAULA_OK ? start_at(subject, trusted, holder, NAULA_START_TRUSTED) : status;
    }
    return start_from_first_contact(subject);
}

/** The cache's admitted homes, the set at its true tip when no home heard now holds it. */
static naula_status set_from_cache(resolver *subject, admitted_set *set) {
    memset(set, 0, sizeof *set);
    for (size_t index = 0; index < subject->count; index++) {
        candidate *home = at(subject, index);
        for (size_t entry = 0; entry < subject->cache.count; entry++) {
            const cache_home *cached = &subject->cache.homes[entry];
            if (cached->state == CACHE_ADMITTED &&
                naula_resolver_same_place(&home->place, home->account, &cached->place, cached->account)) {
                size_t *grown = naula_memory_reallocate(set->members, (set->count + 1) * sizeof *grown);
                if (grown == NULL) {
                    return NAULA_OUT_OF_MEMORY;
                }
                set->members = grown;
                set->members[set->count++] = index;
                break;
            }
        }
    }
    return NAULA_OK;
}

static naula_status set_known_as_set(resolver *subject, admitted_set *set) {
    memset(set, 0, sizeof *set);
    for (size_t index = 0; index < subject->count; index++) {
        candidate *home = at(subject, index);
        if (home->known && home->reach != REACH_GONE && home->reach != REACH_REFUSED) {
            size_t *grown = naula_memory_reallocate(set->members, (set->count + 1) * sizeof *grown);
            if (grown == NULL) {
                return NAULA_OUT_OF_MEMORY;
            }
            set->members = grown;
            set->members[set->count++] = index;
        }
    }
    return NAULA_OK;
}

static naula_status settle_unread_set(resolver *subject, naula_status status, const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    candidate *holder = at(subject, subject->holder);
    holder->reach = status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE ? REACH_UNHEARD : REACH_REFUSED;
    naula_candidate_settle(holder, holder->reach == REACH_UNHEARD ? "home-unheard" : "unverifiable",
                           "the history it serves could not be read: %s: %s", refusal->code, refusal->detail);
    subject->holder = NAULA_NO_CANDIDATE;
    return NAULA_OK;
}

/** Recomputes the admitted set at the true tip, from its own line when a home holds it. */
static naula_status refresh_set(resolver *subject) {
    admitted_set next;
    memset(&next, 0, sizeof next);
    naula_status status = NAULA_OK;
    if (subject->holder != NAULA_NO_CANDIDATE) {
        naula_refusal refusal = naula_resolver_fresh_refusal();
        status = naula_custody_set_at(subject, subject->true_tip, subject->holder, &next, subject->stated, &refusal);
        if (status != NAULA_OK) {
            naula_custody_release_set(&next);
            status = settle_unread_set(subject, status, &refusal);
        }
    }
    if (status == NAULA_OK && subject->holder == NAULA_NO_CANDIDATE) {
        int from_cache = subject->cache.present && strcmp(subject->cache.tip, subject->true_tip) == 0;
        snprintf(subject->stated, sizeof subject->stated, "%s", from_cache ? subject->cache.stated : "");
        status = from_cache ? set_from_cache(subject, &next) : set_known_as_set(subject, &next);
    }
    if (status == NAULA_OK) {
        naula_custody_release_set(&subject->admitted);
        subject->admitted = next;
    }
    return status;
}

static size_t newest_of(const resolver *subject, const size_t *tips, size_t count, naula_status *status) {
    for (size_t candidate_index = 0; candidate_index < count; candidate_index++) {
        int newest = 1;
        for (size_t other = 0; other < count && newest && *status == NAULA_OK; other++) {
            *status = tip_holds(subject, tips[candidate_index], at(subject, tips[other])->tip, &newest);
        }
        if (*status != NAULA_OK) {
            return NAULA_NO_CANDIDATE;
        }
        if (newest) {
            return tips[candidate_index];
        }
    }
    return NAULA_NO_CANDIDATE;
}

/** The newest commit on `left`'s tip's first-parent chain that `right`'s tip holds: their merge base. */
static naula_status merge_base(resolver *subject, size_t left, size_t right, char base[NAULA_COMMIT_SIZE]) {
    snprintf(base, NAULA_COMMIT_SIZE, "%s", at(subject, left)->tip);
    const naula_history *history = &subject->session->history;
    size_t steps = 0;
    while (base[0] != '\0') {
        if (++steps > NAULA_WALK_LIMIT || ++subject->walk_steps > NAULA_WALK_LIMIT) {
            base[0] = '\0';
            return NAULA_OK;
        }
        int held = 0;
        naula_status status = tip_holds(subject, right, base, &held);
        if (status != NAULA_OK || held) {
            return status;
        }
        naula_commit found;
        memset(&found, 0, sizeof found);
        found.size = sizeof found;
        naula_refusal refusal = naula_resolver_fresh_refusal();
        status = history->commit(history->context, &at(subject, left)->place, base, &found, &refusal);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        snprintf(base, NAULA_COMMIT_SIZE, "%s", status == NAULA_OK ? found.first_parent : "");
    }
    return NAULA_OK;
}

static void mark_diverged(resolver *subject, size_t left, size_t right, const char *base) {
    char text[PLACE_TEXT_SIZE];
    candidate *one = at(subject, left);
    candidate *other = at(subject, right);
    naula_candidate_text(other, text, sizeof text);
    one->diverged = 1;
    naula_candidate_settle(one, "homes-diverged",
                           "it serves %s and %s serves %s, neither holding the other; the true tip stays at their "
                           "merge base %s: merge %s into %s and push the merge through the helper",
                           one->tip, text, other->tip, base, other->tip, one->tip);
}

/** Two admitted successors neither of which holds the other: custody stops at their merge base. */
static naula_status stop_at_divergence(resolver *subject, const size_t *tips, size_t count) {
    for (size_t left = 0; left < count; left++) {
        for (size_t right = 0; right < count; right++) {
            int held = 0;
            naula_status status = left == right ? NAULA_OK : tip_holds(subject, tips[left], at(subject, tips[right])->tip, &held);
            if (status != NAULA_OK) {
                return status;
            }
            int reverse = 0;
            status = left == right || held ? NAULA_OK : tip_holds(subject, tips[right], at(subject, tips[left])->tip, &reverse);
            if (status != NAULA_OK) {
                return status;
            }
            if (left != right && !held && !reverse) {
                char base[NAULA_COMMIT_SIZE];
                status = merge_base(subject, tips[left], tips[right], base);
                if (status != NAULA_OK) {
                    return status;
                }
                mark_diverged(subject, tips[left], tips[right], base);
                mark_diverged(subject, tips[right], tips[left], base);
                if (base[0] != '\0' && strcmp(base, subject->true_tip) != 0) {
                    move_tip(subject, base, tips[left]);
                    snprintf(subject->line, sizeof subject->line, "%s", base);
                    return refresh_set(subject);
                }
                return NAULA_OK;
            }
        }
    }
    return NAULA_OK;
}

static naula_status gather_successors(resolver *subject, size_t *tips, size_t *count) {
    *count = 0;
    if (subject->holder == NAULA_NO_CANDIDATE) {
        return NAULA_OK;
    }
    for (size_t member = 0; member < subject->admitted.count; member++) {
        candidate *home = at(subject, subject->admitted.members[member]);
        if (strcmp(home->code, "copy-of") == 0 && home->reach == REACH_HEARD) {
            home->code[0] = '\0';
        }
    }
    for (size_t member = 0; member < subject->admitted.count; member++) {
        size_t index = subject->admitted.members[member];
        candidate *home = at(subject, index);
        if (!has_tip(home) || strcmp(home->tip, subject->true_tip) == 0) {
            continue;
        }
        int extends = 0;
        naula_status status = tip_holds(subject, index, subject->true_tip, &extends);
        int admitted = 0;
        char reason[NAULA_RESOLVE_DETAIL_SIZE] = "";
        naula_refusal refusal = naula_resolver_fresh_refusal();
        if (status == NAULA_OK && extends) {
            status = naula_custody_judge(subject, index, &admitted, reason, sizeof reason, &refusal);
            if (status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE) {
                home->reach = REACH_UNHEARD;
                home->failure = status;
                naula_candidate_settle(home, "home-unheard", "its history could not be read: %.180s", refusal.detail);
                continue;
            }
            if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
                admitted = 0;
                snprintf(reason, sizeof reason, "its history could not be read: %.180s", refusal.detail);
                status = NAULA_OK;
            }
        }
        int ours = 0;
        if (status == NAULA_OK && admitted) {
            status = reaches_the_root(subject, subject->holder, home->boundary, &ours);
            if (status == NAULA_OK && !ours) {
                admitted = 0;
                snprintf(reason, sizeof reason, "id-changed: its first-parent line leads to another root than %s",
                         subject->hex);
            }
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (extends && !admitted && home->reach == REACH_HEARD) {
            naula_candidate_settle(home, "copy-of", "it extends the true tip with versions it may not publish: %s",
                                   reason);
        }
        if (admitted) {
            tips[(*count)++] = index;
        }
    }
    return NAULA_OK;
}

/** Moves the true tip forward while an admitted home serves a successor; stops at a divergence. */
static naula_status advance(resolver *subject) {
    size_t *tips = naula_memory_allocate((subject->count + 1) * sizeof *tips);
    if (tips == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    for (size_t rounds = 0; rounds <= subject->count; rounds++) {
        size_t count = 0;
        status = gather_successors(subject, tips, &count);
        if (status != NAULA_OK || count == 0) {
            break;
        }
        size_t newest = newest_of(subject, tips, count, &status);
        if (status != NAULA_OK) {
            break;
        }
        if (newest == NAULA_NO_CANDIDATE) {
            status = stop_at_divergence(subject, tips, count);
            break;
        }
        move_tip(subject, at(subject, newest)->tip, newest);
        snprintf(subject->line, sizeof subject->line, "%s", subject->true_tip);
        status = naula_custody_know_walked(subject, newest);
        if (status == NAULA_OK) {
            status = refresh_set(subject);
        }
        if (status == NAULA_OK) {
            status = read_known(subject);
        }
        if (status == NAULA_OK) {
            status = naula_custody_settle_contested(subject);
        }
        if (status != NAULA_OK || subject->contested) {
            break;
        }
    }
    naula_memory_release(tips);
    return status;
}

/**
 * Whether the history was rewritten: every admitted home answered, none holds the true tip, and the tips they serve
 * lie on one line. `becomes` is then the newest of them; NAULA_NO_CANDIDATE otherwise.
 */
static naula_status rewritten_to(resolver *subject, size_t *becomes) {
    *becomes = NAULA_NO_CANDIDATE;
    size_t *tips = naula_memory_allocate((subject->admitted.count + 1) * sizeof *tips);
    if (tips == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t count = 0;
    int every_heard = 1;
    naula_status status = NAULA_OK;
    for (size_t member = 0; member < subject->admitted.count && status == NAULA_OK; member++) {
        size_t index = subject->admitted.members[member];
        candidate *home = at(subject, index);
        every_heard &= home->reach != REACH_UNHEARD;
        int held = 0;
        status = tip_holds(subject, index, subject->true_tip, &held);
        if (held) {
            every_heard = 0;
        }
        if (has_tip(home)) {
            tips[count++] = index;
        }
    }
    if (status == NAULA_OK && every_heard && count > 0) {
        *becomes = newest_of(subject, tips, count, &status);
    }
    naula_memory_release(tips);
    return status;
}

static naula_status refuse_rewrite(resolver *subject, const char *becomes, naula_refusal *refusal) {
    naula_refuse(refusal, "history-rewritten",
                 "accept the new history once you know the rewrite is genuine, or push the true tip back",
                 "no admitted home of %s holds its true tip %s any more; they all serve %s", subject->id_text,
                 subject->true_tip, becomes);
    return NAULA_REFUSED;
}

/** A rewritten history is followed only when the session accepts it, and only onto a tip that holds the id. */
static naula_status follow_rewrite(resolver *subject, naula_refusal *refusal) {
    size_t becomes = NAULA_NO_CANDIDATE;
    naula_status status = subject->holder == NAULA_NO_CANDIDATE ? rewritten_to(subject, &becomes) : NAULA_OK;
    if (status != NAULA_OK || becomes == NAULA_NO_CANDIDATE) {
        return status;
    }
    const char *tip = at(subject, becomes)->tip;
    int ours = 0;
    subject->line[0] = '\0';
    status = holds_the_id(subject, becomes, tip, &ours);
    if (status != NAULA_OK) {
        return status;
    }
    const naula_session *session = subject->session;
    int accepted = ours && session->accept_rewrite != NULL &&
                   session->accept_rewrite(session->context, subject->id_text, subject->true_tip, tip);
    if (!accepted) {
        return refuse_rewrite(subject, tip, refusal);
    }
    move_tip(subject, tip, becomes);
    return refresh_set(subject);
}

naula_status naula_custody_walk(resolver *subject, naula_refusal *refusal) {
    naula_status status = refresh_set(subject);
    if (status == NAULA_OK) {
        status = read_known(subject);
    }
    if (status == NAULA_OK) {
        status = follow_rewrite(subject, refusal);
    }
    return status == NAULA_OK ? advance(subject) : status;
}

static int is_settled_elsewhere(const candidate *home) {
    return home->reach == REACH_GONE || home->reach == REACH_REFUSED || home->reach == REACH_UNHEARD;
}

static naula_status classify_member(resolver *subject, size_t index, const naula_repo_file *file) {
    candidate *home = at(subject, index);
    home->admitted = home->reach != REACH_GONE && home->reach != REACH_REFUSED;
    if (is_settled_elsewhere(home) || home->diverged || strcmp(home->code, "copy-of") == 0) {
        home->admitted &= strcmp(home->code, "copy-of") != 0;
        return NAULA_OK;
    }
    if (home->place.kind == NAULA_HOME_WEB) {
        naula_candidate_settle(home, "admitted", "it serves the identity document of %s", subject->id_text);
        return NAULA_OK;
    }
    if (strcmp(home->tip, subject->true_tip) == 0) {
        if (home->pending_account != NULL) {
            naula_candidate_settle(home, "move-pending", "the true version moves it to account %s, where it has not "
                                   "landed yet", home->pending_account);
        } else if (file != NULL && !naula_resolver_equals_ignoring_case(file->name, home->repository.name)) {
            naula_candidate_settle(home, "rename-pending", "the host still names it %s, the true version %s",
                                   home->repository.name, file->name);
        } else {
            naula_candidate_settle(home, "admitted", "it serves the true tip %s", subject->true_tip);
        }
        return NAULA_OK;
    }
    int behind = 0;
    naula_status status = subject->holder == NAULA_NO_CANDIDATE
                              ? NAULA_OK
                              : holds(subject, subject->holder, subject->true_tip, home->tip, &behind);
    if (status != NAULA_OK) {
        return status;
    }
    if (behind) {
        naula_candidate_settle(home, "stale", "it serves %s, an ancestor of the true tip %s", home->tip,
                               subject->true_tip);
    } else {
        naula_candidate_settle(home, "not-in-history", "its branch %s does not hold the true tip %s", home->tip,
                               subject->true_tip);
    }
    return NAULA_OK;
}

static naula_status classify_other(resolver *subject, size_t index) {
    candidate *home = at(subject, index);
    home->admitted = 0;
    if (home->reach != REACH_HEARD || home->code[0] != '\0') {
        return NAULA_OK;
    }
    int holds_id = 0;
    naula_status status = naula_resolver_holds_id(subject, index, &holds_id);
    if (status == NAULA_OK && holds_id) {
        naula_candidate_settle(home, "copy-of", "it serves %s but is not admitted at the true tip %s",
                               subject->id_text, subject->true_tip);
    } else if (status == NAULA_OK) {
        naula_candidate_settle(home, "not-in-history", "its working branch does not hold %s", subject->hex);
    }
    return status;
}

naula_status naula_custody_classify(resolver *subject, const naula_repo_file *file) {
    for (size_t index = 0; index < subject->count; index++) {
        if (!at(subject, index)->known) {
            continue;
        }
        naula_status status = naula_custody_is_member(&subject->admitted, index) ? classify_member(subject, index, file)
                                                                                  : classify_other(subject, index);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}
