#include <stdio.h>
#include <string.h>

#include "cache_internal.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

static naula_status add_place(sync_origin *origin, const naula_place *place) {
    for (size_t index = 0; index < origin->count; index++) {
        if (naula_resolver_same_place(&origin->places[index], NULL, place, NULL)) {
            return NAULA_OK;
        }
    }
    naula_place *grown = naula_memory_reallocate(origin->places, (origin->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    origin->places = grown;
    naula_status status = naula_resolver_copy_place(place, &origin->places[origin->count]);
    origin->count += status == NAULA_OK;
    return status;
}

typedef struct kept_visit {
    sync_origin *origin;
    naula_status status;
} kept_visit;

static void keep_place(void *opaque, const naula_place *place) {
    kept_visit *visit = opaque;
    if (place != NULL && visit->status == NAULA_OK) {
        visit->status = add_place(visit->origin, place);
    }
}

static naula_place place_in(const naula_home *account, uint64_t number) {
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = account->provider;
    place.host = account->host;
    place.number = number;
    return place;
}

typedef struct id_records {
    identity_cache *items;
    size_t count;
} id_records;

static void release_records(id_records *records) {
    for (size_t index = 0; index < records->count; index++) {
        naula_cache_release(&records->items[index]);
    }
    naula_memory_release(records->items);
}

/** Every record the cache keeps of the id, whichever `at` it was written for. */
static naula_status read_records(const cli_context *context, const char *hex, id_records *records) {
    memset(records, 0, sizeof *records);
    const char *directory = context->session->cache_directory;
    char **anchors = NULL;
    size_t count = 0;
    naula_status status =
        directory == NULL ? NAULA_OK : naula_cache_other_anchors(directory, hex, "", &anchors, &count);
    if (status == NAULA_OK && count > 0) {
        records->items = naula_memory_allocate(count * sizeof *records->items);
        status = records->items == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char ignored[NAULA_CACHE_PROBLEM_SIZE] = "";
        status = naula_cache_read(directory, hex, anchors[index], NULL, 0, &records->items[index], ignored);
        records->count += status == NAULA_OK;
    }
    naula_cache_release_texts(anchors, count);
    if (status != NAULA_OK) {
        release_records(records);
        memset(records, 0, sizeof *records);
    }
    return status;
}

static int is_in_account(const cache_home *home, const naula_home *account) {
    return home->state == CACHE_ADMITTED && home->place.kind == NAULA_HOME_PROVIDER &&
           strcmp(home->place.provider, account->provider) == 0 &&
           naula_resolver_same_host(account->provider, home->place.host, account->host) &&
           naula_resolver_equals_ignoring_case(home->account, account->account);
}

/** The number the id was admitted at in `account` before, 0 where no record says one or two disagree. */
static uint64_t recorded_number(const id_records *records, const naula_home *account) {
    uint64_t number = 0;
    for (size_t index = 0; index < records->count; index++) {
        const identity_cache *record = &records->items[index];
        for (size_t home = 0; record->present && home < record->count; home++) {
            if (!is_in_account(&record->homes[home], account)) {
                continue;
            }
            if (number != 0 && number != record->homes[home].place.number) {
                return 0;
            }
            number = record->homes[home].place.number;
        }
    }
    return number;
}

static naula_status say_unheard(sync_origin *origin, const naula_home *account, const char *name,
                                const naula_refusal *refusal) {
    if (origin->unheard != NULL) {
        return NAULA_OK;
    }
    origin->unheard = cli_format("%s account %s does not say whether %s is there: %s", account->provider, account->account,
                                 name, refusal->detail);
    return origin->unheard == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Keeps which repo a home names that its host did not find. Only the owner of its account sees that it is deleted; to any
 * other it may as well be hidden.
 */
static naula_status say_not_shown(cli_context *context, const naula_home *account, const char *name, sync_origin *origin) {
    cli_listing_doubt doubt = CLI_LISTING_OWNER_UNHEARD;
    naula_refusal ignored = cli_fresh_refusal();
    if (origin->elsewhere != NULL) {
        return NAULA_OK;
    }
    if (cli_listing_doubt_of(context, account, &doubt, &ignored) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
    origin->is_gone = doubt == CLI_LISTING_WHOLE;
    origin->elsewhere = cli_format("it is a clone of %s in %s account %s, which %s", name, account->provider,
                                   account->account,
                                   origin->is_gone ? "is deleted or has another name now"
                                                   : "its host does not show: it is deleted, has another name now, or the "
                                                     "credential in use may not see it");
    return origin->elsewhere == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Takes the number the id was admitted at in the account, else the one its host finds under that name. */
static naula_status add_named(cli_context *context, const id_records *records, const naula_home *account,
                              const char *name, sync_origin *origin) {
    const naula_provider *provider = account->kind != NAULA_HOME_PROVIDER || account->account == NULL
                                         ? NULL
                                         : naula_providers_find(context->providers, account->provider, NULL);
    if (provider == NULL) {
        return NAULA_OK;
    }
    uint64_t number = recorded_number(records, account);
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = NAULA_OK;
    if (number == 0 && name != NULL) {
        status = provider->find(provider->context, account->host, account->account, name,
                                cli_credentials_token(context->credentials, account->provider, account->host), &number,
                                &refusal);
    }
    origin->is_known = origin->is_known || name != NULL || number != 0;
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
        return say_unheard(origin, account, name, &refusal);
    }
    if (number == 0) {
        return name == NULL ? NAULA_OK : say_not_shown(context, account, name, origin);
    }
    naula_place place = place_in(account, number);
    return add_place(origin, &place);
}

naula_status sync_remote_home(const char *path, naula_home *home, char **name, char **url) {
    char *urls[CLI_REMOTE_LIMIT] = {NULL};
    size_t count = 0;
    naula_refusal ignored = cli_fresh_refusal();
    memset(home, 0, sizeof *home);
    *name = NULL;
    naula_status status = cli_remote_urls(path, urls, &count, &ignored);
    int known = status == NAULA_OK && count > 0 && cli_home_for_url(urls[0], home, name);
    if (url != NULL) {
        *url = known ? NULL : urls[0];
        urls[0] = *url == NULL ? urls[0] : NULL;
        if (*url != NULL) {
            naula_git_hide_credentials(*url);
        }
    }
    for (size_t index = 0; index < CLI_REMOTE_LIMIT; index++) {
        naula_memory_release(urls[index]);
    }
    if (!known) {
        naula_home_release(home);
        naula_memory_release(*name);
        *name = NULL;
    }
    return status == NAULA_OUT_OF_MEMORY ? status : known ? NAULA_OK : NAULA_NOT_FOUND;
}

/** `url` receives a remote that names no home naula knows. */
static naula_status add_remote(cli_context *context, const id_records *records, const char *path, sync_origin *origin,
                               char **url) {
    naula_home home;
    char *name = NULL;
    naula_status status = sync_remote_home(path, &home, &name, url);
    if (status == NAULA_OK) {
        status = add_named(context, records, &home, name, origin);
        naula_home_release(&home);
        naula_memory_release(name);
    }
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static naula_status add_stated(cli_context *context, const id_records *records, const char *path, sync_origin *origin) {
    naula_repo_file file;
    naula_status status = NAULA_OK;
    if (!sync_read_checkout_file(path, &file)) {
        return NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < file.home_count; index++) {
        status = add_named(context, records, &file.homes[index], file.name, origin);
    }
    naula_repo_file_release(&file);
    return status;
}

static void forget_elsewhere(sync_origin *origin) {
    naula_memory_release(origin->elsewhere);
    origin->elsewhere = NULL;
    origin->is_gone = 0;
}

/** The one number every record of the id was admitted at, where the checkout has no remote and its file names no home. */
static naula_status add_only_recorded(const id_records *records, sync_origin *origin) {
    const naula_place *only = NULL;
    for (size_t index = 0; index < records->count; index++) {
        const identity_cache *record = &records->items[index];
        for (size_t home = 0; record->present && home < record->count; home++) {
            const naula_place *place = &record->homes[home].place;
            if (record->homes[home].state != CACHE_ADMITTED || place->kind != NAULA_HOME_PROVIDER) {
                continue;
            }
            if (only != NULL && !naula_resolver_same_place(only, NULL, place, NULL)) {
                return NAULA_OK;
            }
            only = place;
        }
    }
    origin->is_known = origin->is_known || only != NULL;
    return only == NULL ? NAULA_OK : add_place(origin, only);
}

naula_status sync_origin_of(cli_context *context, const char *path, const naula_id *id, sync_origin *origin) {
    memset(origin, 0, sizeof *origin);
    kept_visit visit = {origin, NAULA_OK};
    sync_visit_kept_places(path, keep_place, &visit);
    if (visit.status != NAULA_OK || origin->count > 0) {
        origin->is_known = 1;
        return visit.status;
    }
    id_records records;
    char *url = NULL;
    naula_status status = read_records(context, id->commit, &records);
    if (status == NAULA_OK) {
        status = add_remote(context, &records, path, origin, &url);
    }
    if (status == NAULA_OK && origin->count == 0 && origin->elsewhere == NULL) {
        status = add_stated(context, &records, path, origin);
    }
    if (status == NAULA_OK && !origin->is_known && url == NULL) {
        status = add_only_recorded(&records, origin);
    } else if (status == NAULA_OK && !origin->is_known) {
        origin->elsewhere = cli_format("it is a clone of %s, which is at no host naula knows, and its repo.json states no "
                                       "home",
                                       url);
        status = origin->elsewhere == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (origin->count > 0) {
        forget_elsewhere(origin);
    }
    naula_memory_release(url);
    release_records(&records);
    return status;
}

void sync_origin_release(sync_origin *origin) {
    for (size_t index = 0; index < origin->count; index++) {
        naula_place_release(&origin->places[index]);
    }
    naula_memory_release(origin->places);
    naula_memory_release(origin->unheard);
    naula_memory_release(origin->elsewhere);
    memset(origin, 0, sizeof *origin);
}
