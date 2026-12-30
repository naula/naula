#include "private_address.h"

#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "checkout_places.h"
#include "naula/memory.h"
#include "repo_file_references.h"

#define FIX                                                                                                           \
    "take that entry out, or make the repo it names public; the file of a repo its host calls private may hold it"

typedef struct address_search {
    cli_context *context;
    private_address_visitor visit;
    void *visitor;
} address_search;

static naula_visibility visibility_of(cli_context *context, const naula_place *place) {
    naula_repository repository;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_history_lookup(context->history, place, &repository, &ignored) != NAULA_OK) {
        return NAULA_VISIBILITY_UNKNOWN;
    }
    naula_visibility visibility = (naula_visibility)repository.visibility;
    naula_repository_release(&repository);
    return visibility;
}

/** An address on a host whose provider is known is asked for by its account and name, though it gives no number. */
static naula_visibility visibility_at(cli_context *context, const char *address) {
    naula_home home;
    naula_visibility visibility = NAULA_VISIBILITY_PUBLIC;
    char *name = NULL;
    memset(&home, 0, sizeof home);
    if (address != NULL && cli_home_for_url(address, &home, &name)) {
        naula_place place = {.size = sizeof place, .kind = NAULA_HOME_PROVIDER, .provider = home.provider,
                             .host = home.host, .number = check_find_number(context, &home, name)};
        visibility = place.number == 0 ? NAULA_VISIBILITY_UNKNOWN : visibility_of(context, &place);
    }
    naula_home_release(&home);
    naula_memory_release(name);
    return visibility;
}

static void tell(const address_search *search, const char *entry, naula_visibility visibility) {
    if (visibility != NAULA_VISIBILITY_PUBLIC) {
        search->visit(search->visitor, entry, visibility);
    }
}

static naula_status search_reference(void *data, const char *member, naula_reference *reference) {
    address_search *search = data;
    char entry[160];
    if (reference->at_count == 0) {
        tell(search, member, visibility_at(search->context, reference->url));
    }
    for (size_t index = 0; index < reference->at_count; index++) {
        const naula_place *place = &reference->at[index];
        snprintf(entry, sizeof entry, "%s.at[%zu]", member, index);
        tell(search, entry, place->kind == NAULA_HOME_PROVIDER ? visibility_of(search->context, place)
                                                               : visibility_at(search->context, place->url));
    }
    return NAULA_OK;
}

naula_status private_address_each(cli_context *context, const naula_repo_file *file, private_address_visitor visit,
                                  void *visitor) {
    address_search search = {context, visit, visitor};
    return repo_file_each_reference(file, search_reference, &search);
}

naula_status private_address_own_visibility(cli_context *context, const char *repository, const naula_repo_file *file,
                                            naula_visibility *visibility, naula_refusal *refusal) {
    checkout_places places;
    memset(&places, 0, sizeof places);
    naula_status status = checkout_places_read(context, repository, file, &places, refusal);
    size_t private_count = 0;
    *visibility = NAULA_VISIBILITY_UNKNOWN;
    for (size_t index = 0; status == NAULA_OK && index < places.count; index++) {
        naula_visibility each = visibility_of(context, &places.items[index]);
        private_count += each == NAULA_VISIBILITY_PRIVATE;
        *visibility = each == NAULA_VISIBILITY_PUBLIC ? each : *visibility;
    }
    if (private_count > 0 && private_count == places.count) {
        *visibility = NAULA_VISIBILITY_PRIVATE;
    }
    checkout_places_release(&places);
    return status;
}

typedef struct first_entry {
    char entry[160];
    size_t count;
} first_entry;

static void keep_first(void *data, const char *entry, naula_visibility visibility) {
    first_entry *first = data;
    if (visibility == NAULA_VISIBILITY_PRIVATE && first->count++ == 0) {
        snprintf(first->entry, sizeof first->entry, "%s", entry);
    }
}

naula_status private_address_refuse(cli_context *context, const char *repository, const naula_repo_file *file,
                                    naula_refusal *refusal) {
    naula_visibility own;
    first_entry first = {"", 0};
    naula_status status = private_address_own_visibility(context, repository, file, &own, refusal);
    if (status == NAULA_OK && own != NAULA_VISIBILITY_PRIVATE) {
        status = private_address_each(context, file, keep_first, &first);
    }
    if (status != NAULA_OK || first.count == 0) {
        return status;
    }
    naula_refuse(refusal, "private-address", FIX, "%s is the address of a private repo, and %s", first.entry,
                 own == NAULA_VISIBILITY_PUBLIC ? "this repo is public" : "whether this repo is public is unknown");
    return NAULA_REFUSED;
}
