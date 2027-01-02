#include <stddef.h>
#include <string.h>

#include "home_internal.h"
#include "naula/id.h"
#include "naula/memory.h"
#include "repo_file_internal.h"
#include "repo_file_naming.h"
#include "repo_file_rules.h"

static const char *const REFERENCE_FIX =
    "write { \"id\": \"git:<hex>\", \"at\": [ { \"url\": \"https://...\", \"number\": \"<provider>:<number>\" } ] }, or "
    "{ \"url\": \"https://...\" } alone";
static const char *const ORG_NAME_FIX = "use lowercase words joined by single hyphens or dots, for example \"spisor\"";
static const char *const PROJECT_FIX = "describe each project in one line, keyed by a lowercase project folder name";

static naula_status refuse_with_inner(naula_status status, const naula_refusal *inner, const member_path *path,
                                      const char *fallback_fix, naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    return repo_file_refuse(refusal, path, inner->fix != NULL ? inner->fix : fallback_fix, "%s", inner->detail);
}

static naula_status refuse_id(const char *id, const member_path *path, naula_refusal *refusal) {
    naula_id parsed;
    memset(&parsed, 0, sizeof parsed);
    parsed.size = sizeof parsed;
    naula_refusal inner;
    memset(&inner, 0, sizeof inner);
    inner.size = sizeof inner;
    naula_status status = naula_id_parse(id, strlen(id), &parsed, &inner);
    if (status == NAULA_OK) {
        naula_id_release(&parsed);
        return repo_file_refuse(refusal, path, REFERENCE_FIX, "is not an id");
    }
    return refuse_with_inner(status, &inner, path, REFERENCE_FIX, refusal);
}

static naula_status read_id(const cJSON *id, const member_path *path, naula_reference *reference,
                            naula_refusal *refusal) {
    if (!cJSON_IsString(id) || id->valuestring == NULL) {
        return repo_file_refuse(refusal, path, REFERENCE_FIX, "is not a string");
    }
    if (!repo_file_is_reference_id(id->valuestring)) {
        return refuse_id(id->valuestring, path, refusal);
    }
    reference->id = naula_memory_duplicate_text(id->valuestring);
    return reference->id == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** A place as an object, or as the text a file of the past holds, which repo_file.c refuses in the current format. */
static naula_status read_place(const cJSON *json, const member_path *path, naula_place *place,
                               naula_refusal *refusal) {
    place->size = sizeof *place;
    int is_text = cJSON_IsString(json) && json->valuestring != NULL;
    naula_status status = is_text ? NAULA_OK : repo_file_check_schema_members(json, path, REPO_FILE_PLACE, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    naula_refusal inner;
    memset(&inner, 0, sizeof inner);
    inner.size = sizeof inner;
    status = is_text ? naula_place_parse(json->valuestring, place, &inner) : naula_place_from_json(json, place, &inner);
    return status == NAULA_OK ? NAULA_OK : refuse_with_inner(status, &inner, path, REFERENCE_FIX, refusal);
}

static int is_same_text(const char *one, const char *other) {
    return one != NULL && other != NULL && strcmp(one, other) == 0;
}

/** Refuses the place at `index` where one before it has its address, or what confirms it, already. */
static naula_status refuse_repeated_place(const naula_reference *reference, size_t index, const member_path *path,
                                          naula_refusal *refusal) {
    const naula_place *place = &reference->at[index];
    char *text = naula_place_text(place);
    naula_status status = text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t before = 0; status == NAULA_OK && before < index; before++) {
        char *other = naula_place_text(&reference->at[before]);
        if (other == NULL) {
            status = NAULA_OUT_OF_MEMORY;
        } else if (is_same_text(other, text) || is_same_text(reference->at[before].url, place->url)) {
            status = repo_file_refuse(refusal, path, "name each place once, its number beside its address",
                                      "repeats the number or the address of a place listed before it");
        }
        naula_memory_release(other);
    }
    naula_memory_release(text);
    return status;
}

static naula_status read_at(const cJSON *at, const member_path *path, naula_reference *reference,
                            naula_refusal *refusal) {
    int count = cJSON_GetArraySize(at);
    if (!cJSON_IsArray(at) || count < REPO_FILE_LEAST_PLACES) {
        return repo_file_refuse(refusal, path, REFERENCE_FIX, "is not a list of at least one place");
    }
    reference->at = repo_file_allocate_array((size_t)count, sizeof *reference->at);
    if (reference->at == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    reference->at_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *place = at->child; place != NULL; place = place->next, index++) {
        member_path place_path = member_path_index(path, index);
        naula_status status = read_place(place, &place_path, &reference->at[index], refusal);
        if (status == NAULA_OK && cJSON_IsObject(place)) {
            status = refuse_repeated_place(reference, index, &place_path, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status read_url(const cJSON *url, const member_path *path, naula_reference *reference,
                             naula_refusal *refusal) {
    if (!cJSON_IsString(url) || url->valuestring == NULL) {
        return repo_file_refuse(refusal, path, REFERENCE_FIX, "is not a string");
    }
    if (!naula_home_is_git_url(url->valuestring)) {
        return repo_file_refuse(refusal, path, REFERENCE_FIX, NAULA_HOME_ADDRESS_FAULT);
    }
    reference->url = naula_memory_duplicate_text(url->valuestring);
    return reference->url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status check_at_presence(const cJSON *at, const naula_reference *reference, const member_path *path,
                                      naula_refusal *refusal) {
    member_path at_path = member_path_child(path, "at");
    int names_git = reference->id != NULL && repo_file_names_git(reference->id);
    if (names_git && at == NULL) {
        return repo_file_refuse(refusal, &at_path, REFERENCE_FIX,
                                "is missing: a git id needs the places to start from");
    }
    if (!names_git && at != NULL) {
        return repo_file_refuse(refusal, &at_path, REFERENCE_FIX, "is given for a repo with no home to look in");
    }
    return NAULA_OK;
}

naula_status repo_file_read_reference(const cJSON *object, const member_path *path, naula_reference *reference,
                                      naula_refusal *refusal) {
    reference->size = sizeof *reference;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(object, "id");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(object, "url");
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(object, "at");
    if ((id == NULL) == (url == NULL)) {
        return repo_file_refuse(refusal, path, REFERENCE_FIX, "names %s", id == NULL ? "neither an id nor a url"
                                                                                     : "both an id and a url");
    }
    member_path child = member_path_child(path, id != NULL ? "id" : "url");
    naula_status status =
        id != NULL ? read_id(id, &child, reference, refusal) : read_url(url, &child, reference, refusal);
    if (status == NAULA_OK) {
        status = check_at_presence(at, reference, path, refusal);
    }
    if (status == NAULA_OK && at != NULL) {
        member_path at_path = member_path_child(path, "at");
        status = read_at(at, &at_path, reference, refusal);
    }
    return status;
}

static naula_status read_reference_object(const cJSON *json, const member_path *path, naula_reference *reference,
                                          naula_refusal *refusal) {
    reference->size = sizeof *reference;
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_ORG_REFERENCE, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_reference(json, path, reference, refusal);
    }
    if (status != NAULA_OK || reference->id == NULL || repo_file_is_org_reference_id(reference->id)) {
        return status;
    }
    member_path id_path = member_path_child(path, "id");
    if (repo_file_names_local(reference->id)) {
        return repo_file_refuse(refusal, &id_path, REFERENCE_FIX, "is local:, which can never hold an org's rules");
    }
    return repo_file_refuse(refusal, &id_path, REFERENCE_FIX,
                            "names a part of a repo, where an org's rules are a whole repo");
}

int repo_file_is_one_line(const char *text) {
    return text[0] != '\0' && strpbrk(text, "\r\n") == NULL;
}

naula_status repo_file_read_projects(const cJSON *projects, const member_path *path, naula_org_declaration *org,
                                     naula_refusal *refusal) {
    naula_status status = repo_file_check_members(projects, path, NULL, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t count = (size_t)cJSON_GetArraySize(projects);
    org->project_names = repo_file_allocate_array(count, sizeof *org->project_names);
    org->project_descriptions = repo_file_allocate_array(count, sizeof *org->project_descriptions);
    if (count > 0 && (org->project_names == NULL || org->project_descriptions == NULL)) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->project_count = count;
    size_t index = 0;
    for (const cJSON *project = projects->child; project != NULL; project = project->next, index++) {
        member_path project_path = member_path_child(path, project->string);
        if (!repo_file_is_import_name(project->string) || !cJSON_IsString(project) ||
            !repo_file_is_one_line(project->valuestring)) {
            return repo_file_refuse(refusal, &project_path, PROJECT_FIX, "is out of shape");
        }
        org->project_names[index] = naula_memory_duplicate_text(project->string);
        org->project_descriptions[index] = naula_memory_duplicate_text(project->valuestring);
        if (org->project_names[index] == NULL || org->project_descriptions[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status read_account(const cJSON *json, const member_path *path, naula_home *account,
                                 naula_refusal *refusal) {
    account->size = sizeof *account;
    naula_status checked = repo_file_check_members(json, path, NULL, refusal);
    if (checked != NAULA_OK) {
        return checked;
    }
    naula_refusal inner;
    memset(&inner, 0, sizeof inner);
    inner.size = sizeof inner;
    naula_status status = naula_home_from_json(json, account, &inner);
    if (status != NAULA_OK) {
        return refuse_with_inner(status, &inner, path, REFERENCE_FIX, refusal);
    }
    if (account->kind != NAULA_HOME_PROVIDER) {
        return repo_file_refuse(refusal, path, "name an account as { \"provider\", \"account\" }",
                                "an org owns accounts on a provider, not a domain or a url");
    }
    return NAULA_OK;
}

static const char *const PLACEMENT_FIX =
    "name an account as { \"provider\" }, adding \"host\" off the provider's own host and \"account\" only where "
    "it is not the org's name";

/**
 * An `accounts` entry, its `account` defaulting to the org's name: the entry is read with that name filled in and its
 * `in` taken out, so it meets every rule a stated account does.
 */
static naula_status read_placement(const cJSON *json, const member_path *path, const char *org_name,
                                   naula_home *account, naula_placement *placement, naula_refusal *refusal) {
    placement->size = sizeof *placement;
    account->size = sizeof *account;
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_PLACEMENT, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const cJSON *in = cJSON_GetObjectItemCaseSensitive(json, "in");
    if (in != NULL && (!cJSON_IsString(in) || in->valuestring == NULL || strcmp(in->valuestring, "parent") != 0)) {
        member_path in_path = member_path_child(path, "in");
        return repo_file_refuse(refusal, &in_path, "write \"in\": \"parent\", or leave in out", "is not \"parent\"");
    }
    placement->in_parent = in != NULL;
    const cJSON *rename = cJSON_GetObjectItemCaseSensitive(json, "rename");
    const char *chosen = cJSON_IsString(rename) ? rename->valuestring : NULL;
    if (rename != NULL && (chosen == NULL || (strcmp(chosen, "account") != 0 && strcmp(chosen, "transfer") != 0))) {
        member_path rename_path = member_path_child(path, "rename");
        return repo_file_refuse(refusal, &rename_path, "write \"rename\": \"account\" or \"transfer\", or leave it out",
                                "is neither \"account\" nor \"transfer\"");
    }
    placement->rename = chosen == NULL                   ? NAULA_PLACEMENT_RENAME_DEFAULT
                        : strcmp(chosen, "account") == 0 ? NAULA_PLACEMENT_RENAME_ACCOUNT
                                                         : NAULA_PLACEMENT_RENAME_TRANSFER;
    placement->account_stated = cJSON_GetObjectItemCaseSensitive(json, "account") != NULL;
    cJSON *filled = cJSON_Duplicate(json, 1);
    if (filled == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(filled, "in");
    cJSON_DeleteItemFromObjectCaseSensitive(filled, "rename");
    if (!placement->account_stated && cJSON_AddStringToObject(filled, "account", org_name) == NULL) {
        cJSON_Delete(filled);
        return NAULA_OUT_OF_MEMORY;
    }
    status = read_account(filled, path, account, refusal);
    cJSON_Delete(filled);
    return status;
}

static naula_status read_accounts(const cJSON *accounts, const member_path *path, naula_org_declaration *org,
                                  naula_refusal *refusal) {
    int count = cJSON_GetArraySize(accounts);
    if (!cJSON_IsArray(accounts)) {
        return repo_file_refuse(refusal, path, PLACEMENT_FIX, "is not a list");
    }
    org->accounts = repo_file_allocate_array((size_t)count, sizeof *org->accounts);
    org->placements = repo_file_allocate_array((size_t)count, sizeof *org->placements);
    if (count > 0 && (org->accounts == NULL || org->placements == NULL)) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->account_count = (size_t)count;
    org->placement_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *account = accounts->child; account != NULL; account = account->next, index++) {
        member_path account_path = member_path_index(path, index);
        org->placements[index].account_index = index;
        naula_status status = read_placement(account, &account_path, org->name, &org->accounts[index],
                                             &org->placements[index], refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static const char *const REGISTRY_FIX = "name the maven group the org publishes under, for example \"com.spisor\"";

static naula_status read_org_registries(const cJSON *registries, const member_path *path, naula_org_declaration *org,
                                        naula_refusal *refusal) {
    naula_status status = repo_file_check_schema_members(registries, path, REPO_FILE_REGISTRIES, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_text(registries, path, "npm", repo_file_is_npm_scope, REPO_FILE_NPM_SCOPE_FIX,
                                     &org->registry_npm, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(registries, path, "maven", repo_file_is_registry, REGISTRY_FIX,
                                     &org->registry_maven, refusal);
    }
    return status;
}

static const char *const RULES_FIX =
    "write the rules file's path inside this repo, for example \"RULES.md\", or { \"repo\": { \"id\", \"at\" }, "
    "\"path\" } for a file in another repo of the org";

static naula_status read_reference_object(const cJSON *json, const member_path *path, naula_reference *reference,
                                          naula_refusal *refusal);

static naula_status read_rules(const cJSON *rules, const member_path *path, naula_org_declaration *org,
                               naula_refusal *refusal) {
    if (cJSON_IsString(rules)) {
        if (rules->valuestring == NULL || !repo_file_is_relative_path(rules->valuestring)) {
            return repo_file_refuse(refusal, path, RULES_FIX, "is not a relative path");
        }
        org->rules = naula_memory_duplicate_text(rules->valuestring);
        return org->rules == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_status status = repo_file_check_schema_members(rules, path, REPO_FILE_RULES_IN_REPO, refusal);
    if (status == NAULA_OK) {
        status = repo_file_require(rules, path, "repo", RULES_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(rules, path, "path", RULES_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(rules, path, "path", repo_file_is_relative_path, RULES_FIX, &org->rules, refusal);
    }
    if (status == NAULA_OK) {
        org->rules_repo = repo_file_allocate_array(1, sizeof *org->rules_repo);
        status = org->rules_repo == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        member_path repo_path = member_path_child(path, "repo");
        status = read_reference_object(cJSON_GetObjectItemCaseSensitive(rules, "repo"), &repo_path, org->rules_repo,
                                       refusal);
    }
    return status;
}

static naula_status read_hold(const cJSON *hold, const member_path *path, naula_org_declaration *org,
                              naula_refusal *refusal) {
    int count = cJSON_GetArraySize(hold);
    if (!cJSON_IsArray(hold) || org->parent != NULL) {
        return repo_file_refuse(refusal, path, "keep hold in the top org only, as a list of { id, at }",
                                org->parent != NULL ? "is given in an org that has a parent" : "is not a list");
    }
    org->hold = repo_file_allocate_array((size_t)count, sizeof *org->hold);
    if (count > 0 && org->hold == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->hold_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *held = hold->child; held != NULL; held = held->next, index++) {
        member_path held_path = member_path_index(path, index);
        naula_status status = read_reference_object(held, &held_path, &org->hold[index], refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status read_parent(const cJSON *parent, const member_path *path, naula_org_declaration *org,
                                naula_refusal *refusal) {
    org->parent = repo_file_allocate_array(1, sizeof *org->parent);
    if (org->parent == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->parent->size = sizeof *org->parent;
    return read_reference_object(parent, path, org->parent, refusal);
}

static int same_optional_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

/**
 * A `suborgs` entry's placement `"in": "parent"` that states no account lives in the parent's own account on that
 * provider and host, so it is filled with that account and every reader of `accounts` sees where its repos are.
 */
static naula_status fill_parent_accounts(const naula_org_declaration *parent, naula_org_declaration *suborg) {
    for (size_t index = 0; index < suborg->placement_count; index++) {
        const naula_placement *placement = &suborg->placements[index];
        naula_home *account = &suborg->accounts[placement->account_index];
        if (!placement->in_parent || placement->account_stated) {
            continue;
        }
        for (size_t entry = 0; entry < parent->account_count; entry++) {
            const naula_home *own = &parent->accounts[entry];
            if (same_optional_text(own->provider, account->provider) && same_optional_text(own->host, account->host)) {
                char *copy = naula_memory_duplicate_text(own->account);
                if (copy == NULL) {
                    return NAULA_OUT_OF_MEMORY;
                }
                naula_memory_release(account->account);
                account->account = copy;
                break;
            }
        }
    }
    return NAULA_OK;
}

static naula_status read_suborgs(const cJSON *suborgs, const member_path *path, naula_org_declaration *org,
                                 naula_refusal *refusal) {
    naula_status status = repo_file_check_members(suborgs, path, NULL, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t count = (size_t)cJSON_GetArraySize(suborgs);
    org->suborgs = repo_file_allocate_array(count, sizeof *org->suborgs);
    if (count > 0 && org->suborgs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->suborg_count = count;
    size_t index = 0;
    for (const cJSON *suborg = suborgs->child; suborg != NULL && status == NAULA_OK; suborg = suborg->next, index++) {
        member_path suborg_path = member_path_child(path, suborg->string);
        org->suborgs[index].size = sizeof org->suborgs[index];
        status = repo_file_read_org(suborg, &suborg_path, suborg->string, &org->suborgs[index], refusal);
        if (status == NAULA_OK) {
            status = fill_parent_accounts(org, &org->suborgs[index]);
        }
    }
    return status;
}

static naula_status read_adoption(const cJSON *adoption, const member_path *path, naula_org_declaration *org,
                                  naula_refusal *refusal) {
    if (!cJSON_IsString(adoption) || adoption->valuestring == NULL || strcmp(adoption->valuestring, "required") != 0) {
        return repo_file_refuse(refusal, path, "write \"adoption\": \"required\", or leave adoption out",
                                "is not \"required\"");
    }
    org->adoption_required = 1;
    return NAULA_OK;
}

static naula_status read_repo_names(const cJSON *names, const member_path *path, naula_org_declaration *org,
                                    naula_refusal *refusal) {
    if (!cJSON_IsString(names) || names->valuestring == NULL || strcmp(names->valuestring, "products") != 0) {
        return repo_file_refuse(refusal, path, "write \"repoNames\": \"products\", or leave repoNames out",
                                "is not \"products\"");
    }
    org->repo_names_are_products = 1;
    return NAULA_OK;
}

static const char *const VISIBILITY_FIX = "write \"visibility\": \"public\" or \"private\", or leave visibility out";
static const char *const RESOURCES_FIX = "list the names of the org's resource repos, each once";

static naula_status read_visibility(const cJSON *visibility, const member_path *path, naula_org_declaration *org,
                                    naula_refusal *refusal) {
    const char *text = cJSON_IsString(visibility) ? visibility->valuestring : NULL;
    if (text != NULL && strcmp(text, "public") == 0) {
        org->visibility = NAULA_ORG_VISIBILITY_PUBLIC;
    } else if (text != NULL && strcmp(text, "private") == 0) {
        org->visibility = NAULA_ORG_VISIBILITY_PRIVATE;
    } else {
        return repo_file_refuse(refusal, path, VISIBILITY_FIX, "is neither \"public\" nor \"private\"");
    }
    return NAULA_OK;
}

static int is_listed_earlier(const cJSON *list, const cJSON *item);

static naula_status read_resources(const cJSON *resources, const member_path *path, naula_org_declaration *org,
                                   naula_refusal *refusal) {
    if (!cJSON_IsArray(resources)) {
        return repo_file_refuse(refusal, path, RESOURCES_FIX, "is not a list");
    }
    size_t count = (size_t)cJSON_GetArraySize(resources);
    if (count == 0) {
        return repo_file_refuse(refusal, path, RESOURCES_FIX, "is empty; leave resources out instead");
    }
    org->resources = repo_file_allocate_array(count, sizeof *org->resources);
    if (org->resources == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t index = 0;
    for (const cJSON *item = resources->child; item != NULL; item = item->next, index++) {
        member_path item_path = member_path_index(path, index);
        if (!cJSON_IsString(item) || item->valuestring == NULL || !repo_file_is_import_name(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, RESOURCES_FIX, "is not a repo's name");
        }
        if (is_listed_earlier(resources, item)) {
            return repo_file_refuse(refusal, &item_path, RESOURCES_FIX, "repeats an entry listed before it");
        }
        org->resources[org->resource_count] = naula_memory_duplicate_text(item->valuestring);
        if (org->resources[org->resource_count++] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static int is_listed_earlier(const cJSON *list, const cJSON *item) {
    for (const cJSON *earlier = list->child; earlier != item; earlier = earlier->next) {
        if (strcmp(earlier->valuestring, item->valuestring) == 0) {
            return 1;
        }
    }
    return 0;
}

static const char *const INCOMING_FIX =
    "list the ids (git:<hex>) of the repos this org agrees to receive, and the accounts "
    "({ \"provider\", \"account\" }) no org holds that its repos may name, each once";

static int is_same_account(const naula_home *left, const naula_home *right) {
    return strcmp(left->provider, right->provider) == 0 && strcmp(left->account, right->account) == 0 &&
           ((left->host == NULL && right->host == NULL) ||
            (left->host != NULL && right->host != NULL && strcmp(left->host, right->host) == 0));
}

static naula_status read_incoming_id(const cJSON *incoming, const cJSON *item, const member_path *path,
                                     naula_org_declaration *org, naula_refusal *refusal) {
    if (item->valuestring == NULL || !repo_file_is_org_reference_id(item->valuestring)) {
        return repo_file_refuse(refusal, path, INCOMING_FIX, "is not a repo's id");
    }
    if (is_listed_earlier(incoming, item)) {
        return repo_file_refuse(refusal, path, INCOMING_FIX, "repeats an entry listed before it");
    }
    org->incoming[org->incoming_count] = naula_memory_duplicate_text(item->valuestring);
    return org->incoming[org->incoming_count++] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_incoming_account(const cJSON *item, const member_path *path, naula_org_declaration *org,
                                          naula_refusal *refusal) {
    naula_home *account = &org->incoming_accounts[org->incoming_account_count++];
    naula_status status = read_account(item, path, account, refusal);
    if (status == NAULA_OK && account->account == NULL) {
        return repo_file_refuse(refusal, path, INCOMING_FIX, "names no account");
    }
    for (size_t index = 0; status == NAULA_OK && index + 1 < org->incoming_account_count; index++) {
        if (is_same_account(&org->incoming_accounts[index], account)) {
            return repo_file_refuse(refusal, path, INCOMING_FIX, "repeats an entry listed before it");
        }
    }
    return status;
}

static naula_status read_incoming(const cJSON *incoming, const member_path *path, naula_org_declaration *org,
                                  naula_refusal *refusal) {
    if (!cJSON_IsArray(incoming)) {
        return repo_file_refuse(refusal, path, INCOMING_FIX, "is not a list");
    }
    size_t count = (size_t)cJSON_GetArraySize(incoming);
    if (count == 0) {
        return repo_file_refuse(refusal, path, INCOMING_FIX, "is empty; leave incoming out instead");
    }
    org->incoming = repo_file_allocate_array(count, sizeof *org->incoming);
    org->incoming_accounts = repo_file_allocate_array(count, sizeof *org->incoming_accounts);
    if (org->incoming == NULL || org->incoming_accounts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t index = 0;
    naula_status status = NAULA_OK;
    for (const cJSON *item = incoming->child; item != NULL && status == NAULA_OK; item = item->next, index++) {
        member_path item_path = member_path_index(path, index);
        if (cJSON_IsString(item)) {
            status = read_incoming_id(incoming, item, &item_path, org, refusal);
        } else if (cJSON_IsObject(item)) {
            status = read_incoming_account(item, &item_path, org, refusal);
        } else {
            status = repo_file_refuse(refusal, &item_path, INCOMING_FIX, "is neither a repo's id nor an account");
        }
    }
    return status;
}

static const char *const MEMBERS_FIX =
    "list the ids (git:<hex>) of the parent's repos that belong to this sub-org, each once";

static naula_status read_members(const cJSON *members, const member_path *path, naula_org_declaration *org,
                                 naula_refusal *refusal) {
    if (!cJSON_IsArray(members)) {
        return repo_file_refuse(refusal, path, MEMBERS_FIX, "is not a list");
    }
    size_t count = (size_t)cJSON_GetArraySize(members);
    if (count == 0) {
        return repo_file_refuse(refusal, path, MEMBERS_FIX, "is empty; leave members out instead");
    }
    org->members = repo_file_allocate_array(count, sizeof *org->members);
    if (org->members == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t index = 0;
    for (const cJSON *item = members->child; item != NULL; item = item->next, index++) {
        member_path item_path = member_path_index(path, index);
        if (!cJSON_IsString(item) || item->valuestring == NULL || !repo_file_is_org_reference_id(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, MEMBERS_FIX, "is not a repo's id");
        }
        if (is_listed_earlier(members, item)) {
            return repo_file_refuse(refusal, &item_path, MEMBERS_FIX, "repeats an entry listed before it");
        }
        org->members[org->member_count] = naula_memory_duplicate_text(item->valuestring);
        if (org->members[org->member_count++] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static const char *const STANDARDS_REPOS_FIX =
    "list each repo whose required standards the org's repos implement once, as { \"id\": \"git:<root of the repo>\", "
    "\"at\": [ ... ] }";

static naula_status read_standards_repo(const cJSON *json, const member_path *path, naula_org_declaration *org,
                                        size_t index, naula_refusal *refusal) {
    naula_reference *repos = org->standards;
    repos[index].size = sizeof repos[index];
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_STANDARDS_REPO, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_standards_repo(json, path, STANDARDS_REPOS_FIX, &repos[index], refusal);
    }
    size_t earlier = status == NAULA_OK ? repo_file_index_of_text(repos, sizeof *repos, offsetof(naula_reference, id),
                                                                   index, repos[index].id)
                                        : index;
    if (earlier == index) {
        return status;
    }
    member_path id_path = member_path_child(path, "id");
    return repo_file_refuse(refusal, &id_path, STANDARDS_REPOS_FIX, "names the repo standards[%zu] names", earlier);
}

static naula_status read_standards_repos(const cJSON *list, const member_path *path, naula_org_declaration *org,
                                         naula_refusal *refusal) {
    int count = cJSON_GetArraySize(list);
    if (!cJSON_IsArray(list) || count < 1) {
        return repo_file_refuse(refusal, path, STANDARDS_REPOS_FIX, "is not a list of at least one repo");
    }
    org->standards = repo_file_allocate_array((size_t)count, sizeof *org->standards);
    if (org->standards == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->standard_count = (size_t)count;
    size_t index = 0;
    naula_status status = NAULA_OK;
    for (const cJSON *repo = list->child; repo != NULL && status == NAULA_OK; repo = repo->next, index++) {
        member_path repo_path = member_path_index(path, index);
        status = read_standards_repo(repo, &repo_path, org, index, refusal);
    }
    return status;
}

typedef naula_status (*org_member_reader)(const cJSON *member, const member_path *path, naula_org_declaration *org,
                                          naula_refusal *refusal);

static naula_status read_optional(const cJSON *json, const member_path *path, const char *name,
                                  org_member_reader reader, naula_org_declaration *org, naula_refusal *refusal) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(json, name);
    if (member == NULL) {
        return NAULA_OK;
    }
    member_path child = member_path_child(path, name);
    return reader(member, &child, org, refusal);
}

static naula_status read_org_name(const cJSON *json, const member_path *path, const char *suborg_name,
                                  naula_org_declaration *org, naula_refusal *refusal) {
    if (suborg_name == NULL) {
        naula_status status = repo_file_require(json, path, "name", ORG_NAME_FIX, refusal);
        return status != NAULA_OK ? status
                                  : repo_file_read_text(json, path, "name", repo_file_is_import_name, ORG_NAME_FIX,
                                                        &org->name, refusal);
    }
    if (!repo_file_is_import_name(suborg_name)) {
        return repo_file_refuse(refusal, path, ORG_NAME_FIX, "is not an org name");
    }
    org->name = naula_memory_duplicate_text(suborg_name);
    return org->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status repo_file_read_org(const cJSON *json, const member_path *path, const char *suborg_name,
                                naula_org_declaration *org, naula_refusal *refusal) {
    naula_status status =
        repo_file_check_schema_members(json, path, suborg_name == NULL ? REPO_FILE_ORG : REPO_FILE_SUBORG, refusal);
    if (status == NAULA_OK) {
        status = read_org_name(json, path, suborg_name, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "parent", read_parent, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "accounts", read_accounts, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "registries", read_org_registries, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "rules", read_rules, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "projects", repo_file_read_projects, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "suborgs", read_suborgs, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "naming", repo_file_read_naming, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "standards", read_standards_repos, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "adoption", read_adoption, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "repoNames", read_repo_names, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "visibility", read_visibility, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "resources", read_resources, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "incoming", read_incoming, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "hold", read_hold, org, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional(json, path, "members", read_members, org, refusal);
    }
    return status;
}

naula_status repo_file_read_membership(const cJSON *json, const member_path *path, naula_reference *reference,
                                       naula_refusal *refusal) {
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_ORG_MEMBERSHIP, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    member_path child = member_path_child(path, "memberOf");
    return read_reference_object(cJSON_GetObjectItemCaseSensitive(json, "memberOf"), &child, reference, refusal);
}

int repo_file_is_reference_id(const char *text) {
    return naula_id_is_valid(text, strlen(text));
}

int repo_file_is_org_reference_id(const char *text) {
    return repo_file_names_git(text) && repo_file_is_own_id(text);
}
