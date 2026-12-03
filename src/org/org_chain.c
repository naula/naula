#include <ctype.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/org.h"
#include "org_internal.h"

static int same_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

static int same_text_ignoring_case(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

int org_same_provider_and_host(const naula_home *left, const naula_home *right) {
    return same_text(left->provider, right->provider) && same_text_ignoring_case(left->host, right->host);
}

int naula_home_same_account(const naula_home *left, const naula_home *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER &&
           org_same_provider_and_host(left, right) && same_text_ignoring_case(left->account, right->account);
}

static int copy_text(const char *from, char **to) {
    *to = from == NULL ? NULL : naula_memory_duplicate_text(from);
    return from == NULL || *to != NULL;
}

static int copy_account(const naula_home *from, naula_home *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->kind = NAULA_HOME_PROVIDER;
    return copy_text(from->provider, &to->provider) && copy_text(from->host, &to->host) &&
           copy_text(from->account, &to->account);
}

static int is_placed_earlier(const naula_org_declaration *org, size_t index) {
    for (size_t earlier = 0; earlier < index; earlier++) {
        if (org_same_provider_and_host(&org->accounts[earlier], &org->accounts[index])) {
            return 1;
        }
    }
    return 0;
}

static int places_in_parent(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return index < count && placements[index].in_parent;
}

int org_is_entry_of(const naula_org_declaration *parent, const naula_org_declaration *org) {
    for (size_t index = 0; index < parent->suborg_count; index++) {
        if (&parent->suborgs[index] == org) {
            return 1;
        }
    }
    return 0;
}

static const naula_org_declaration *entry_named(const naula_org_declaration *parent, const char *name) {
    for (size_t index = 0; name != NULL && index < parent->suborg_count; index++) {
        if (parent->suborgs[index].name != NULL && strcmp(parent->suborgs[index].name, name) == 0) {
            return &parent->suborgs[index];
        }
    }
    return NULL;
}

/**
 * Whether `parent` itself puts `org` into its account on the provider and host of `account` (spec 8.2.1 rule 1): `org`
 * is one of the parent's own `suborgs` entries, or the parent's entry for it says `"in": "parent"` there.
 */
static int parent_grants(const naula_org_declaration *parent, const naula_org_declaration *org,
                         const naula_home *account) {
    if (org_is_entry_of(parent, org)) {
        return 1;
    }
    const naula_org_declaration *entry = entry_named(parent, org->name);
    for (size_t index = 0; entry != NULL && index < entry->account_count; index++) {
        if (org_same_provider_and_host(&entry->accounts[index], account) && !is_placed_earlier(entry, index)) {
            return places_in_parent(entry, index);
        }
    }
    return 0;
}

static naula_status refuse_underivable(naula_refusal *refusal, const char *name, const char *why) {
    naula_refuse(refusal, "homes-underivable",
                 "state the repo's homes, or give its org an account on the provider it lives on",
                 "the homes of %s cannot be derived: %s", name == NULL ? "the repo" : name, why);
    return NAULA_REFUSED;
}

static naula_status refuse_unauthorized(naula_refusal *refusal, const naula_org_declaration *org,
                                        const naula_home *account) {
    naula_refuse(refusal, "placement-unauthorized",
                 "write \"in\": \"parent\" in the parent's own suborgs entry for the org, or leave it out",
                 "%s places its repos on %s inside its parent, which only the parent's own file may grant",
                 org->name == NULL ? "the org" : org->name,
                 account->provider == NULL ? "a provider" : account->provider);
    return NAULA_REFUSED;
}

/** The first placement `org` lists on the provider and host of `account`, or the count when it lists none. */
static size_t placement_for(const naula_org_declaration *org, const naula_home *account) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (org_same_provider_and_host(&org->accounts[index], account)) {
            return index;
        }
    }
    return org->account_count;
}

/**
 * The account that `levels[level]`'s placement `index` is: its own, or, placed `"in": "parent"`, the nearest ancestor's
 * own placement on that provider and host, every step granted by the parent above it.
 */
static naula_status resolve_placement(const naula_org_declaration *const *levels, size_t level_count, size_t level,
                                      size_t index, const char *name, const naula_home **account,
                                      naula_refusal *refusal) {
    const naula_home *wanted = &levels[level]->accounts[index];
    while (places_in_parent(levels[level], index)) {
        if (level + 1 >= level_count || !parent_grants(levels[level + 1], levels[level], wanted)) {
            return refuse_unauthorized(refusal, levels[level], wanted);
        }
        level++;
        index = placement_for(levels[level], wanted);
        if (index == levels[level]->account_count) {
            return refuse_underivable(refusal, name, "the org lives inside a parent that places no repos there");
        }
    }
    *account = &levels[level]->accounts[index];
    return NAULA_OK;
}

static int lives_in_its_parent(const naula_org_chain *chain) {
    return chain->levels[0]->account_count == 0 && chain->level_count > 1 &&
           org_is_entry_of(chain->levels[1], chain->levels[0]);
}

naula_status naula_homes_derive(const naula_org_chain *chain, const char *name, naula_home **homes, size_t *count,
                                naula_refusal *refusal) {
    *homes = NULL;
    *count = 0;
    if (chain == NULL || chain->size < offsetof(naula_org_chain, level_count) + sizeof chain->level_count ||
        chain->level_count == 0 || chain->levels[0] == NULL) {
        return refuse_underivable(refusal, name, "no org holds it");
    }
    if (lives_in_its_parent(chain)) {
        naula_org_chain parent = {sizeof parent, chain->levels + 1, chain->level_count - 1};
        return naula_homes_derive(&parent, name, homes, count, refusal);
    }
    const naula_org_declaration *org = chain->levels[0];
    if (org->account_count == 0) {
        return refuse_underivable(refusal, name, "its org places repos on no provider");
    }
    naula_home *derived = naula_memory_allocate(org->account_count * sizeof *derived);
    if (derived == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t made = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < org->account_count; index++) {
        const naula_home *account = NULL;
        if (is_placed_earlier(org, index)) {
            continue;
        }
        status = resolve_placement(chain->levels, chain->level_count, 0, index, name, &account, refusal);
        if (status == NAULA_OK && !copy_account(account, &derived[made])) {
            naula_home_release(&derived[made]);
            status = NAULA_OUT_OF_MEMORY;
        } else if (status == NAULA_OK) {
            made++;
        }
    }
    if (status != NAULA_OK) {
        naula_homes_release(derived, made);
        return status;
    }
    *homes = derived;
    *count = made;
    return NAULA_OK;
}

void naula_homes_release(naula_home *homes, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_home_release(&homes[index]);
    }
    naula_memory_release(homes);
}

static int lists_account(const naula_home *homes, size_t count, const naula_home *home) {
    for (size_t index = 0; index < count; index++) {
        if (naula_home_same_account(&homes[index], home)) {
            return 1;
        }
    }
    return 0;
}

int naula_homes_equal(const naula_home *stated, size_t stated_count, const naula_home *derived, size_t derived_count) {
    if (stated_count != derived_count) {
        return 0;
    }
    for (size_t index = 0; index < stated_count; index++) {
        if (!lists_account(derived, derived_count, &stated[index]) || lists_account(stated, index, &stated[index])) {
            return 0;
        }
    }
    return 1;
}

void naula_registries_inherit(const naula_repo_file *file, const naula_org_chain *chain, const char **npm,
                              const char **maven) {
    *npm = file == NULL ? NULL : file->registry_npm;
    *maven = file == NULL ? NULL : file->registry_maven;
    size_t levels = chain == NULL || chain->size < offsetof(naula_org_chain, level_count) + sizeof chain->level_count
                        ? 0
                        : chain->level_count;
    for (size_t index = 0; index < levels; index++) {
        if (*npm == NULL) {
            *npm = naula_org_registry_npm(chain->levels[index]);
        }
        if (*maven == NULL) {
            *maven = naula_org_registry_maven(chain->levels[index]);
        }
    }
}
