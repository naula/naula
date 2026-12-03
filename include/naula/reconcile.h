#ifndef NAULA_RECONCILE_H
#define NAULA_RECONCILE_H

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/repo_file.h"
#include "naula/session.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * How naula_reconcile runs. `cache_directory` keeps, in `homes/<hex>-<anchor>.json`, the number each home was last
 * found at, `<anchor>` hashing the homes the checkout's own repo.json history listed, so another checkout of the id (a
 * fork naming its own homes) never shapes it: a hint only, used once the host shows that repo holds the id. The same
 * file keeps `accepted`, every account a run of that checkout wrote to while it was held or accepted. `url_is_allowed`
 * answers whether a clone url may be handed to git (NULL allows https only). `held_accounts` are the accounts the orgs
 * of the root hold, and `accepted_homes` the homes a person accepted for this run, each written
 * `<provider>[@<host>]:<account>`: a home is written to (created, pushed to, renamed, transferred into or out of, or
 * given metadata), and a hinted home serves the file, only under an account held, accepted for this run or kept as
 * accepted. `say` receives one line for every change made and every home left alone with a reason, `context` beside it.
 * With `dry_run` the session's providers become rehearsals of themselves (naula_providers_rehearse) for the rest of its
 * life, and the run goes exactly as a real one against them: each write is said as `would <the line the real run says
 * once the host took it>`, and nothing is sent to a host and no push is made. The session's identity cache keeps what
 * the rehearsal answers, as a real run's keeps what the hosts answer, so a caller gives a dry run's session a scratch
 * copy of its cache (naula sync --dry-run does); the home hints are not written. A dry run's metadata line names the
 * members planned, of which a host may keep fewer; a real run's names those the host took. `derive_homes`, appended,
 * gives the homes of a true file that states none (spec 8.2.1), the repo `id`'s, from the account `served` that serves
 * it; NULL leaves such a file's homes empty. A refusal from it refuses the run with its code. First shape ends at
 * `accepted_home_count`.
 */
typedef struct naula_reconcile_options {
    uint32_t size;
    const char *cache_directory;
    int (*url_is_allowed)(const char *url);
    void (*say)(void *context, const char *line);
    void *context;
    const naula_home *held_accounts;
    size_t held_account_count;
    const char *const *accepted_homes;
    size_t accepted_home_count;
    int dry_run;
    naula_status (*derive_homes)(void *context, const char *id, const naula_repo_file *file, const naula_home *served,
                                 naula_home **homes, size_t *count, naula_refusal *refusal);
} naula_reconcile_options;

/**
 * What a run did: `changed` counts the writes the hosts took, `failed` the writes a host refused, and `first_failure`
 * says why the first of them failed. The caller sets `size`. First shape ends at `first_failure`.
 */
typedef struct naula_reconcile_report {
    uint32_t size;
    size_t changed;
    size_t failed;
    naula_refusal first_failure;
} naula_reconcile_report;

/**
 * Brings every home of the repo checked out at `repository` to the repo.json at its true tip (spec 5.3, 7), never to
 * the local file: custody starts from the first home of the local file found on its host holding the repo's id (the
 * checkout's first-parent root, or the fork id it states) and reaches the true tip, which a home serving it hands
 * over. Every write is planned before any is sent, from what the hosts show: rename a home whose name differs;
 * transfer a home whose account changed; create a home that does not exist and push every branch and tag to it; push
 * to every other home lacking a branch or tag the serving home has, which catches up a stale one; write the metadata
 * members a home shows otherwise. The run then sends exactly the planned writes, in that order. The caller relinks.
 *
 * A home is this repo's only when custody admits it at the true tip, so a copy holding the id can neither take writes
 * nor steer them (`not-admitted`). Refused before anything is sent: `home-unheard` (a home could not be heard, so
 * nothing is decided from it), `homes-diverged` (two admitted homes serve tips neither of which holds the other, so
 * nothing is written past their merge base), `true-tip-moved`, `no-home-found`, `serving-unproven`,
 * `home-unaccepted` (a home to write to under an account no org of the root holds and no run accepted),
 * `transfer-source-unaccepted` (the same for the account a transfer moves the repo out of), `id-changed`,
 * `not-admitted`, `name-taken`
 * and `name-unverifiable` (another repo holds, or may hold, the name under a home's account) and `literal-consumers` (a
 * rename or transfer of a repo holding a `workflow_call` workflow, or a Gradle build with a release, which consumers
 * reach by its name). A write a host refuses is reported and the run goes on; it answers NAULA_REFUSED
 * `reconcile-incomplete` then, and a later run converges from what is there.
 */
naula_status naula_reconcile(naula_session *session, const char *repository, const naula_reconcile_options *options,
                             naula_reconcile_report *report, naula_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif
