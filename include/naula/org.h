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
 * lists them, each that placement's account with no name, since a home takes the repo's name from `name`. Refuses
 * `homes-underivable` for a chain with no level or an org with no placement. Release with naula_homes_release.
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

#ifdef __cplusplus
}
#endif

#endif
