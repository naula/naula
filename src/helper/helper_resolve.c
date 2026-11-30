#include <string.h>

#include "helper.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define PLACE_LIMIT 32

void helper_print_refusal(const char *prefix, const naula_refusal *refusal) {
    fprintf(stderr, "%s: %s: %s\n", prefix, refusal->code, refusal->detail);
    if (refusal->fix != NULL) {
        fprintf(stderr, "  fix: %s\n", refusal->fix);
    }
}

naula_status helper_open_context(helper *session, naula_refusal *refusal) {
    if (session->context_open) {
        return NAULA_OK;
    }
    naula_status status = cli_context_open(&session->arguments, &session->context, refusal);
    session->context_open = status == NAULA_OK;
    return status;
}

naula_status helper_git(const helper *session, const char *const *arguments, naula_run_result *result,
                        naula_refusal *refusal) {
    return cli_git(session->git_dir, arguments, result, refusal);
}

typedef struct place_list {
    naula_place places[PLACE_LIMIT];
    size_t count;
} place_list;

static void release_places(place_list *list) {
    for (size_t index = 0; index < list->count; index++) {
        naula_place_release(&list->places[index]);
    }
    list->count = 0;
}

static int lists_place(const place_list *list, const naula_place *place) {
    for (size_t index = 0; index < list->count; index++) {
        const naula_place *known = &list->places[index];
        if (known->kind == place->kind && known->number == place->number &&
            naula_resolver_equals_ignoring_case(known->provider, place->provider) &&
            naula_resolver_equals_ignoring_case(known->host, place->host) &&
            naula_resolver_equals_ignoring_case(known->domain, place->domain) &&
            naula_resolver_equals_ignoring_case(known->url, place->url)) {
            return 1;
        }
    }
    return 0;
}

static naula_status add_place(place_list *list, const char *word, const char *host, uint64_t number) {
    if (list->count == PLACE_LIMIT) {
        return NAULA_OK;
    }
    naula_place *place = &list->places[list->count];
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    place->kind = NAULA_HOME_PROVIDER;
    place->provider = naula_memory_duplicate_text(word);
    place->host = host == NULL ? NULL : naula_memory_duplicate_text(host);
    place->number = number;
    if (place->provider == NULL || (host != NULL && place->host == NULL)) {
        naula_place_release(place);
        return NAULA_OUT_OF_MEMORY;
    }
    if (lists_place(list, place)) {
        naula_place_release(place);
    } else {
        list->count++;
    }
    return NAULA_OK;
}

/** The number each provider home of the checkout's repo.json answers for its `name`; one answering none is left out. */
static naula_status places_from_homes(helper *session, place_list *list) {
    if (session->work_tree == NULL) {
        return NAULA_OK;
    }
    naula_repo_file file;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = cli_read_repo_file(session->work_tree, &file, &ignored);
    if (status != NAULA_OK) {
        naula_repo_file_release(&file);
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && file.name != NULL && index < file.home_count; index++) {
        const naula_home *home = &file.homes[index];
        const naula_provider *provider = home->kind == NAULA_HOME_PROVIDER
                                             ? naula_providers_find(session->context.providers, home->provider, &ignored)
                                             : NULL;
        uint64_t number = 0;
        if (provider != NULL &&
            provider->find(provider->context, home->host, home->account, file.name,
                           cli_credentials_token(session->context.credentials, home->provider, home->host), &number,
                           &ignored) == NAULA_OK &&
            number != 0) {
            status = add_place(list, home->provider, home->host, number);
        }
    }
    naula_repo_file_release(&file);
    return status;
}

/** One `naula-at` value of the remote: refused unless it is a place naula reads. */
static naula_status add_recorded_place(place_list *list, const char *text, naula_refusal *refusal) {
    if (list->count == PLACE_LIMIT) {
        return NAULA_OK;
    }
    naula_place *place = &list->places[list->count];
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    naula_refusal heard = cli_fresh_refusal();
    naula_status status = naula_place_parse(text, place, &heard);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        naula_refuse(refusal, "remote-at-invalid", "write each naula-at of the remote as a place, such as github:123",
                     "the remote's naula-at \"%.200s\" is no place: %s", text, heard.detail);
        return NAULA_REFUSED;
    }
    if (lists_place(list, place)) {
        naula_place_release(place);
    } else {
        list->count++;
    }
    return NAULA_OK;
}

/**
 * The `at` naula kept as the remote's `naula-at` when it cloned the checkout, or a person gave with
 * `git clone --config`: the only record of the id the helper takes, since one another consumer wrote may name a copy.
 */
static naula_status places_from_remote(helper *session, place_list *list, naula_refusal *refusal) {
    if (session->git_dir == NULL || session->remote[0] == '\0') {
        return NAULA_OK;
    }
    char *key = cli_format("remote.%s.naula-at", session->remote);
    const char *arguments[] = {"config", "--get-all", key, NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    naula_status status = key == NULL ? NAULA_OUT_OF_MEMORY
                                      : naula_git_run(session->git_dir, arguments, NULL, 0, &result, refusal);
    naula_memory_release(key);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *line = result.exit_code == 0 ? result.output : ""; status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        char saved = line[length];
        line[length] = '\0';
        status = length == 0 ? NAULA_OK : add_recorded_place(list, line, refusal);
        line[length] = saved;
        line += length;
        line += strspn(line, "\r\n");
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status resolve_from(helper *session, place_list *list, naula_refusal *refusal) {
    char id_text[80];
    snprintf(id_text, sizeof id_text, "git:%s", session->id_hex);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = id_text;
    reference.at = list->places;
    reference.at_count = list->count;
    naula_status status = cli_resolve(&session->context, &reference, &session->resolution, refusal);
    if (status != NAULA_OK) {
        cli_print_verdicts(&session->resolution);
        cli_print_questions(&session->context);
        return status;
    }
    const naula_repository *serving = cli_serving_repository(&session->resolution);
    if (serving == NULL || !cli_clone_url_is_allowed(serving->clone_url)) {
        cli_print_verdicts(&session->resolution);
        naula_refuse(refusal, "clone-url-refused", "run again once a home serving the true tip answers an https url",
                     "no home serving the true tip of git:%s answers a url naula hands to git", session->id_hex);
        return NAULA_REFUSED;
    }
    for (size_t index = 0; index < session->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &session->resolution.verdicts[index];
        if (strcmp(verdict->code, "home-unheard") == 0 || strcmp(verdict->code, "homes-diverged") == 0 ||
            strcmp(verdict->code, "stale") == 0) {
            char *text = naula_place_text(&verdict->home);
            fprintf(stderr, "naula: warning %s: %s: %s\n", verdict->code, text == NULL ? "(home)" : text,
                    verdict->detail);
            naula_memory_release(text);
        }
    }
    session->resolved = 1;
    session->url = serving->clone_url;
    return NAULA_OK;
}

naula_status helper_resolve(helper *session, naula_refusal *refusal) {
    if (session->resolved) {
        return NAULA_OK;
    }
    if (session->resolution.size != 0) {
        naula_resolution_release(&session->resolution);
    }
    naula_status status = helper_open_context(session, refusal);
    place_list *list = status == NAULA_OK ? naula_memory_allocate(sizeof *list) : NULL;
    if (status == NAULA_OK && list == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        list->count = 0;
        status = places_from_remote(session, list, refusal);
    }
    if (status == NAULA_OK && list->count == 0) {
        status = places_from_homes(session, list);
    }
    if (status == NAULA_OK && list->count == 0) {
        naula_refuse(refusal, "no-homes-known",
                     "clone it with naula clone <home>, which records where it lives, or name a home: git clone "
                     "--config remote.origin.naula-at=<provider>:<number> naula::git:<hex>",
                     "neither the remote's naula-at nor the checkout's repo.json names a home of git:%s",
                     session->id_hex);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = resolve_from(session, list, refusal);
    }
    if (list != NULL) {
        release_places(list);
        naula_memory_release(list);
    }
    return status;
}

void helper_release(helper *session) {
    for (size_t index = 0; index < session->ref_count; index++) {
        naula_memory_release(session->refs[index].name);
        naula_memory_release(session->refs[index].target);
    }
    naula_memory_release(session->refs);
    if (session->resolution.size != 0) {
        naula_resolution_release(&session->resolution);
    }
    if (session->context_open) {
        cli_context_close(&session->context);
    }
    if (session->protocol != NULL) {
        fclose(session->protocol);
    }
    naula_memory_release(session->git_dir);
    naula_memory_release(session->work_tree);
    memset(session, 0, sizeof *session);
}
