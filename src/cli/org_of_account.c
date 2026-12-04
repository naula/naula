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
