#ifndef NAULA_ORG_H
#define NAULA_ORG_H

/**
 * What a repo's org gives it, so the repo writes it nowhere (spec 3.1, 8.2.1): the homes its placements derive and the
 * published coordinates it inherits. Every struct here is read only up to its `size`, which the caller sets.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/repo_file.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The orgs a repo belongs to, its own first (the org, or the `suborgs` entry, whose accounts hold it) and each parent
 * above it after. The command line finds them from the host the repo is served from, never from the repo's own text.
 * First shape ends at `level_count`.
 */
typedef struct naula_org_chain {
    uint32_t size;
    const naula_org_declaration *const *levels;
    size_t level_count;
} naula_org_chain;

/**
 * The homes the repo named `name` has in its own org: the first placement per provider and host, in the order the org
 * lists them, each that placement's account with no name, since a home takes the repo's name from `name`. A placement
 * `"in": "parent"` is the nearest ancestor's own account on that provider and host, and a `suborgs` entry with no
 * account at all lives wholly in its parent (spec 8.2.1). Refuses `placement-unauthorized` where the parent's own
 * file does not grant the placement (rule 1), and `homes-underivable` for a chain with no level, an org with no
 * placement, or a parent with no account to live in. Release with naula_homes_release.
 */
naula_status naula_homes_derive(const naula_org_chain *chain, const char *name, naula_home **homes, size_t *count,
                                naula_refusal *refusal);

void naula_homes_release(naula_home *homes, size_t count);

/**
 * Whether two provider homes name one account: the same provider, and the host and account ignoring ASCII case, as
 * every host naula reaches compares them.
 */
int naula_home_same_account(const naula_home *left, const naula_home *right);

/** Whether `stated` lists exactly the provider homes `derived` holds, each once, in any order. */
int naula_homes_equal(const naula_home *stated, size_t stated_count, const naula_home *derived, size_t derived_count);

/**
 * The npm scope and maven group the repo publishes under: its own `registries` member where it states one, else the
 * nearest level of `chain` stating it, NULL where none does.
 */
void naula_registries_inherit(const naula_repo_file *file, const naula_org_chain *chain, const char **npm,
                              const char **maven);

/** naula_membership's `findings`, each a code naula reports for the repo. */
#define NAULA_MEMBER_CONTESTED (1u << 0)
#define NAULA_MEMBER_ELSEWHERE (1u << 1)
#define NAULA_MEMBER_MISPLACED (1u << 2)

/**
 * A repo of an org tree whose sub-org is asked for: its id, its admitted homes, and whether another repo of the tree
 * shares the id (one root, spec 5.2). First shape ends at `id_shared`.
 */
typedef struct naula_member_query {
    uint32_t size;
    const char *id;
    const naula_home *homes;
    size_t home_count;
    int id_shared;
} naula_member_query;

/**
 * Which part of the org a repo is: `suborg`, one of the org's `suborgs` entries, or NULL for the org's own.
 * `findings` holds NAULA_MEMBER_CONTESTED (`member-contested`, an error: two lists name it, `suborg` and
 * `contested_with` the first two, or one list names an id two repos share), NAULA_MEMBER_ELSEWHERE (`member-elsewhere`,
 * a note: the list names a repo homed in no account of the tree) and NAULA_MEMBER_MISPLACED (`member-misplaced`, a
 * note: served where its sub-org does not place it). A contested or elsewhere repo is the org's own. First shape ends
 * at `findings`.
 */
typedef struct naula_membership {
    uint32_t size;
    const naula_org_declaration *suborg;
    const naula_org_declaration *contested_with;
    unsigned findings;
} naula_membership;

/**
 * The part of `chain->levels[0]` the repo `query` describes belongs to (spec 8.2.1 rule 2): a home in an account only
 * one sub-org holds as its own wins, whatever any list says; otherwise exactly one `members` list; otherwise the org.
 * The caller confirms a sub-org's own accounts (`memberOf`) before asking. A membership never moves a home: a list that
 * names a repo served where its sub-org does not place it is only noted.
 */
naula_status naula_org_member_of(const naula_org_chain *chain, const naula_member_query *query,
                                 naula_membership *membership, naula_refusal *refusal);

/**
 * The chain of a repo of `chain->levels[0]`: its sub-org first when `membership` gives one, then every level of
 * `chain`, so dropping a repo from a list drops only the sub-org's level. `levels` holds `capacity` entries, at least
 * `chain->level_count + 1`; `out` points into it.
 */
naula_status naula_org_chain_of_member(const naula_org_chain *chain, const naula_membership *membership,
                                       const naula_org_declaration **levels, size_t capacity, naula_org_chain *out,
                                       naula_refusal *refusal);

/** One repo's name and the part of the org it belongs to (the org itself or one of its `suborgs` entries). */
typedef struct naula_org_repo_name {
    uint32_t size;
    const char *name;
    const naula_org_declaration *part;
} naula_org_repo_name;

/**
 * Refuses `name-taken-in-parent` where two of `repos` hold one name, ignoring ASCII case, across `org` and the
 * sub-orgs that live inside it on any provider (spec 8.2.1 rule 3): the shared account holds one repo per name,
 * whatever `naming.unique` says.
 */
naula_status naula_org_names_check(const naula_org_declaration *org, const naula_org_repo_name *repos, size_t count,
                                   naula_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif
