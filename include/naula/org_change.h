#ifndef NAULA_ORG_CHANGE_H
#define NAULA_ORG_CHANGE_H

/**
 * The org change gate (spec 7.6): whether this root may apply what an org's declaring repo now says about the members
 * that make naula write with his credentials or change the rules his sessions load. Every struct here is read only up
 * to its `size`, which the caller sets.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/repo_file.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The gated members a change touched, naula_org_change's `gated`. `members` and the rest are never gated. */
#define NAULA_ORG_GATED_NAME (1u << 0)
#define NAULA_ORG_GATED_ACCOUNTS (1u << 1)
#define NAULA_ORG_GATED_HOLD (1u << 2)
#define NAULA_ORG_GATED_RULES (1u << 3)
#define NAULA_ORG_GATED_VISIBILITY (1u << 4)

/** naula_org_change's `outcome`: every one but NAULA_ORG_CHANGE_PENDING lets the root apply the tip. */
#define NAULA_ORG_CHANGE_CURRENT 0
#define NAULA_ORG_CHANGE_UNGATED 1
#define NAULA_ORG_CHANGE_HOSTS_MATCH 2
#define NAULA_ORG_CHANGE_SIGNED 3
#define NAULA_ORG_CHANGE_ACCEPTED 4
#define NAULA_ORG_CHANGE_PENDING 5

/**
 * One question of the gate, and its answer. The caller sets `root` (the root whose applied state is asked for) and may
 * set `hosts_match`, which answers whether the hosts already serve every repo of the org where the tip's `org` places
 * it (another machine made the writes), given the org at the applied state, and `account_owned`, which answers whether
 * `account_role` is owner for his credential; either left NULL answers no.
 * `tip_revision` names the true tip in the repository where it is not `refs/heads/<branch>` (a ref the caller fetched
 * it into), NULL otherwise.
 * The gate fills `applied` and `tip` (lowercase hex, empty where there is none), `outcome`, `gated`, `account_added`
 * (the tip adds a placement or moves one into or out of a parent) and, for a pending change, `pending` with why it
 * waits. Release with naula_org_change_release.
 * First shape ends at `pending`.
 */
typedef struct naula_org_change {
    uint32_t size;
    const char *root;
    int (*hosts_match)(void *context, const naula_org_declaration *applied, const naula_org_declaration *tip);
    int (*account_owned)(void *context, const naula_home *account);
    void *context;
    const char *tip_revision;
    char applied[65];
    char tip[65];
    int outcome;
    unsigned gated;
    int account_added;
    char *pending;
} naula_org_change;

/**
 * Whether the declaring repo `declaring_id` (`git:<hex>`), whose true tip is `refs/heads/<branch>` (or
 * `change->tip_revision`) in the clone at `repository`, may be applied by `change->root` (spec 7.6). The applied state
 * and the signers are read only from `secrets_place`, never from a root, a repo or a fetch. An applied state that is no
 * ancestor of the tip waits; with no gated member changed since it, the tip applies; a change to `name` or `accounts`
 * alone applies when the hosts already match it, no account was added and every account is owned; otherwise every
 * commit since it that changes a gated member, merges included, must verify against the allowed signers naula generates
 * from `signers` and carry `Naula-Org: <declaring id> <branch>`; else it waits until the run is `accepted`. The
 * verification reads no git configuration but the repository's, and overrides every key there that names the signers or
 * a verifying program. The caller records the tip with naula_org_applied_record once its writes are done.
 */
naula_status naula_org_change_applicable(const char *repository, const char *declaring_id, const char *branch,
                                         const char *secrets_place, int accepted, naula_org_change *change,
                                         naula_refusal *refusal);

void naula_org_change_release(naula_org_change *change);

/**
 * The state `root` applied of `declaring_id`, read from `secrets_place`: empty where it recorded none, and refused
 * `applied-state-unreadable` where a record exists that cannot be read or holds no commit, never read as none.
 */
naula_status naula_org_applied_read(const char *secrets_place, const char *root, const char *declaring_id,
                                    char applied[65], naula_refusal *refusal);

/**
 * Records `commit` as the state `root` applied of `declaring_id`, under `secrets_place`, which must exist. `naula
 * init` records the tip it lays out, trust on first use.
 */
naula_status naula_org_applied_record(const char *secrets_place, const char *root, const char *declaring_id,
                                      const char *commit, naula_refusal *refusal);

/**
 * The sub-org accounts `root` accepted of `declaring_id`, kept beside its applied state in `secrets_place`: one
 * `<sub-org>\t<provider>[@<host>]:<account>` per line, `lines` NULL where none was recorded. A record that cannot be
 * read is refused `accepted-state-unreadable`, never read as none. Release `lines` with naula_memory_release.
 */
naula_status naula_org_accepted_read(const char *secrets_place, const char *root, const char *declaring_id, char **lines,
                                     naula_refusal *refusal);

/**
 * Replaces the sub-org accounts `root` accepted of `declaring_id` with `lines`, in the form naula_org_accepted_read
 * answers; empty removes the record. The caller records it in the step that records the applied state it belongs to.
 */
naula_status naula_org_accepted_record(const char *secrets_place, const char *root, const char *declaring_id,
                                       const char *lines, naula_refusal *refusal);

/**
 * How many keys the `signers` list in `secrets_place` names, 0 where it names none or does not exist; a list naula
 * cannot read is refused as the gate refuses it.
 */
naula_status naula_org_signers_listed(const char *secrets_place, size_t *keys, naula_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif
