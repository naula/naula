#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/provider.h"
#include "provider_github_internal.h"

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

/** One GET; a 404 is answered as NAULA_NOT_FOUND with nothing written to the caller's refusal. */
static naula_status read_reply(const char *host, const char *route, const char *token, forge_reply *reply,
                               cJSON **json, naula_refusal *refusal) {
    naula_refusal answer = fresh_refusal();
    *json = NULL;
    naula_status status = naula_github_request(host, NULL, route, token, NULL, FORGE_SMALL_BODY_CAPACITY, reply,
                                               &answer);
    if (status == NAULA_NOT_FOUND) {
        return status;
    }
    if (status != NAULA_OK) {
        if (refusal != NULL) {
            *refusal = answer;
        }
        return status;
    }
    *json = naula_forge_parse_reply(naula_github_flavor(), reply, &status, refusal);
    return status;
}

static naula_status read_json(const char *host, const char *route, const char *token, cJSON **json,
                              naula_refusal *refusal) {
    forge_reply reply;
    naula_status status = read_reply(host, route, token, &reply, json, refusal);
    naula_forge_reply_release(&reply);
    return status;
}

/** Whether `scopes`, names parted by commas and spaces, holds `name` itself; `public_repo` is not `repo`. */
static int holds_scope(const char *scopes, const char *name) {
    while (*scopes != '\0') {
        size_t length = strcspn(scopes, ", ");
        if (length == strlen(name) && strncmp(scopes, name, length) == 0) {
            return 1;
        }
        scopes += length;
        scopes += strspn(scopes, ", ");
    }
    return 0;
}

/** @implNote The scopes `user/memberships/orgs/{org}` named in its `X-Accepted-OAuth-Scopes` on 2026-12-17. */
static int holds_membership_scope(const char *scopes) {
    static const char *const accepted[] = {"read:org", "write:org", "admin:org", "repo", "user"};
    for (size_t index = 0; index < sizeof accepted / sizeof accepted[0]; index++) {
        if (holds_scope(scopes, accepted[index])) {
            return 1;
        }
    }
    return 0;
}

int naula_github_is_app_token(const char *token) {
    return strncmp(token, "ghs_", 4) == 0;
}

naula_status naula_github_read_person(const char *host, const char *account, const char *token,
                                      github_person *person, naula_refusal *refusal) {
    cJSON *json = NULL;
    forge_reply reply;
    memset(person, 0, sizeof *person);
    naula_status status = read_reply(host, "user", token, &reply, &json, refusal);
    const char *login = json == NULL ? NULL : naula_forge_text_member(json, "login");
    if (status == NAULA_OK && login == NULL) {
        status = naula_forge_refuse_malformed(naula_github_flavor(), refusal, "a user with no login");
    }
    if (status == NAULA_OK) {
        person->own = account != NULL && naula_forge_equals_ignoring_case(login, account);
        person->states_scopes = reply.scopes != NULL;
        person->sees_private = reply.scopes != NULL && holds_scope(reply.scopes, "repo");
        person->sees_memberships = reply.scopes != NULL && holds_membership_scope(reply.scopes);
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    return status == NAULA_NOT_FOUND ? naula_forge_refuse_not_permitted(naula_github_flavor(), refusal) : status;
}

naula_status naula_github_listing_may_hide(void *context, const char *host, const char *token, int *may_hide,
                                           naula_refusal *refusal) {
    github_person person;
    (void)context;
    *may_hide = token != NULL;
    if (token == NULL || naula_github_is_app_token(token)) {
        return NAULA_OK;
    }
    naula_status status = naula_github_read_person(host, NULL, token, &person, refusal);
    *may_hide = status != NAULA_OK || !person.sees_private;
    return status;
}

static int is_forbidden(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_REFUSED &&
           (strcmp(refusal->code, "forbidden") == 0 || strcmp(refusal->code, "forbidden_or_rate_limited") == 0);
}

static uint32_t role_of_membership(const cJSON *json) {
    const char *state = naula_forge_text_member(json, "state");
    const char *role = naula_forge_text_member(json, "role");
    if (state == NULL || strcmp(state, "active") != 0 || role == NULL) {
        return NAULA_ACCOUNT_NONE;
    }
    return strcmp(role, "admin") == 0 ? NAULA_ACCOUNT_OWNER : NAULA_ACCOUNT_MEMBER;
}

/**
 * @implNote The membership route answers 404 for an organisation the person is not in and for an account that is no
 * organisation or does not exist, so a 404 there is told apart by looking the account up. A 403 is `not_permitted`,
 * a definite answer, only for a token whose scopes do not show it may read memberships; any other may be a rate limit.
 */
naula_status naula_github_account_role(void *context, const char *host, const char *account, const char *token,
                                        uint32_t *role, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    cJSON *json = NULL;
    github_person person = {0, 0, 0, 0};
    naula_refusal answer = fresh_refusal();
    (void)context;
    *role = NAULA_ACCOUNT_ABSENT;
    if (!naula_forge_is_writable_name(account)) {
        return naula_forge_refuse_input(naula_github_flavor(), refusal, "the account");
    }
    naula_status status = naula_forge_require_token(naula_github_flavor(), token, refusal);
    if (status == NAULA_OK && naula_github_is_app_token(token)) {
        status = naula_forge_refuse_not_permitted(naula_github_flavor(), refusal);
    }
    if (status == NAULA_OK) {
        status = naula_github_read_person(host, account, token, &person, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (person.own) {
        *role = NAULA_ACCOUNT_OWNER;
        return NAULA_OK;
    }
    snprintf(route, sizeof route, "user/memberships/orgs/%s", account);
    status = read_json(host, route, token, &json, &answer);
    if (status == NAULA_OK) {
        *role = role_of_membership(json);
        cJSON_Delete(json);
        return status;
    }
    if (is_forbidden(status, &answer) && !person.sees_memberships) {
        return naula_forge_refuse_not_permitted(naula_github_flavor(), refusal);
    }
    if (status != NAULA_NOT_FOUND) {
        if (refusal != NULL) {
            *refusal = answer;
        }
        return status;
    }
    snprintf(route, sizeof route, "users/%s", account);
    status = read_json(host, route, token, &json, refusal);
    cJSON_Delete(json);
    *role = status == NAULA_OK ? NAULA_ACCOUNT_NONE : NAULA_ACCOUNT_ABSENT;
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

naula_status naula_github_create_account(void *context, const char *host, const char *account, const char *token,
                                          naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)account;
    (void)token;
    return naula_forge_refuse_unsupported(naula_github_flavor(), refusal, "creating an organisation",
                                          "create the organisation on the host's website, then run naula sync again");
}

naula_status naula_github_rename_account(void *context, const char *host, const char *account, const char *name,
                                          const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)account;
    (void)name;
    (void)token;
    return naula_forge_refuse_unsupported(naula_github_flavor(), refusal, "renaming an account",
                                          "rename the account on the host's website; the next naula sync finds every "
                                          "repo there by number");
}
