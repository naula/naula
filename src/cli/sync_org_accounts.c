#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

/** Cuts the last segment off `path` in place and answers it, NULL when there is no separator left. */
static char *cut_last(char *path) {
    size_t length = strlen(path);
    while (length > 0 && path[length - 1] != '/' && path[length - 1] != '\\') {
        length--;
    }
    if (length == 0) {
        return NULL;
    }
    path[length - 1] = '\0';
    return path + length;
}

char *sync_org_folder_of(const char *checkout) {
    char *folder = naula_memory_duplicate_text(checkout);
    if (folder != NULL && (cut_last(folder) == NULL || cut_last(folder) == NULL)) {
        folder[0] = '\0';
    }
    return folder;
}

int sync_is_below_org_folder(const naula_layout_links *links, const char *folder, const char *name) {
    for (size_t index = 0; index < links->count; index++) {
        const naula_layout_link *link = &links->links[index];
        if (link->made_by_naula && link->target != NULL && layout_same_name(layout_basename(link->path), name) &&
            layout_path_encloses(link->target, folder)) {
            return 1;
        }
    }
    return 0;
}

/** The name of the org below `org`, a `suborgs` entry of the repo `declaring`, whose folder is called `leaf`. */
static const char *entry_named(const naula_org_declaration *org, const naula_id *declaring, const char *leaf) {
    const char *found = NULL;
    for (size_t index = 0; found == NULL && index < org->suborg_count; index++) {
        const naula_org_declaration *entry = &org->suborgs[index];
        char folder[13] = "";
        if (entry->name != NULL) {
            layout_org_folder_name(NULL, declaring, entry->name, folder);
        }
        found = strcmp(folder, leaf) == 0 ? entry->name : entry_named(entry, declaring, leaf);
    }
    return found;
}

const char *sync_org_name_of(const char *root, const char *folder, const sync_named_org *orgs, size_t count) {
    if (count > 0 && layout_path_equal(root, folder)) {
        return orgs[0].declaration == NULL ? NULL : orgs[0].declaration->name;
    }
    const char *leaf = layout_basename(folder);
    const char *found = NULL;
    for (size_t index = 0; found == NULL && index < count; index++) {
        const sync_named_org *org = &orgs[index];
        char own[13] = "";
        if (org->declaration == NULL) {
            continue;
        }
        if (index > 0 && org->declaration->name != NULL) {
            layout_org_folder_name(org->declaring, org->declaring, org->declaration->name, own);
        }
        found = own[0] != '\0' && strcmp(own, leaf) == 0 ? org->declaration->name
                                                         : entry_named(org->declaration, org->declaring, leaf);
    }
    return found;
}

int sync_is_checkout_of_org(const char *root, const char *checkout, const sync_named_org *orgs, size_t count,
                            const char *name) {
    char *folder = sync_org_folder_of(checkout);
    const char *found = folder == NULL ? NULL : sync_org_name_of(root, folder, orgs, count);
    int is_its = found != NULL && layout_same_name(found, name);
    naula_memory_release(folder);
    return is_its;
}

sync_named_org *sync_named_orgs(const sync_model *model) {
    sync_named_org *orgs = naula_memory_allocate((model->org_count + 1) * sizeof *orgs);
    for (size_t index = 0; orgs != NULL && index < model->org_count; index++) {
        orgs[index] = (sync_named_org){model->orgs[index].declaration, &model->orgs[index].id};
    }
    return orgs;
}

static naula_status add_accounts(const naula_org_declaration *org, const naula_home ***accounts, size_t *count) {
    const naula_home **grown = naula_memory_reallocate(*accounts, (*count + org->account_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *accounts = grown;
    for (size_t index = 0; index < org->account_count; index++) {
        if (org->accounts[index].kind == NAULA_HOME_PROVIDER && org->accounts[index].account != NULL) {
            grown[(*count)++] = &org->accounts[index];
        }
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < org->suborg_count; index++) {
        status = add_accounts(&org->suborgs[index], accounts, count);
    }
    return status;
}

static naula_status add_named(const naula_org_declaration *org, const char *name, const naula_home ***accounts,
                              size_t *count) {
    if (org->name != NULL && layout_same_name(org->name, name)) {
        return add_accounts(org, accounts, count);
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < org->suborg_count; index++) {
        status = add_named(&org->suborgs[index], name, accounts, count);
    }
    return status;
}

naula_status sync_accounts_of_folder(const char *root, const char *folder, const sync_named_org *orgs, size_t org_count,
                                     const naula_home ***accounts, size_t *count) {
    *accounts = NULL;
    *count = 0;
    if (layout_path_equal(root, folder)) {
        return org_count == 0 || orgs[0].declaration == NULL ? NAULA_OK : add_accounts(orgs[0].declaration, accounts, count);
    }
    const char *name = sync_org_name_of(root, folder, orgs, org_count);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && name != NULL && index < org_count; index++) {
        status = orgs[index].declaration == NULL ? NAULA_OK : add_named(orgs[index].declaration, name, accounts, count);
    }
    if (status != NAULA_OK) {
        naula_memory_release(*accounts);
        *accounts = NULL;
        *count = 0;
    }
    return status;
}
