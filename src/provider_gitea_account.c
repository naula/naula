#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/provider.h"
#include "provider_gitea_internal.h"

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static naula_status refuse_account(const gitea_target *at, naula_refusal *refusal) {
    return naula_forge_refuse_input(&at->edition->flavor, refusal, "the account or the name");
}

/** One GET of `route`, a 404 answered as NAULA_NOT_FOUND with nothing written to the caller's refusal. */
static naula_status read_json(const gitea_target *at, const char *route, cJSON **json, naula_refusal *refusal) {
    forge_reply reply;
    naula_refusal answer = fresh_refusal();
    *json = NULL;
    naula_status status = naula_gitea_request(at, NULL, route, NULL, FORGE_SMALL_BODY_CAPACITY, &reply, &answer);
    if (status == NAULA_NOT_FOUND) {
        return status;
    }
    if (status != NAULA_OK) {
        if (refusal != NULL) {
            *refusal = answer;
        }
        return status;
    }
    *json = naula_forge_parse_reply(&at->edition->flavor, &reply, &status, refusal);
    naula_forge_reply_release(&reply);
    return status;
}

static naula_status own_login(const gitea_target *at, char *login, size_t capacity, naula_refusal *refusal) {
    cJSON *json = NULL;
    naula_status status = read_json(at, "user", &json, refusal);
    const char *answered = json == NULL ? NULL : naula_forge_text_member(json, "login");
    if (status == NAULA_OK && (answered == NULL || naula_forge_encode_text(answered, 0, login, capacity) == 0)) {
        status = naula_forge_refuse_malformed(&at->edition->flavor, refusal, "a user with no login");
    }
    cJSON_Delete(json);
    return status == NAULA_NOT_FOUND ? naula_forge_refuse_not_permitted(&at->edition->flavor, refusal) : status;
}

static int flag(const cJSON *json, const char *member) {
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, member));
}

static naula_status role_in_organisation(const gitea_target *at, const char *login, const char *account,
                                         uint32_t *role, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    cJSON *json = NULL;
    snprintf(route, sizeof route, "users/%s/orgs/%s/permissions", login, account);
    naula_status status = read_json(at, route, &json, refusal);
    if (status == NAULA_OK) {
        *role = flag(json, "is_owner")                                                  ? NAULA_ACCOUNT_OWNER
                : flag(json, "is_admin") || flag(json, "can_create_repository") || flag(json, "can_write")
                    ? NAULA_ACCOUNT_MEMBER
                    : NAULA_ACCOUNT_NONE;
    }
    cJSON_Delete(json);
    return status == NAULA_NOT_FOUND ? naula_forge_refuse_not_permitted(&at->edition->flavor, refusal) : status;
}

/**
 * @implNote An organisation answers its permissions for the token's person (Gitea 1.16 on, docs/providers.md); an
 * account that is no organisation is a user, which is the person's only when it is his own login.
 */
naula_status naula_gitea_account_role(void *context, const char *host, const char *account, const char *token,
                                      uint32_t *role, naula_refusal *refusal) {
    gitea_target at = {context, host, 0, token};
    char login[FORGE_NAME_LENGTH_LIMIT * 3 + 1];
    char route[FORGE_ROUTE_SIZE];
    cJSON *json = NULL;
    *role = NAULA_ACCOUNT_ABSENT;
    if (!naula_forge_is_writable_name(account)) {
        return refuse_account(&at, refusal);
    }
    naula_status status = naula_forge_require_token(&at.edition->flavor, token, refusal);
    if (status == NAULA_OK) {
        status = own_login(&at, login, sizeof login, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (naula_forge_equals_ignoring_case(login, account)) {
        *role = NAULA_ACCOUNT_OWNER;
        return NAULA_OK;
    }
    snprintf(route, sizeof route, "orgs/%s", account);
    status = read_json(&at, route, &json, refusal);
    cJSON_Delete(json);
    if (status == NAULA_OK) {
        return role_in_organisation(&at, login, account, role, refusal);
    }
    if (status != NAULA_NOT_FOUND) {
        return status;
    }
    snprintf(route, sizeof route, "users/%s", account);
    status = read_json(&at, route, &json, refusal);
    cJSON_Delete(json);
    *role = status == NAULA_OK ? NAULA_ACCOUNT_NONE : NAULA_ACCOUNT_ABSENT;
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static naula_status send_account_write(const gitea_target *at, const char *route, cJSON *body, const char *account,
                                       const char *name, naula_refusal *refusal) {
    forge_reply reply;
    if (body == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = naula_gitea_request(at, "POST", route, body, FORGE_SMALL_BODY_CAPACITY, &reply, refusal);
    cJSON_Delete(body);
    if (status == NAULA_REFUSED && naula_forge_is_name_refusal(reply.status)) {
        status = naula_forge_refuse_name(&at->edition->flavor, reply.status, account, name, refusal);
    } else if (status == NAULA_REFUSED && reply.status == 403) {
        status = naula_forge_refuse_not_permitted(&at->edition->flavor, refusal);
    }
    naula_forge_reply_release(&reply);
    return status;
}

/** Leaves the organisation's visibility to the host's default: a private one hides even its public repositories. */
naula_status naula_gitea_create_account(void *context, const char *host, const char *account, const char *token,
                                        naula_refusal *refusal) {
    gitea_target at = {context, host, 0, token};
    if (!naula_forge_is_writable_name(account)) {
        return refuse_account(&at, refusal);
    }
    naula_status status = naula_forge_require_token(&at.edition->flavor, token, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    return send_account_write(&at, "orgs", naula_forge_text_body("username", account), NULL, account, refusal);
}

/**
 * @implNote The route arrived in Gitea 1.24 and Forgejo 11 (docs/providers.md), and Forgejo states the Gitea API it
 * carries as 1.22 even where it has the route, so no version decides it: a 404 from an organisation that is there is
 * a host without the route, refused `unsupported_operation`.
 */
naula_status naula_gitea_rename_account(void *context, const char *host, const char *account, const char *name,
                                        const char *token, naula_refusal *refusal) {
    gitea_target at = {context, host, 0, token};
    char route[FORGE_ROUTE_SIZE];
    if (!naula_forge_is_writable_name(account) || !naula_forge_is_writable_name(name)) {
        return refuse_account(&at, refusal);
    }
    naula_status status = naula_forge_require_token(&at.edition->flavor, token, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    snprintf(route, sizeof route, "orgs/%s/rename", account);
    status = send_account_write(&at, route, naula_forge_text_body("new_name", name), NULL, name, refusal);
    if (status != NAULA_NOT_FOUND) {
        return status;
    }
    cJSON *json = NULL;
    snprintf(route, sizeof route, "orgs/%s", account);
    naula_status found = read_json(&at, route, &json, refusal);
    cJSON_Delete(json);
    if (found == NAULA_OK) {
        return naula_forge_refuse_unsupported(&at.edition->flavor, refusal, "renaming an organisation",
                                              "rename the organisation on the host's website, or update the host to "
                                              "Gitea 1.24 or Forgejo 11");
    }
    if (found == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "account_missing", "check the account's name", "%s holds no organisation %s",
                     at.edition->flavor.label, account);
        return NAULA_REFUSED;
    }
    return found;
}
