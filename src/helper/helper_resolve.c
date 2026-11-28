#include <stdlib.h>
#include <string.h>

#include "cache_internal.h"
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

static int by_text(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static naula_status places_from_record(const identity_cache *record, place_list *list) {
    for (size_t index = 0; index < record->at_count && list->count < PLACE_LIMIT; index++) {
        naula_place *place = &list->places[list->count];
        memset(place, 0, sizeof *place);
        place->size = sizeof *place;
        naula_refusal ignored = cli_fresh_refusal();
        naula_status status = naula_place_parse(record->at[index], place, &ignored);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK && lists_place(list, place)) {
            naula_place_release(place);
        } else if (status == NAULA_OK) {
            list->count++;
        }
    }
    return NAULA_OK;
}

/**
 * The `at` of the first record the cache keeps for the id that confirmed a primary, records taken in name order. It
 * comes first in the `at`, ahead of the checkout's homes, so the primary that record confirmed stays the anchor: a
 * repo.json naming other homes cannot move the primary without the acceptance the helper never gives.
 */
static naula_status places_from_cache(helper *session, place_list *list) {
    char **anchors = NULL;
    size_t count = 0;
    naula_status status = naula_cache_other_anchors(session->context.cache_directory, session->id_hex, "", &anchors,
                                                    &count);
    if (status != NAULA_OK) {
        return status;
    }
    qsort(anchors, count, sizeof *anchors, by_text);
    int taken = 0;
    for (size_t index = 0; status == NAULA_OK && !taken && index < count; index++) {
        identity_cache record;
        memset(&record, 0, sizeof record);
        char problem[NAULA_CACHE_PROBLEM_SIZE] = "";
        status = naula_cache_read(session->context.cache_directory, session->id_hex, anchors[index], NULL, 0, &record,
                                  problem);
        if (status == NAULA_OK && record.present && record.has_primary) {
            status = places_from_record(&record, list);
            taken = 1;
        }
        naula_cache_release(&record);
    }
    naula_cache_release_texts(anchors, count);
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
    if (!cli_clone_url_is_allowed(session->resolution.primary_repository.clone_url)) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https clone url",
                     "the primary of git:%s answers no url naula hands to git", session->id_hex);
        return NAULA_REFUSED;
    }
    session->resolved = 1;
    session->url = session->resolution.primary_repository.clone_url;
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
        status = places_from_cache(session, list);
    }
    if (status == NAULA_OK) {
        status = places_from_homes(session, list);
    }
    if (status == NAULA_OK && list->count == 0) {
        naula_refuse(refusal, "no-homes-known", "clone the repo once with naula clone <home>, which records its homes",
                     "neither the checkout's repo.json nor the cache names a home of git:%s", session->id_hex);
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
