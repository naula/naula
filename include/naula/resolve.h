#ifndef NAULA_RESOLVE_H
#define NAULA_RESOLVE_H

/**
 * The resolver: from a reference `{ id, at }` to the repo's true tip and the homes admitted at it (spec 5.3). Every
 * home is equal; which repo.json is true is decided by the repo's own history. Trust starts at a commit the reader
 * already holds and custody walks forward from it. A home is known only from `at`, the cache, or a version a known
 * home served that states it, so a rename, a transfer, a fork or a copy at an old name cannot redirect a consumer that
 * holds `at`.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/provider.h"
#include "naula/repo_file.h"
#include "naula/session.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CURRENT when an admitted home was heard in this run; STALE when the answer is the cache's alone. */
typedef enum naula_resolution_state { NAULA_CURRENT = 1, NAULA_STALE = 2 } naula_resolution_state;

/**
 * Where an answer's trust started (spec 5.4): this `at`'s own cache record, the newest true tip of its lineage, the
 * `trusted` commit the caller passed, or first contact, the tip the first home of `at` that answered serves. A STALE
 * answer is its record's. NAULA_START_NONE is a refused answer's.
 */
typedef enum naula_trust_start {
    NAULA_START_NONE = 0,
    NAULA_START_RECORD = 1,
    NAULA_START_LINEAGE = 2,
    NAULA_START_TRUSTED = 3,
    NAULA_START_FIRST_CONTACT = 4
} naula_trust_start;

/**
 * What custody found for one home. `admitted` is 1 for a home admitted at the true tip, whose `code` is `admitted`,
 * `rename-pending` or `move-pending` (warnings) while it serves the true tip, `stale` while it serves an ancestor of
 * it, `homes-diverged` while it and another admitted home serve tips neither of which holds the other,
 * `not-in-history` while it serves a branch that does not hold the true tip, and `home-unheard` (a warning) when it
 * timed out or could not be reached. A home that is not admitted is `copy-of`, `not-in-history`, `dead-skipped`,
 * `unverifiable`, `number-changed`, `number-disputed` or `home-unheard`. `number-disputed` marks a stated account the
 * records its `at` grew from hold different numbers for, none of which the session's `accept_number` took. A home
 * known only by the account a version states it under, whose number was never learned, has `number` 0 and names the
 * account in `detail`. `moves_to` names the account a `move-pending` home moves to, empty otherwise. `hidden` is 1 for
 * a home whose host answered not found or refused the credential: it is gone, or private to this reader. `spent` is 1
 * for a home whose host refused the read because its request budget is spent. A home whose host answers an account other
 * than the one the version states names both, `answers` and `expects`, and the `branch` it serves; each is empty
 * otherwise. `visibility` is the naula_visibility the host gives the home, unknown where it did not answer, and `cause`
 * the code its host refused the read with, empty for none. `detail` may hold a name the host shows to this reader alone.
 * Read each only when `size` covers it. First shape ends at `detail`. An array the library allocates, as
 * `resolution->verdicts`, grows only with a pin bump: an element's `size` does not make it readable by a build that knows a smaller one.
 */
typedef struct naula_verdict {
    uint32_t size;
    naula_place home;
    int admitted;
    char code[64];
    char detail[256];
    char moves_to[256];
    int hidden;
    int spent;
    char answers[256];
    char expects[256];
    char branch[256];
    uint32_t visibility;
    char cause[64];
} naula_verdict;

/**
 * A resolved id. `true_tip` is the newest commit custody reached; `homes` are the homes admitted at it, by number,
 * and `repositories[i]` is what the provider answered for `homes[i]`, empty for a web home, one not heard, or a STALE
 * answer. `file` is the repo.json at the true tip, empty for a STALE answer. `cache_problem` is empty, or says why the
 * cache was ignored or could not be written, naming a record by its path below the cache folder
 * (`identities/<hex>-<anchor>.json`); neither stops an answer. `trust_start` is a naula_trust_start, set when `size`
 * covers it. `file_bytes` are the bytes `file` was read from, given when `size` covers them.
 * A refused answer keeps its verdicts and has no homes;
 * an answer of NAULA_OUT_OF_MEMORY leaves the resolution empty. The caller sets `size`, and the resolver every nested
 * one. First shape ends at `cache_problem`.
 */
typedef struct naula_resolution {
    uint32_t size;
    uint32_t state;
    char true_tip[65];
    naula_place *homes;
    naula_repository *repositories;
    size_t home_count;
    naula_repo_file file;
    naula_verdict *verdicts;
    size_t verdict_count;
    char cache_problem[256];
    uint32_t trust_start;
    uint8_t *file_bytes;
    size_t file_length;
} naula_resolution;

/**
 * Resolves `reference` by custody (spec 5.3, 5.4). It starts at this `at`'s cache record's true tip, else at the
 * newest true tip of the records its `at` grew from that a home of `at` holds, else at `trusted` (a pinned commit or
 * a clone's last fetched tip, NULL for none) once a known home holds it, else at the tip the first home of `at` that
 * answers serves, which must hold the id and be no fork of a repo serving it.
 *
 * A tip T a known home H serves becomes the new true tip when T holds the true tip V, H is admitted at V, T reaches
 * the id's root, and every version on T's first-parent chain down to the first commit V holds (asked of a home that
 * holds V, never of H) still names H or still asks for the move H was pending at V. The homes admitted at V are those
 * the newest version on V's own first-parent line that states `homes` states, each by the number a lookup answers for
 * its account and serving the id, with a home admitted at the previous version paired one to one with a stated account
 * not created yet (`move-pending`); with no such version they are the known homes. This repeats until no admitted home
 * serves anything newer. Two admitted homes whose tips hold neither each other stop it at their merge base
 * (`homes-diverged`). A true tip no live admitted home holds, while they all serve one line holding the id, asks the
 * session's `accept_rewrite` and fails closed as `history-rewritten`. A walk that meets a commit twice, or passes
 * the run's walk bound, answers `unverifiable`.
 *
 * The cache keeps one record per `at`: the true tip, the version on its line that last stated `homes`, the numbers of
 * the homes admitted at it, and the numbers that guard each account; the next run walks only what came after the true
 * tip. A run that reaches nothing newer never moves the true tip back. An `at` with no record yet reads
 * only its lineage, the records that admitted a place their `at` and this one both name, and accepts a number for an
 * account only when every lineage record holding that account holds it, asking the session's `accept_number`
 * otherwise. A `local:` id is refused (`unresolvable`), and so is a reference by `url` (`unverifiable`). With no home
 * heard and no record the refusal carries the verdict of the first home `at` names: NAULA_TIMED_OUT or
 * NAULA_UNREACHABLE when it could not be heard, and NAULA_NOT_FOUND only when every place `at` names is gone; with a
 * record, its true tip and admitted homes are answered STALE.
 */
naula_status naula_resolve(naula_session *session, const naula_reference *reference, const char *trusted,
                           naula_resolution *resolution, naula_refusal *refusal);

void naula_resolution_release(naula_resolution *resolution);

/** The spec's word for `start`: `record`, `lineage`, `trusted` or `first-contact`, and `none` for anything else. */
const char *naula_trust_start_text(uint32_t start);

#ifdef __cplusplus
}
#endif

#endif
