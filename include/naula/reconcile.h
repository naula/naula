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

struct naula_org_move;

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
 *
 * Read only by naula_reconcile_org, appended after `derive_homes`: `org_moves`, the moves an applied org change asks
 * for; `accepted_accounts`, the accounts `--accept-account` named on that command line, each
 * `<provider>[@<host>]:<account>`; `signed_change`, nonzero when the change applies by his signature, which needs no
 * acceptance; `still_asked`, which answers whether the declaring repo's true tip still asks for a move (NULL answers
 * no); and `literal_consumers`, the repos of the org that consumers reach by a literal (spec 7.5).
 *
 * `named_accounts`, appended after `literal_consumers`, are every account the root's orgs and sub-orgs name, held or
 * not. A checkout whose file states no homes, and whose serving home neither its `naula-at` nor a hint finds, is
 * looked for by its file's name, or a name its history gave it, under every held and named account, and is served
 * only by the one repo found holding its id (`id-contested` when two are), once every account answered
 * (`home-unheard` otherwise), under an account held, accepted for this run or kept as accepted (`serving-unaccepted`
 * otherwise, a named one being only a rival), only where `derive_homes` places it (`serving-misplaced` otherwise),
 * and never without `derive_homes`.
 *
 * `planned`, appended after `named_accounts`, hears every write of the call before the first of them is sent, `context`
 * beside it, as the line a real run says once the host took it, metadata with every member planned. A refusal from it
 * refuses the call with nothing sent. NULL hears nothing.
 *
 * `searching`, appended after `planned`, is told each account right before it is searched by name, `context` beside it, so
 * the caller can take its listing first (naula_providers_keep_names). NULL is told nothing.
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
    const char *const *accepted_accounts;
    size_t accepted_account_count;
    int signed_change;
    const struct naula_org_move *org_moves;
    size_t org_move_count;
    int (*still_asked)(void *context, const struct naula_org_move *move);
    const char *const *literal_consumers;
    size_t literal_consumer_count;
    const naula_home *named_accounts;
    size_t named_account_count;
    naula_status (*planned)(void *context, const char *write, naula_refusal *refusal);
    void (*searching)(void *context, const naula_home *account);
} naula_reconcile_options;

/**
 * What a run did: `changed` counts the writes the hosts took, `failed` the writes a host refused, and `first_failure`
 * says why the first of them failed. The caller sets `size`. First shape ends at `first_failure`; `moves_waiting`,
 * appended, counts the org moves naula_reconcile_org left unfinished, so the change is not yet applied.
 * `unheld_account`, appended, is the account, as `<provider>[@<host>]:<account>`, that refused the run because it serves
 * the repo already and no org of the root holds it for writing (`home-unaccepted`, `homes-underivable`); empty otherwise,
 * as for a home the file asks to create there or transfer into it.
 */
typedef struct naula_reconcile_report {
    uint32_t size;
    size_t changed;
    size_t failed;
    naula_refusal first_failure;
    size_t moves_waiting;
    char unheld_account[300];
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

/** naula_org_move's `kind`. */
#define NAULA_ORG_MOVE_RENAME 0
#define NAULA_ORG_MOVE_TRANSFER 1
#define NAULA_ORG_MOVE_TOGGLE 2

/**
 * One placement an applied org change moves (spec 7.4, 8.2.1 rule 5): on `provider` at `host` (NULL for the
 * provider's own), from `from_account` to `to_account`. `kind` renames the account itself, transfers every repo, or is
 * a sub-org's toggle, which transfers and waits with a note while its account is unavailable. `numbers[i]`, named
 * `names[i]`, are every repo the org places at `from_account` there, its sub-orgs placed inside included. First shape
 * ends at `repo_count`.
 */
typedef struct naula_org_move {
    uint32_t size;
    const char *provider;
    const char *host;
    const char *from_account;
    const char *to_account;
    int kind;
    const uint64_t *numbers;
    const char *const *names;
    size_t repo_count;
} naula_org_move;

/**
 * Carries the org `org`'s moves (`options->org_moves`) to the hosts with the person's credentials, journalled in
 * `<root>/.naula-journal/org-move-<org>.json`. It never runs in CI (the `CI` or `GITHUB_ACTIONS` variable set): there,
 * and while a move is neither signed nor accepted for its target account, it changes nothing and answers NAULA_REFUSED
 * `org-move-pending`. Every check runs for every move and repo before the first write: `literal-consumers`,
 * `account-name-taken` (the target account is someone else's, or a rename's target exists), `name-taken` (a repo name
 * the target account holds for another repo), `account-missing` (a transfer's account is absent where the provider
 * creates none), `repo-elsewhere` (a repo neither at the source nor the target), and `home-unheard`. A rename the
 * provider cannot make is reported `account-rename-unsupported` and waits, and a toggle whose account is unavailable is
 * noted `own-account-unavailable` and waits, neither failing the run. Then each move goes one write at a time, every
 * write journalled before it is sent and asked `still_asked` first; a repo already at its target is left alone, and a
 * refusal halfway ends that move where it stands and answers NAULA_REFUSED `reconcile-incomplete`. A journalled move
 * the declaring repo's tip no longer asks for is ended where it stands, never resumed. `report->moves_waiting` counts
 * the moves not finished.
 */
naula_status naula_reconcile_org(naula_session *session, const char *root, const char *org,
                                 const naula_reconcile_options *options, naula_reconcile_report *report,
                                 naula_refusal *refusal);

/**
 * Ends every move of the org `org` journalled under `root` that `options->still_asked` no longer asks for, as
 * naula_reconcile_org does before it moves anything, saying each through `options->say`; it sends nothing to a host,
 * and a root holding no journal of the org is left as it is. A run calls it for every org whose declaring repo's tip it
 * judged, so a journal the tip stopped asking for ends even when no move of the org runs.
 */
naula_status naula_reconcile_org_forget(const char *root, const char *org, const naula_reconcile_options *options,
                                        naula_refusal *refusal);

/** Whether this process may move an org: never in CI, the `CI` or `GITHUB_ACTIONS` variable set. */
int naula_org_moves_run_here(void);

#ifdef __cplusplus
}
#endif

#endif
