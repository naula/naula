#include "private_address.h"

#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "checkout_places.h"
#include "naula/memory.h"
#include "repo_file_references.h"

#define FIX                                                                                                           \
    "take that entry out, or make the repo it names public; the file of a repo its host calls private may hold it"

#define UNHEARD_FIX "run it again once the host of this repo answers, or take that entry out"

#define NO_SUCH_REPO_FIX                                                                                              \
    "create it there first, or correct the remote or the home repo.json states; a repo the host hides from this "      \
    "credential needs one that sees it"

typedef struct address_search {
    cli_context *context;
    private_address_visitor visit;
    void *visitor;
} address_search;

naula_visibility private_address_visibility(cli_context *context, const naula_place *place) {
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
        visibility = place.number == 0 ? NAULA_VISIBILITY_UNKNOWN : private_address_visibility(context, &place);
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
        tell(search, entry, place->kind == NAULA_HOME_PROVIDER
                                ? private_address_visibility(search->context, place)
                                : visibility_at(search->context, place->url));
    }
    return NAULA_OK;
}

naula_status private_address_each(cli_context *context, const naula_repo_file *file, private_address_visitor visit,
                                  void *visitor) {
    address_search search = {context, visit, visitor};
    return repo_file_each_reference(file, search_reference, &search);
}

/** Weighs one place of the repo: a provider naula lacks is not asked, and says neither. */
static void weigh_place(cli_context *context, const naula_place *place, naula_visibility *visibility, size_t *private_count,
                        private_address_silence *silence) {
    naula_refusal ignored = cli_fresh_refusal();
    if (naula_providers_find(context->providers, place->provider, &ignored) == NULL) {
        return;
    }
    naula_visibility each = private_address_visibility(context, place);
    *private_count += each == NAULA_VISIBILITY_PRIVATE;
    *silence = each == NAULA_VISIBILITY_UNKNOWN ? PRIVATE_ADDRESS_UNHEARD : *silence;
    *visibility = each == NAULA_VISIBILITY_PUBLIC ? each : *visibility;
}

naula_status private_address_own_visibility(cli_context *context, const char *repository, const naula_repo_file *file,
                                            naula_visibility *visibility, private_address_silence *silence,
                                            naula_refusal *refusal) {
    checkout_places places;
    memset(&places, 0, sizeof places);
    naula_status status = checkout_places_read(context, repository, file, &places, refusal);
    size_t private_count = 0;
    *visibility = NAULA_VISIBILITY_UNKNOWN;
    *silence = places.unheard != NULL                    ? PRIVATE_ADDRESS_UNHEARD
               : places.count == 0 && places.is_unshown ? PRIVATE_ADDRESS_NO_SUCH_REPO
                                                        : PRIVATE_ADDRESS_ANSWERED;
    for (size_t index = 0; status == NAULA_OK && index < places.count; index++) {
        weigh_place(context, &places.items[index], visibility, &private_count, silence);
    }
    if (private_count > 0 && private_count == places.count && *silence == PRIVATE_ADDRESS_ANSWERED) {
        *visibility = NAULA_VISIBILITY_PRIVATE;
    }
    checkout_places_release(&places);
    return status;
}

typedef struct private_entries {
    char first[160];
    size_t count;
    int is_warned;
} private_entries;

static void take_private(void *data, const char *entry, naula_visibility visibility) {
    private_entries *found = data;
    if (visibility != NAULA_VISIBILITY_PRIVATE) {
        return;
    }
    if (found->is_warned) {
        cli_print_plain_format(stderr, "warning private-address: %s is the address of a private repo, and no host naula knows "
                                       "says whether this repo is public", entry);
        fputc('\n', stderr);
    }
    if (found->count++ == 0) {
        snprintf(found->first, sizeof found->first, "%s", entry);
    }
}

static naula_status refuse_entry(const char *entry, naula_visibility own, private_address_silence silence,
                                 naula_refusal *refusal) {
    int is_public = own == NAULA_VISIBILITY_PUBLIC;
    int is_no_repo = silence == PRIVATE_ADDRESS_NO_SUCH_REPO;
    naula_refuse(refusal, "private-address", is_public ? FIX : is_no_repo ? NO_SUCH_REPO_FIX : UNHEARD_FIX,
                 "%s is the address of a private repo, and %s", entry,
                 is_public    ? "this repo is public"
                 : is_no_repo ? "the host of this repo knows no such repo"
                              : "the host of this repo did not say whether it is public");
    return NAULA_REFUSED;
}

naula_status private_address_refuse(cli_context *context, const char *repository, const naula_repo_file *file,
                                    naula_refusal *refusal) {
    naula_visibility own;
    private_address_silence silence;
    naula_status status = private_address_own_visibility(context, repository, file, &own, &silence, refusal);
    private_entries found = {"", 0, own == NAULA_VISIBILITY_UNKNOWN && silence == PRIVATE_ADDRESS_ANSWERED};
    if (status == NAULA_OK && own != NAULA_VISIBILITY_PRIVATE) {
        status = private_address_each(context, file, take_private, &found);
    }
    if (status != NAULA_OK || found.count == 0 || found.is_warned) {
        return status;
    }
    return refuse_entry(found.first, own, silence, refusal);
}
