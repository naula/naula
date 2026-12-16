#include <string.h>

#include "cli.h"

/** Whether a refused `account_role` still says the credential is no owner's, and is no silence of the host. */
static int is_definite(naula_status status, const naula_refusal *refusal) {
    static const char *const codes[] = {"token_needed", "forbidden", "not_permitted", "unsupported_operation",
                                        "invalid_request"};
    for (size_t index = 0; status == NAULA_REFUSED && index < sizeof codes / sizeof codes[0]; index++) {
        if (strcmp(refusal->code, codes[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

naula_status cli_account_ownership(cli_context *context, const naula_home *account, cli_ownership *ownership) {
    *ownership = CLI_OWNERSHIP_NONE;
    const naula_provider *provider = account->kind == NAULA_HOME_PROVIDER && account->account != NULL
                                         ? naula_providers_find(context->providers, account->provider, NULL)
                                         : NULL;
    uint32_t supported = 0;
    int anonymous = 0;
    if (provider == NULL || !naula_provider_offers_accounts(provider) ||
        provider->describe(provider->context, &supported, &anonymous) != NAULA_OK ||
        (supported & NAULA_OP_ACCOUNT_ROLE) == 0) {
        return NAULA_OK;
    }
    uint32_t role = NAULA_ACCOUNT_ABSENT;
    naula_refusal refusal = cli_fresh_refusal();
    const char *token = cli_credentials_token(context->credentials, account->provider, account->host);
    naula_status status =
        provider->account_role(provider->context, account->host, account->account, token, &role, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status == NAULA_OK) {
        *ownership = role == NAULA_ACCOUNT_OWNER ? CLI_OWNERSHIP_HELD : CLI_OWNERSHIP_NONE;
    } else if (!is_definite(status, &refusal)) {
        *ownership = CLI_OWNERSHIP_UNHEARD;
    }
    return NAULA_OK;
}

static int is_inside_parent(const naula_org_declaration *org, size_t account) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return account < count && placements[account].in_parent;
}

naula_status cli_extra_account_ownership(cli_context *context, const naula_org_declaration *org, size_t account,
                                         const naula_resolution *declaring, cli_ownership *ownership) {
    *ownership = CLI_OWNERSHIP_NONE;
    if (is_inside_parent(org, account) || declaring->home_count == 0) {
        return NAULA_OK;
    }
    naula_status status = cli_account_ownership(context, &org->accounts[account], ownership);
    for (size_t index = 0; *ownership != CLI_OWNERSHIP_NONE && index < declaring->home_count; index++) {
        const naula_place *place = &declaring->homes[index];
        naula_home served;
        memset(&served, 0, sizeof served);
        served.size = sizeof served;
        served.kind = place->kind;
        served.provider = place->provider;
        served.host = place->host;
        served.account = declaring->repositories[index].account;
        cli_ownership each = CLI_OWNERSHIP_NONE;
        status = cli_account_ownership(context, &served, &each);
        if (status != NAULA_OK) {
            return status;
        }
        *ownership = each < *ownership ? each : *ownership;
    }
    return status;
}
