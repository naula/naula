#include "checkout_places.h"

#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "status_internal.h"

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

/** The places the remote keeps as `naula-at`, one per line and released by the caller, NULL for none. */
static char *read_kept(const char *repository, const char *remote) {
    char *key = cli_format("remote.%s.naula-at", remote);
    const char *arguments[] = {"config", "--get-all", key, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    char *kept = NULL;
    if (key != NULL && cli_git(repository, arguments, &result, &ignored) == NAULA_OK) {
        kept = result.output;
        result.output = NULL;
        naula_run_result_release(&result);
    }
    naula_memory_release(key);
    return kept;
}

static naula_status places_from_naula_at(const char *repository, const char *remote, checkout_places *places) {
    char *kept = read_kept(repository, remote);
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

static naula_status copy_home(const naula_home *from, naula_home *to) {
    *to = *from;
    to->provider = naula_memory_duplicate_text(from->provider);
    to->host = from->host == NULL ? NULL : naula_memory_duplicate_text(from->host);
    to->account = naula_memory_duplicate_text(from->account);
    return to->provider == NULL || to->account == NULL || (from->host != NULL && to->host == NULL) ? NAULA_OUT_OF_MEMORY
                                                                                                   : NAULA_OK;
}

static naula_status add_asked(cli_context *context, checkout_places *places, const naula_home *home, const char *name) {
    naula_refusal refusal = cli_fresh_refusal();
    uint64_t number = 0;
    naula_status status = check_ask_number(context, home, name, &number, &refusal);
    if (status == NAULA_OK) {
        places->is_unshown |= number == 0;
        return checkout_places_add(places, home->provider, home->host, number);
    }
    if (status != NAULA_OUT_OF_MEMORY && places->unheard == NULL) {
        places->unheard = cli_format("%s/%s: %s: %s", home->account, name, refusal.code, refusal.detail);
        places->unheard_name = naula_memory_duplicate_text(name);
        status = copy_home(home, &places->unheard_home);
    }
    return status == NAULA_OUT_OF_MEMORY || places->unheard == NULL || places->unheard_name == NULL ? NAULA_OUT_OF_MEMORY
                                                                                                    : NAULA_OK;
}

static int is_known_provider(const cli_context *context, const char *word) {
    naula_refusal ignored = cli_fresh_refusal();
    return naula_providers_find(context->providers, word, &ignored) != NULL;
}

static naula_status places_from_stated_homes(cli_context *context, const naula_repo_file *file,
                                             checkout_places *places) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && file->name != NULL && index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER && is_known_provider(context, home->provider)) {
            status = add_asked(context, places, home, file->name);
        }
    }
    return status;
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
            status = add_asked(context, places, &home, name);
        }
        naula_home_release(&home);
        naula_memory_release(name);
        naula_memory_release(urls[index]);
    }
    return status;
}

naula_status checkout_places_read(cli_context *context, const char *repository, const naula_repo_file *file,
                                  checkout_places *places, naula_refusal *refusal) {
    naula_status status = places_from_naula_at(repository, "origin", places);
    places->are_kept = places->count > 0;
    if (status == NAULA_OK && places->count == 0 && !context->arguments->offline) {
        status = places_from_stated_homes(context, file, places);
    }
    if (status == NAULA_OK && places->count == 0 && !context->arguments->offline) {
        status = places_from_remotes(context, repository, places, refusal);
    }
    return status;
}

/** Reads where one remote leads, its `name` known. */
static naula_status read_remote(cli_context *context, const char *repository, checkout_remote *remote,
                                naula_refusal *refusal) {
    const char *arguments[] = {"remote", "get-url", remote->name, NULL};
    naula_run_result url;
    naula_home home;
    char *name = NULL;
    naula_status status = places_from_naula_at(repository, remote->name, &remote->places);
    remote->places.are_kept = remote->places.count > 0;
    if (status != NAULA_OK || remote->places.are_kept) {
        return status;
    }
    status = cli_git(repository, arguments, &url, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    url.output[strcspn(url.output, "\r\n")] = '\0';
    if (cli_home_for_url(url.output, &home, &name)) {
        status = add_asked(context, &remote->places, &home, name);
    } else {
        remote->is_local = status_url_is_local(url.output);
        remote->is_unknown = !remote->is_local;
    }
    naula_home_release(&home);
    naula_memory_release(name);
    naula_run_result_release(&url);
    return status;
}

static naula_status add_named_remote(checkout_remote **remotes, size_t *count, const char *name, size_t length) {
    checkout_remote *grown = naula_memory_reallocate(*remotes, (*count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *remotes = grown;
    memset(&grown[*count], 0, sizeof *grown);
    grown[*count].name = cli_format("%.*s", (int)length, name);
    if (grown[*count].name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    (*count)++;
    return NAULA_OK;
}

naula_status checkout_remotes_read(cli_context *context, const char *repository, checkout_remote **remotes,
                                   size_t *count, naula_refusal *refusal) {
    const char *arguments[] = {"remote", NULL};
    naula_run_result result;
    *remotes = NULL;
    *count = 0;
    naula_status status = cli_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (const char *line = result.output; status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        status = length == 0 ? NAULA_OK : add_named_remote(remotes, count, line, length);
        line += length + strspn(line + length, "\r\n");
    }
    naula_run_result_release(&result);
    for (size_t index = 0; status == NAULA_OK && index < *count; index++) {
        status = read_remote(context, repository, &(*remotes)[index], refusal);
    }
    return status;
}

void checkout_remotes_release(checkout_remote *remotes, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(remotes[index].name);
        checkout_places_release(&remotes[index].places);
    }
    naula_memory_release(remotes);
}

void checkout_places_release(checkout_places *places) {
    naula_memory_release(places->unheard);
    naula_memory_release(places->unheard_name);
    naula_home_release(&places->unheard_home);
    places->unheard = NULL;
    places->unheard_name = NULL;
    memset(&places->unheard_home, 0, sizeof places->unheard_home);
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
