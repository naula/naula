#ifndef NAULA_RESOLVE_INTERNAL_H
#define NAULA_RESOLVE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "cache_internal.h"
#include "naula/history.h"
#include "naula/provider.h"
#include "naula/repo_file.h"
#include "naula/resolve.h"
#include "naula/session.h"

#define NAULA_RESOLVE_DETAIL_SIZE 256
#define NAULA_NO_CANDIDATE ((size_t)-1)
#define NAULA_COMMIT_SIZE 65

struct naula_session {
    char *cache_directory;
    naula_providers *providers;
    int owns_providers;
    naula_history history;
    const char *(*token_for)(void *context, const char *provider, const char *host);
    int (*accept_number)(void *context, const char *id, const naula_home *account, uint64_t was, uint64_t becomes);
    int (*accept_rewrite)(void *context, const char *id, const char *was, const char *becomes);
    int offline;
    void *context;
};

const char *naula_session_token(const naula_session *session, const char *provider, const char *host);

/** A history that reads each provider home through its provider's `contains`, `commit` and `read_file`. */
void naula_history_over_providers(naula_session *session, naula_history *history);

/** How a home answered when it was read: not yet, with its tip, gone, or not heard at all. */
typedef enum home_reach { REACH_UNREAD = 0, REACH_HEARD, REACH_GONE, REACH_UNHEARD, REACH_REFUSED } home_reach;

/**
 * One home custody met. A home reached by account whose number was never learned has number 0 and keeps that
 * `account`. `known` marks one reached from `at`, the cache, or a version a known home served; nothing else is ever
 * read. `tip` is the commit its working branch `branch` points at once it is heard; a web home serves no tip and
 * reads its identity document into `document_homes` instead. `code`, `detail` and `fix` carry its verdict.
 * `pending_account` is the account a version moves it to while its provider still answers the old one. `hidden` marks
 * a home whose host answered not found or refused the credential, `spent` one whose host's request budget is spent.
 */
typedef struct candidate {
    naula_place place;
    char *account;
    int known;
    int from_at;
    home_reach reach;
    int hidden;
    int spent;
    naula_status failure;
    naula_repository repository;
    char *branch;
    char tip[NAULA_COMMIT_SIZE];
    naula_home *document_homes;
    size_t document_home_count;
    int holds_id;
    int admitted;
    int diverged;
    char *pending_account;
    char (*walked)[NAULA_COMMIT_SIZE];
    size_t walked_count;
    char boundary[NAULA_COMMIT_SIZE];
    char code[64];
    char detail[NAULA_RESOLVE_DETAIL_SIZE];
    char cause[64];
    const char *fix;
    char expects[256];
} candidate;

/** One account the session was asked about in this run, so each is asked once. */
typedef struct number_answer {
    char provider[64];
    char host[256];
    char account[256];
    uint64_t found;
    int accepted;
} number_answer;

#define NAULA_NUMBER_ANSWER_LIMIT 16u

/** A repo.json read at one commit in this run, so no version is read twice: `parsed` 0 for none that is a version. */
typedef struct version_read {
    char commit[NAULA_COMMIT_SIZE];
    int parsed;
    naula_repo_file file;
    uint8_t *bytes;
    size_t length;
} version_read;

/** The homes admitted at a version: candidate indexes, and `stated` 0 when no version stated them. */
typedef struct admitted_set {
    size_t *members;
    size_t count;
    int stated;
} admitted_set;

typedef struct resolver {
    naula_session *session;
    char hex[65];
    char id_text[70];
    candidate **candidates;
    size_t count;
    size_t capacity;
    size_t at_count;
    char anchor[NAULA_CACHE_ANCHOR_SIZE];
    char **at_texts;
    size_t at_text_count;
    identity_cache cache;
    identity_cache *lineage;
    size_t lineage_count;
    size_t lineage_capacity;
    number_answer answers[NAULA_NUMBER_ANSWER_LIMIT];
    size_t answer_count;
    version_read **versions;
    size_t version_count;
    size_t version_capacity;
    char true_tip[NAULA_COMMIT_SIZE];
    char stated[NAULA_COMMIT_SIZE];
    char line[NAULA_COMMIT_SIZE];
    char first_root[NAULA_COMMIT_SIZE];
    char (*verified)[NAULA_COMMIT_SIZE];
    size_t verified_count;
    size_t holder;
    naula_trust_start start;
    size_t walk_steps;
    admitted_set admitted;
    int contested;
} resolver;

/** The most commits one run walks, whatever homes answer; past it a walk answers `unverifiable`. */
#define NAULA_WALK_LIMIT 200000u

naula_refusal naula_resolver_fresh_refusal(void);

/** Sets a candidate's verdict code and detail. */
void naula_candidate_settle(candidate *subject, const char *code, const char *format, ...);

/** The same over what a reader answered: `detail` is `before` and the refusal, and `cause` the refusal's code. */
void naula_candidate_settle_refused(candidate *subject, const char *code, const char *before,
                                    const naula_refusal *refusal);

/** `place` as people write it, with the account for a home known only by account. */
void naula_candidate_text(const candidate *subject, char *out, size_t size);

/** The account a provider answered for the home, else the one it was reached by. */
const char *naula_candidate_account(const candidate *subject);

/** Whether `home` names `subject`: the same provider, host and account it answers to, or the same domain. */
int naula_home_names(const naula_home *home, const candidate *subject);

/** The index of the candidate at `place` (and `account` for number 0), adding it when new. REFUSED past the limit. */
naula_status naula_resolver_add(resolver *subject, const naula_place *place, const char *account, size_t *index);

void naula_resolver_release_candidates(resolver *subject);

/**
 * Reads a home once: a provider home's lookup and the tip of its working branch, a web home's identity document.
 * A failure settles it (gone, unheard or refused); only NAULA_OUT_OF_MEMORY is answered.
 */
naula_status naula_resolver_read_home(resolver *subject, size_t index);

/** Whether a heard home's tip holds the id's root, asked once. */
naula_status naula_resolver_holds_id(resolver *subject, size_t index, int *holds);

/**
 * The candidate a home a version states names, made known: a provider home by the number its account was admitted
 * at, else one found under its account and `name`. `missing` is set when the provider finds no repository there.
 */
naula_status naula_resolver_stated_home(resolver *subject, const naula_home *home, const char *name, size_t *index,
                                        int *missing);

/**
 * Whether the provider finds no repository `name` under a stated account and no record holds a number for it, which a
 * pending move explains (spec 7.2). Nothing is made known by asking.
 */
naula_status naula_resolver_account_is_empty(resolver *subject, const naula_home *home, const char *name, int *empty);

/** Settles a home as `copy-of` when its provider says it is a fork of a repo serving the id. */
naula_status naula_resolver_check_fork(resolver *subject, size_t index, int *copy);

/**
 * The distinct numbers the lineage holds for a stated account, at most `capacity`; more than that answers
 * `capacity` + 1, which no caller settles. Nothing local orders two of them: a number and a time can both be forged,
 * so more than one is asked of the session, never settled.
 */
size_t naula_resolver_lineage_numbers(const resolver *subject, const naula_home *home, uint64_t *numbers,
                                      size_t capacity);

/** The fix a refusal names when a lineage holds another number for an account that was not accepted. */
#define NAULA_NUMBER_FIX "accept the new number through the session's accept_number to admit the home again"
/** A version stating the new account is no way out by itself: the home is not admitted at the version before it. */
#define NAULA_MOVED_BY_HAND_FIX                                                                                        \
    "move the repo back, on its host, to the account it was admitted in, and run naula sync; state the new account in "  \
    "its repo.json as well, if it belongs there, and naula sync then moves it there itself"

naula_status naula_resolver_copy_place(const naula_place *from, naula_place *to);

int naula_resolver_same_place(const naula_place *left, const char *left_account, const naula_place *right,
                              const char *right_account);

int naula_resolver_same_host(const char *word, const char *left, const char *right);

int naula_resolver_equals_ignoring_case(const char *left, const char *right);

/** The version at `commit` as `home` serves it, read once in a run; NULL when it is no version of this id. */
naula_status naula_custody_version(resolver *subject, size_t home, const char *commit, const naula_repo_file **file,
                                   naula_refusal *refusal);

/**
 * The homes admitted at `version`, along its own first-parent line (spec 5.3 rule 2); `stated` is the version that
 * last stated `homes` there, empty for none. The walk stops at the cache's true tip, whose stating version the record
 * keeps, so a resolve with nothing new reads no history.
 */
naula_status naula_custody_set_at(resolver *subject, const char *version, size_t holder, admitted_set *set,
                                  char stated[NAULA_COMMIT_SIZE], naula_refusal *refusal);

/**
 * Whether a successor's first-parent line, from `commit` where it met the true tip's history and as `home` serves it,
 * reaches the id: down to `line` or any commit verified earlier in this run, or to a root that is the one recorded,
 * else X itself or a root below a stated X (spec 5.2's fork exception). Every commit it walks is then verified for the
 * rest of the run. A walk past the run's bound answers `unverifiable`.
 *
 * @implNote A successor meeting the true tip's history away from its first-parent line, as a pull merge whose base is
 * an old commit of a merged branch, walks from there to the root once per run: nothing recorded lies on that line.
 */
naula_status naula_custody_reaches_the_root(resolver *subject, size_t home, const char *commit, int *ours,
                                            naula_refusal *refusal);

/** Makes known every home a version stated that the admitted successor `home` walked (spec 5.3 rule 3). */
naula_status naula_custody_know_walked(resolver *subject, size_t home);

/** Whether `home` may publish the tip it serves, which holds the true tip; `reason` says why not. */
naula_status naula_custody_judge(resolver *subject, size_t home, int *admitted, char *reason, size_t reason_size,
                                 naula_refusal *refusal);

int naula_custody_is_member(const admitted_set *set, size_t index);

void naula_custody_release_set(admitted_set *set);

/** Reads every known home and chooses where custody starts (spec 5.4); `true_tip` stays empty when nothing serves. */
naula_status naula_custody_start(resolver *subject, const char *trusted);

/** Follows custody from the true tip until no admitted home serves anything newer. */
naula_status naula_custody_walk(resolver *subject, naula_refusal *refusal);

/**
 * Settles `id-contested` every known home that shares its provider account with another known home of a different
 * number while both serve the id: one account never holds two repos of one id (spec 5.3), so neither is admitted on
 * that ground and custody follows neither. Sets `contested`.
 */
naula_status naula_custody_settle_contested(resolver *subject);

/**
 * Asks the account of every admitted home whose host name differs from `file`'s name for a repo by that name: one of
 * another number serving the id is the repo itself beside a copy, never a rename pending, and both are contested.
 */
naula_status naula_custody_find_named_sibling(resolver *subject, const naula_repo_file *file);

/** Sets every known home's verdict against the true tip, whose version is `file` (NULL when none was read). */
naula_status naula_custody_classify(resolver *subject, const naula_repo_file *file);

#endif
