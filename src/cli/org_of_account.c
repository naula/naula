#include <stdio.h>
#include <string.h>

#include "check_internal.h"
#include "naula/memory.h"

naula_status cli_org_of_account(cli_context *context, const naula_home *account, cli_org_chain *out) {
    memset(out, 0, sizeof *out);
    out->chain.size = sizeof out->chain;
    out->chain.levels = out->levels;
    out->naming = naula_memory_allocate(sizeof *out->naming);
    check_findings *findings = naula_memory_allocate(sizeof *findings);
    if (out->naming == NULL || findings == NULL) {
        naula_memory_release(findings);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(findings, 0, sizeof *findings);
    check_naming_chain_start(out->naming);
    check_account wanted = {account->provider, account->host, account->account};
    check_account_orgs orgs;
    naula_status status = check_naming_add_account(context, out->naming, &wanted, NULL, NULL, NULL, &orgs, findings);
    int read = status == NAULA_OK && out->naming->complete;
    for (size_t index = 0; read && index < findings->count; index++) {
        read = findings->items[index].level != CHECK_ERROR;
    }
    for (size_t index = 0; read && index < orgs.length && index < CHECK_NAMING_DEPTH; index++) {
        snprintf(out->declaring_ids[out->chain.level_count], sizeof out->declaring_ids[0], "%s",
                 out->naming->levels[orgs.path[index]].declaring_id);
        out->levels[out->chain.level_count++] = out->naming->levels[orgs.path[index]].org;
    }
    if (read && orgs.length > 0) {
        snprintf(out->declaring_id, sizeof out->declaring_id, "%s", out->naming->levels[orgs.path[0]].declaring_id);
    }
    out->read = read;
    check_findings_release(findings);
    naula_memory_release(findings);
    return status;
}

void cli_org_chain_release(cli_org_chain *out) {
    if (out->naming != NULL) {
        check_naming_chain_release(out->naming);
        naula_memory_release(out->naming);
    }
    memset(out, 0, sizeof *out);
}

/** @implNote An entry never moves, since a chain points into itself. */
typedef struct cli_kept_org {
    naula_home account;
    cli_org_chain orgs;
    struct cli_kept_org *next;
} cli_kept_org;

static void release_kept(cli_kept_org *kept) {
    cli_org_chain_release(&kept->orgs);
    naula_home_release(&kept->account);
    naula_memory_release(kept);
}

naula_status cli_kept_org_of_account(cli_context *context, const naula_home *account, const cli_org_chain **orgs) {
    *orgs = NULL;
    for (const cli_kept_org *kept = context->kept_orgs; kept != NULL; kept = kept->next) {
        if (kept->orgs.read && cli_same_account(&kept->account, account)) {
            *orgs = &kept->orgs;
            return NAULA_OK;
        }
    }
    cli_kept_org *read = naula_memory_allocate(sizeof *read);
    if (read == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(read, 0, sizeof *read);
    naula_status status = cli_copy_account(account, &read->account);
    status = status == NAULA_OK ? cli_org_of_account(context, account, &read->orgs) : status;
    if (status != NAULA_OK) {
        release_kept(read);
        return status;
    }
    read->next = context->kept_orgs;
    context->kept_orgs = read;
    *orgs = &read->orgs;
    return NAULA_OK;
}

void cli_kept_orgs_forget(cli_context *context) {
    while (context->kept_orgs != NULL) {
        cli_kept_org *next = context->kept_orgs->next;
        release_kept(context->kept_orgs);
        context->kept_orgs = next;
    }
}
