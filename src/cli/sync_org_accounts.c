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

int sync_is_below_org_folder(const char *root, const char *folder, const char *name) {
    const char *below = layout_below_root(root, folder);
    for (const char *at = below; at != NULL && *at != '\0';) {
        size_t length = strcspn(at, "/\\");
        char segment[256];
        if (length < sizeof segment) {
            memcpy(segment, at, length);
            segment[length] = '\0';
            if (layout_same_name(segment, name)) {
                return 1;
            }
        }
        at += length + (at[length] != '\0');
    }
    return 0;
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

naula_status sync_accounts_of_folder(const char *root, const char *folder, const naula_org_declaration *top,
                                     const naula_org_declaration *const *orgs, size_t org_count,
                                     const naula_home ***accounts, size_t *count) {
    *accounts = NULL;
    *count = 0;
    if (layout_path_equal(root, folder)) {
        return top == NULL ? NAULA_OK : add_accounts(top, accounts, count);
    }
    char *path = naula_memory_duplicate_text(folder);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *name = cut_last(path);
    naula_status status = top == NULL || name == NULL ? NAULA_OK : add_named(top, name, accounts, count);
    for (size_t index = 0; status == NAULA_OK && name != NULL && index < org_count; index++) {
        status = add_named(orgs[index], name, accounts, count);
    }
    naula_memory_release(path);
    if (status != NAULA_OK) {
        naula_memory_release(*accounts);
        *accounts = NULL;
        *count = 0;
    }
    return status;
}
