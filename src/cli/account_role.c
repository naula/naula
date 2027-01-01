#include <string.h>

#include "check_internal.h"
#include "cli.h"
#include "naula/memory.h"
#include "resolve_internal.h"

/**
 * What the hosts said of one account in this run, so its role is asked once. `role_asked` says the members down to
 * `why` are filled, `sight_asked` those down to `sight_why`, what the host said of the repos the credential may see,
 * which holds for every account on it; `hiding_said` and `undecided_said` say which warning about the account the run has
 * printed, `searched_before` that it was searched by name, `is_unlistable` that its listing failed.
 */
typedef struct cli_account_answer {
    naula_home account;
    int role_asked;
    cli_ownership ownership;
    int is_absent;
    naula_refusal why;
    int sight_asked;
    naula_status sight;
    int is_limited;
    naula_refusal sight_why;
    int hiding_said;
    int undecided_said;
    int searched_before;
    int is_unlistable;
} cli_account_answer;

static int duplicate(const char *text, char **slot) {
    *slot = text == NULL ? NULL : naula_memory_duplicate_text(text);
    return text == NULL || *slot != NULL;
}

naula_status cli_copy_account(const naula_home *account, naula_home *out) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->kind = NAULA_HOME_PROVIDER;
    if (!duplicate(account->provider, &out->provider) || !duplicate(account->host, &out->host) ||
        !duplicate(account->account, &out->account)) {
        naula_home_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

/** The entry of `account`, made when the run has none yet; NULL when memory ran out. */
static cli_account_answer *answer_for(cli_context *context, const naula_home *account) {
    for (size_t index = 0; index < context->answer_count; index++) {
        if (cli_same_account(&context->answers[index].account, account)) {
            return &context->answers[index];
        }
    }
    cli_account_answer *grown =
        naula_memory_reallocate(context->answers, (context->answer_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NULL;
    }
    context->answers = grown;
    cli_account_answer *made = &grown[context->answer_count];
    memset(made, 0, sizeof *made);
    if (cli_copy_account(account, &made->account) != NAULA_OK) {
        return NULL;
    }
    context->answer_count++;
    return made;
}

void cli_account_answers_release(cli_context *context) {
    for (size_t index = 0; index < context->answer_count; index++) {
        naula_home_release(&context->answers[index].account);
    }
    naula_memory_release(context->answers);
    context->answers = NULL;
    context->answer_count = 0;
}

void cli_account_roles_forget(cli_context *context) {
    for (size_t index = 0; index < context->answer_count; index++) {
        context->answers[index].role_asked = 0;
    }
}

int cli_is_silence(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE ||
           (status == NAULA_REFUSED && strcmp(refusal->code, "rate_limited") == 0);
}

static naula_status ask_role(cli_context *context, cli_account_answer *answer) {
    const naula_home *account = &answer->account;
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, NULL);
    uint32_t supported = 0;
    int anonymous = 0;
    answer->ownership = CLI_OWNERSHIP_UNTOLD;
    answer->is_absent = 0;
    answer->why = cli_fresh_refusal();
    answer->role_asked = 1;
    naula_refuse(&answer->why, "role-untold", "name the org with memberOf in a repo of the account",
                 "the provider of %s tells no account's role", account->account);
    if (provider == NULL || !naula_provider_offers_accounts(provider) ||
        provider->describe(provider->context, &supported, &anonymous) != NAULA_OK ||
        (supported & NAULA_OP_ACCOUNT_ROLE) == 0) {
        return NAULA_OK;
    }
    uint32_t role = NAULA_ACCOUNT_NONE;
    const char *token = cli_credentials_token(context->credentials, account->provider, account->host);
    naula_status status =
        provider->account_role(provider->context, account->host, account->account, token, &role, &answer->why);
    if (status == NAULA_OUT_OF_MEMORY) {
        answer->role_asked = 0;
        return status;
    }
    if (status == NAULA_OK) {
        answer->ownership = role == NAULA_ACCOUNT_OWNER ? CLI_OWNERSHIP_HELD : CLI_OWNERSHIP_NONE;
        answer->is_absent = role == NAULA_ACCOUNT_ABSENT;
    } else if (cli_is_silence(status, &answer->why)) {
        answer->ownership = CLI_OWNERSHIP_UNHEARD;
    }
    return NAULA_OK;
}

static naula_status role_of(cli_context *context, const naula_home *account, const cli_account_answer **answer) {
    cli_account_answer *kept = answer_for(context, account);
    *answer = kept;
    return kept == NULL ? NAULA_OUT_OF_MEMORY : kept->role_asked ? NAULA_OK : ask_role(context, kept);
}

naula_status cli_account_ownership(cli_context *context, const naula_home *account, cli_ownership *ownership,
                                   naula_refusal *why) {
    const cli_account_answer *answer = NULL;
    *ownership = CLI_OWNERSHIP_NONE;
    if (account->kind != NAULA_HOME_PROVIDER || account->account == NULL) {
        return NAULA_OK;
    }
    naula_status status = role_of(context, account, &answer);
    if (status == NAULA_OK) {
        *ownership = answer->ownership;
        *why = answer->why;
    }
    return status;
}

naula_status cli_account_is_absent(cli_context *context, const naula_home *account, int *is_absent) {
    const cli_account_answer *answer = NULL;
    naula_status status = role_of(context, account, &answer);
    *is_absent = status == NAULA_OK && answer->is_absent;
    return status;
}

static const cli_account_answer *sight_on(const cli_context *context, const naula_home *account) {
    for (size_t index = 0; index < context->answer_count; index++) {
        const cli_account_answer *answer = &context->answers[index];
        if (answer->sight_asked && strcmp(answer->account.provider, account->provider) == 0 &&
            naula_resolver_same_host(account->provider, answer->account.host, account->host)) {
            return answer;
        }
    }
    return NULL;
}

/** What the host says the credential may not see, asked once a run for each host, a silence kept like any answer. */
static naula_status ask_sight(cli_context *context, const naula_home *account, const char *token,
                              const cli_account_answer **sight) {
    *sight = sight_on(context, account);
    if (*sight != NULL) {
        return NAULA_OK;
    }
    cli_account_answer *answer = answer_for(context, account);
    if (answer == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, NULL);
    answer->sight_why = cli_fresh_refusal();
    answer->is_limited = 0;
    answer->sight = provider != NULL && naula_provider_tells_hiding(provider)
                        ? provider->listing_may_hide(provider->context, account->host, token, &answer->is_limited,
                                                     &answer->sight_why)
                        : NAULA_OK;
    answer->sight_asked = answer->sight != NAULA_OUT_OF_MEMORY;
    *sight = answer;
    return answer->sight_asked ? NAULA_OK : NAULA_OUT_OF_MEMORY;
}

naula_status cli_listing_doubt_of(cli_context *context, const naula_home *account, cli_listing_doubt *doubt,
                                  naula_refusal *why) {
    const char *token = cli_credentials_token(context->credentials, account->provider, account->host);
    const cli_account_answer *sight = NULL;
    *doubt = CLI_LISTING_ANONYMOUS;
    if (token == NULL) {
        return NAULA_OK;
    }
    naula_status status = ask_sight(context, account, token, &sight);
    if (status != NAULA_OK) {
        return status;
    }
    if (sight->sight != NAULA_OK || sight->is_limited) {
        *why = sight->sight_why;
        *doubt = sight->sight != NAULA_OK && cli_is_silence(sight->sight, why) ? CLI_LISTING_OWNER_UNHEARD
                                                                           : CLI_LISTING_LIMITED;
        return NAULA_OK;
    }
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    status = cli_account_ownership(context, account, &ownership, why);
    *doubt = ownership == CLI_OWNERSHIP_HELD      ? CLI_LISTING_WHOLE
             : ownership == CLI_OWNERSHIP_UNHEARD ? CLI_LISTING_OWNER_UNHEARD
             : ownership == CLI_OWNERSHIP_UNTOLD  ? CLI_LISTING_OWNER_UNTOLD
                                                  : CLI_LISTING_NOT_OWNED;
    return status;
}

const char *cli_listing_doubt_text(cli_listing_doubt doubt) {
    return doubt == CLI_LISTING_ANONYMOUS ? "it was listed with no credential, which shows no private repo"
           : doubt == CLI_LISTING_LIMITED ? "the credential in use does not say it sees every repo there"
           : doubt == CLI_LISTING_OWNER_UNHEARD
               ? "the host did not say whether the credential in use owns the account and sees every repo there"
           : doubt == CLI_LISTING_OWNER_UNTOLD
               ? "the host does not tell this credential whether it owns the account, and only an owner's sees every repo "
                 "there"
               : "the host does not name the credential in use as an owner of the account, who alone sees every repo "
                 "there";
}

const char *cli_listing_doubt_fix(cli_listing_doubt doubt) {
    return doubt == CLI_LISTING_ANONYMOUS ? "give git a credential for the host"
           : doubt == CLI_LISTING_LIMITED ? "use a credential that sees every repo of the account, on GitHub a classic "
                                            "token with the repo scope"
           : doubt == CLI_LISTING_OWNER_UNHEARD
               ? "run again once the host answers"
           : doubt == CLI_LISTING_OWNER_UNTOLD
               ? "use a credential the host tells its role in the account, on GitHub a classic token with the repo scope "
                 "that the organisation authorised"
               : "use a credential of the account's owner; for an account of somebody else there is nothing to do";
}

naula_status cli_say_once(cli_context *context, const naula_home *account, cli_account_warning warning, int *is_first) {
    cli_account_answer *answer = answer_for(context, account);
    if (answer == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int *said = warning == CLI_WARNING_HIDING ? &answer->hiding_said : &answer->undecided_said;
    *is_first = !*said;
    *said = 1;
    return NAULA_OK;
}

static int is_searched_again(cli_context *context, const naula_home *account) {
    cli_account_answer *answer = answer_for(context, account);
    int again = answer != NULL && answer->searched_before && !answer->is_unlistable;
    if (answer != NULL) {
        answer->searched_before = 1;
    }
    return again;
}

void cli_account_learn_names(cli_context *context, const naula_home *account) {
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, NULL);
    const char *token = cli_credentials_token(context->credentials, account->provider, account->host);
    cli_listing_doubt doubt = CLI_LISTING_ANONYMOUS;
    naula_refusal ignored = cli_fresh_refusal();
    if (!is_searched_again(context, account) || provider == NULL || context->asks_afresh ||
        naula_providers_keeps_names(context->providers, account->provider, account->host, account->account, token) ||
        cli_listing_doubt_of(context, account, &doubt, &ignored) != NAULA_OK || doubt != CLI_LISTING_WHOLE) {
        return;
    }
    naula_repository *listed = NULL;
    size_t count = 0;
    if (provider->list_repos(provider->context, account->host, account->account, token, &listed, &count, &ignored) ==
        NAULA_OK) {
        naula_providers_keep_names(context->providers, account->provider, account->host, account->account, token, listed,
                                   count);
        naula_repository_list_release(listed, count);
        context->keeps_names = 1;
        return;
    }
    cli_account_answer *answer = answer_for(context, account);
    if (answer != NULL) {
        answer->is_unlistable = 1;
    }
}

void cli_kept_answers_forget(cli_context *context) {
    naula_providers_forget_names(context->providers);
    cli_kept_orgs_forget(context);
    context->keeps_names = 0;
    for (size_t index = 0; index < context->answer_count; index++) {
        context->answers[index].searched_before = 0;
    }
}
