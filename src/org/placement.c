#include <ctype.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/org.h"
#include "org_internal.h"

static int places_in_parent(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return index < count && placements[index].in_parent;
}

static int lists_account(const naula_org_declaration *org, const naula_home *home) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (naula_home_same_account(&org->accounts[index], home)) {
            return 1;
        }
    }
    return 0;
}

/** An account `suborg` holds as its own: one it lists outside its parent that the org itself does not list. */
static int holds_as_own(const naula_org_declaration *org, const naula_org_declaration *suborg,
                        const naula_home *home) {
    for (size_t index = 0; index < suborg->account_count; index++) {
        if (!places_in_parent(suborg, index) && naula_home_same_account(&suborg->accounts[index], home)) {
            return !lists_account(org, home);
        }
    }
    return 0;
}

/** The one sub-org whose own account holds a home of the repo, NULL for none or for an account two of them list. */
static const naula_org_declaration *attested_suborg(const naula_org_declaration *org,
                                                    const naula_member_query *query) {
    const naula_org_declaration *found = NULL;
    for (size_t home = 0; home < query->home_count; home++) {
        size_t holders = 0;
        const naula_org_declaration *holder = NULL;
        for (size_t index = 0; index < org->suborg_count; index++) {
            if (holds_as_own(org, &org->suborgs[index], &query->homes[home])) {
                holders++;
                holder = &org->suborgs[index];
            }
        }
        if (holders == 1 && (found == NULL || found == holder)) {
            found = holder;
        } else if (holders == 1) {
            return NULL;
        }
    }
    return found;
}

static int names_member(const naula_org_declaration *suborg, const char *id) {
    size_t count = 0;
    char *const *members = naula_org_members(suborg, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(members[index], id) == 0) {
            return 1;
        }
    }
    return 0;
}

static int in_tree_account(const naula_org_chain *chain, const naula_home *home) {
    for (size_t level = 0; level < chain->level_count; level++) {
        if (lists_account(chain->levels[level], home)) {
            return 1;
        }
    }
    const naula_org_declaration *org = chain->levels[0];
    for (size_t index = 0; index < org->suborg_count; index++) {
        if (holds_as_own(org, &org->suborgs[index], home)) {
            return 1;
        }
    }
    return 0;
}

static int homed_outside_the_tree(const naula_org_chain *chain, const naula_member_query *query) {
    for (size_t home = 0; home < query->home_count; home++) {
        if (in_tree_account(chain, &query->homes[home])) {
            return 0;
        }
    }
    return query->home_count > 0;
}

static int same_provider_and_host_listed(const naula_home *derived, size_t count, const naula_home *home,
                                         int *same_account) {
    for (size_t index = 0; index < count; index++) {
        if (org_same_provider_and_host(&derived[index], home)) {
            *same_account = naula_home_same_account(&derived[index], home);
            return 1;
        }
    }
    return 0;
}

/** Whether a home of the repo sits where `suborg` does not place its repos on that provider and host. */
static naula_status is_misplaced(const naula_org_chain *chain, const naula_org_declaration *suborg,
                                 const naula_member_query *query, int *misplaced) {
    *misplaced = 0;
    const naula_org_declaration *levels[ORG_CHAIN_DEPTH + 1];
    if (chain->level_count > ORG_CHAIN_DEPTH) {
        return NAULA_OK;
    }
    levels[0] = suborg;
    memcpy(levels + 1, chain->levels, chain->level_count * sizeof *levels);
    naula_org_chain placed = {sizeof placed, levels, chain->level_count + 1};
    naula_home *derived = NULL;
    size_t count = 0;
    naula_refusal ignored;
    memset(&ignored, 0, sizeof ignored);
    ignored.size = sizeof ignored;
    naula_status status = naula_homes_derive(&placed, NULL, &derived, &count, &ignored);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    for (size_t home = 0; status == NAULA_OK && home < query->home_count; home++) {
        int same_account = 0;
        if (query->homes[home].kind == NAULA_HOME_PROVIDER &&
            same_provider_and_host_listed(derived, count, &query->homes[home], &same_account) && !same_account) {
            *misplaced = 1;
        }
    }
    naula_homes_release(derived, count);
    return NAULA_OK;
}

static naula_status refuse_shape(naula_refusal *refusal, const char *what) {
    naula_refuse(refusal, "org-shape-invalid", "set every size to the struct's own size",
                 "%s is smaller than its first shape", what);
    return NAULA_REFUSED;
}

static int chain_is_whole(const naula_org_chain *chain) {
    return chain != NULL && chain->size >= offsetof(naula_org_chain, level_count) + sizeof chain->level_count &&
           chain->level_count > 0 && chain->levels[0] != NULL;
}

naula_status naula_org_member_of(const naula_org_chain *chain, const naula_member_query *query,
                                 naula_membership *membership, naula_refusal *refusal) {
    if (membership == NULL || membership->size < offsetof(naula_membership, findings) + sizeof membership->findings) {
        return refuse_shape(refusal, "the membership");
    }
    uint32_t size = membership->size;
    memset(membership, 0, offsetof(naula_membership, findings) + sizeof membership->findings);
    membership->size = size;
    if (!chain_is_whole(chain) || query == NULL ||
        query->size < offsetof(naula_member_query, id_shared) + sizeof query->id_shared || query->id == NULL) {
        return refuse_shape(refusal, "the chain or the query");
    }
    const naula_org_declaration *org = chain->levels[0];
    membership->suborg = attested_suborg(org, query);
    if (membership->suborg != NULL) {
        return NAULA_OK;
    }
    const naula_org_declaration *listing = NULL;
    for (size_t index = 0; index < org->suborg_count; index++) {
        if (!names_member(&org->suborgs[index], query->id)) {
            continue;
        }
        if (listing != NULL) {
            membership->suborg = listing;
            membership->contested_with = &org->suborgs[index];
            membership->findings |= NAULA_MEMBER_CONTESTED;
            return NAULA_OK;
        }
        listing = &org->suborgs[index];
    }
    if (listing == NULL) {
        return NAULA_OK;
    }
    if (query->id_shared) {
        membership->contested_with = listing;
        membership->findings |= NAULA_MEMBER_CONTESTED;
        return NAULA_OK;
    }
    if (homed_outside_the_tree(chain, query)) {
        membership->findings |= NAULA_MEMBER_ELSEWHERE;
        return NAULA_OK;
    }
    int misplaced = 0;
    naula_status status = is_misplaced(chain, listing, query, &misplaced);
    membership->suborg = listing;
    membership->findings |= misplaced ? NAULA_MEMBER_MISPLACED : 0u;
    return status;
}

naula_status naula_org_chain_of_member(const naula_org_chain *chain, const naula_membership *membership,
                                       const naula_org_declaration **levels, size_t capacity, naula_org_chain *out,
                                       naula_refusal *refusal) {
    if (!chain_is_whole(chain) || out == NULL ||
        out->size < offsetof(naula_org_chain, level_count) + sizeof out->level_count) {
        return refuse_shape(refusal, "the chain");
    }
    int in_suborg = membership != NULL && membership->suborg != NULL &&
                    (membership->findings & NAULA_MEMBER_CONTESTED) == 0;
    size_t needed = chain->level_count + (in_suborg ? 1u : 0u);
    if (capacity < needed) {
        naula_refuse(refusal, "org-chain-too-deep", "pass room for one more level than the org's chain",
                     "the chain needs %zu levels and has room for %zu", needed, capacity);
        return NAULA_REFUSED;
    }
    size_t made = 0;
    if (in_suborg) {
        levels[made++] = membership->suborg;
    }
    memcpy(levels + made, chain->levels, chain->level_count * sizeof *levels);
    out->levels = levels;
    out->level_count = needed;
    return NAULA_OK;
}

static int shares_the_account(const naula_org_declaration *org, const naula_org_declaration *part) {
    if (part == org) {
        return 1;
    }
    if (!org_is_entry_of(org, part)) {
        return 0;
    }
    if (part->account_count == 0) {
        return 1;
    }
    for (size_t index = 0; index < part->account_count; index++) {
        if (places_in_parent(part, index)) {
            return 1;
        }
    }
    return 0;
}

static int same_name_ignoring_case(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

static const char *part_name(const naula_org_declaration *part) {
    return part->name == NULL ? "the org" : part->name;
}

naula_status naula_org_names_check(const naula_org_declaration *org, const naula_org_repo_name *repos, size_t count,
                                   naula_refusal *refusal) {
    for (size_t index = 0; index < count; index++) {
        if (repos[index].size < offsetof(naula_org_repo_name, part) + sizeof repos[index].part) {
            return refuse_shape(refusal, "a repo's name");
        }
    }
    for (size_t index = 0; index < count; index++) {
        if (repos[index].name == NULL || !shares_the_account(org, repos[index].part)) {
            continue;
        }
        for (size_t later = index + 1; later < count; later++) {
            if (repos[later].name != NULL && shares_the_account(org, repos[later].part) &&
                same_name_ignoring_case(repos[index].name, repos[later].name)) {
                naula_refuse(refusal, "name-taken-in-parent",
                             "rename one of them: a sub-org living inside its parent shares the parent's account",
                             "%s of %s and %s of %s hold one name in the account they share", repos[index].name,
                             part_name(repos[index].part), repos[later].name, part_name(repos[later].part));
                return NAULA_REFUSED;
            }
        }
    }
    return NAULA_OK;
}
