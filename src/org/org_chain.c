#include <ctype.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/org.h"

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

static int same_provider_and_host(const naula_home *left, const naula_home *right) {
    return same_text(left->provider, right->provider) && same_text_ignoring_case(left->host, right->host);
}

int naula_home_same_account(const naula_home *left, const naula_home *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER &&
           same_provider_and_host(left, right) && same_text_ignoring_case(left->account, right->account);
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
        if (same_provider_and_host(&org->accounts[earlier], &org->accounts[index])) {
            return 1;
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

naula_status naula_homes_derive(const naula_org_chain *chain, const char *name, naula_home **homes, size_t *count,
                                naula_refusal *refusal) {
    *homes = NULL;
    *count = 0;
    if (chain == NULL || chain->size < offsetof(naula_org_chain, level_count) + sizeof chain->level_count ||
        chain->level_count == 0 || chain->levels[0] == NULL) {
        return refuse_underivable(refusal, name, "no org holds it");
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
    for (size_t index = 0; index < org->account_count; index++) {
        if (is_placed_earlier(org, index)) {
            continue;
        }
        if (!copy_account(&org->accounts[index], &derived[made])) {
            naula_home_release(&derived[made]);
            naula_homes_release(derived, made);
            return NAULA_OUT_OF_MEMORY;
        }
        made++;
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
