#include "checkout_places.h"

#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "resolve_internal.h"

int checkout_places_hold(const checkout_places *places, const naula_place *place) {
    for (size_t index = 0; index < places->count; index++) {
        const naula_place *known = &places->items[index];
        if (known->number == place->number && naula_resolver_equals_ignoring_case(known->provider, place->provider) &&
            naula_resolver_equals_ignoring_case(known->host, place->host)) {
            return 1;
        }
    }
    return 0;
}

naula_status checkout_places_add(checkout_places *places, const char *provider, const char *host, uint64_t number) {
    if (places->count == CLI_LIST_LIMIT || number == 0) {
        return NAULA_OK;
    }
    naula_place *place = &places->items[places->count];
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    place->kind = NAULA_HOME_PROVIDER;
    place->number = number;
    place->provider = naula_memory_duplicate_text(provider);
    place->host = host == NULL ? NULL : naula_memory_duplicate_text(host);
    if (place->provider == NULL || (host != NULL && place->host == NULL)) {
        naula_place_release(place);
        return NAULA_OUT_OF_MEMORY;
    }
    if (checkout_places_hold(places, place)) {
        naula_place_release(place);
    } else {
        places->count++;
    }
    return NAULA_OK;
}

static naula_status places_from_naula_at(const char *repository, checkout_places *places) {
    char *kept = check_git_naula_at(repository);
    naula_status status = NAULA_OK;
    for (char *line = kept == NULL ? "" : kept; status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        char saved = line[length];
        line[length] = '\0';
        naula_place place;
        memset(&place, 0, sizeof place);
        place.size = sizeof place;
        naula_refusal ignored = cli_fresh_refusal();
        status = naula_place_parse(line, &place, &ignored);
        if (status == NAULA_OK && place.kind == NAULA_HOME_PROVIDER) {
            status = checkout_places_add(places, place.provider, place.host, place.number);
        }
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
        naula_place_release(&place);
        line[length] = saved;
        line += length;
        line += strspn(line, "\r\n");
    }
    naula_memory_release(kept);
    return status;
}

static naula_status places_from_stated_homes(cli_context *context, const naula_repo_file *file,
                                             checkout_places *places) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            status = checkout_places_add(places, home->provider, home->host,
                                         check_find_number(context, home, file->name));
        }
    }
    return status;
}

static naula_status add_remote(cli_context *context, checkout_places *places, const naula_home *home, const char *name) {
    naula_refusal refusal = cli_fresh_refusal();
    uint64_t number = 0;
    naula_status status = check_ask_number(context, home, name, &number, &refusal);
    if (status == NAULA_OK) {
        return checkout_places_add(places, home->provider, home->host, number);
    }
    if (status != NAULA_OUT_OF_MEMORY && places->unheard == NULL) {
        places->unheard = cli_format("%s/%s: %s: %s", home->account, name, refusal.code, refusal.detail);
    }
    return status == NAULA_OUT_OF_MEMORY || places->unheard == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** A checkout whose file leaves its homes to its org, as CI's checkout does, still names its host by its remotes. */
static naula_status places_from_remotes(cli_context *context, const char *repository, checkout_places *places,
                                        naula_refusal *refusal) {
    char *urls[CLI_REMOTE_LIMIT];
    size_t url_count = 0;
    naula_status status = cli_remote_urls(repository, urls, &url_count, refusal);
    for (size_t index = 0; index < url_count; index++) {
        naula_home home;
        memset(&home, 0, sizeof home);
        char *name = NULL;
        if (status == NAULA_OK && cli_home_for_url(urls[index], &home, &name)) {
            status = add_remote(context, places, &home, name);
        }
        naula_home_release(&home);
        naula_memory_release(name);
        naula_memory_release(urls[index]);
    }
    return status;
}

naula_status checkout_places_read(cli_context *context, const char *repository, const naula_repo_file *file,
                                  checkout_places *places, naula_refusal *refusal) {
    naula_status status = places_from_naula_at(repository, places);
    places->are_kept = places->count > 0;
    if (status == NAULA_OK && places->count == 0 && !context->arguments->offline) {
        status = places_from_stated_homes(context, file, places);
    }
    if (status == NAULA_OK && places->count == 0 && !context->arguments->offline) {
        status = places_from_remotes(context, repository, places, refusal);
    }
    return status;
}

naula_status checkout_places_read_origins(cli_context *context, const char *repository, checkout_places *places,
                                          naula_refusal *refusal) {
    naula_status status = places_from_naula_at(repository, places);
    places->are_kept = places->count > 0;
    return status == NAULA_OK && places->count == 0 ? places_from_remotes(context, repository, places, refusal) : status;
}

void checkout_places_release(checkout_places *places) {
    naula_memory_release(places->unheard);
    places->unheard = NULL;
    for (size_t index = 0; index < places->count; index++) {
        naula_place_release(&places->items[index]);
    }
    places->count = 0;
}

naula_status checkout_id_read(const char *repository, const naula_repo_file *file, char id[80], naula_refusal *refusal) {
    if (file->id != NULL) {
        snprintf(id, 80, "%s", file->id);
        return NAULA_OK;
    }
    char root[65];
    naula_status status = naula_git_first_parent_root(repository, "HEAD", root, refusal);
    if (status == NAULA_OK) {
        snprintf(id, 80, "git:%s", root);
    }
    return status;
}
