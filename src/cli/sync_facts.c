#include <string.h>

#include "naula/memory.h"
#include "repository_internal.h"
#include "resolve_internal.h"
#include "sync_internal.h"

static void release_listing(sync_listing *listing) {
    naula_memory_release(listing->provider);
    naula_memory_release(listing->host);
    naula_repository_list_release(listing->repositories, listing->count);
}

naula_status sync_keep_listing(sync_model *model, const naula_home *account, naula_repository *repositories,
                               size_t count) {
    sync_listing kept = {naula_memory_duplicate_text(account->provider), NULL, repositories, count};
    kept.host = account->host == NULL ? NULL : naula_memory_duplicate_text(account->host);
    sync_listing *grown = naula_memory_reallocate(model->listings, (model->listing_count + 1) * sizeof *grown);
    model->listings = grown == NULL ? model->listings : grown;
    if (grown == NULL || kept.provider == NULL || (account->host != NULL && kept.host == NULL)) {
        release_listing(&kept);
        return NAULA_OUT_OF_MEMORY;
    }
    model->listings[model->listing_count++] = kept;
    return NAULA_OK;
}

void sync_listings_release(sync_model *model) {
    for (size_t index = 0; index < model->listing_count; index++) {
        release_listing(&model->listings[index]);
    }
    naula_memory_release(model->listings);
    model->listings = NULL;
    model->listing_count = 0;
}

/** What the listing of its account says of the repo at `place`, NULL where no listing of the run holds it. */
static const naula_repository *listed_at(const sync_model *model, const naula_place *place) {
    for (size_t index = 0; index < model->listing_count; index++) {
        const sync_listing *listing = &model->listings[index];
        if (strcmp(listing->provider, place->provider) != 0 ||
            !naula_resolver_same_host(place->provider, listing->host, place->host)) {
            continue;
        }
        for (size_t repo = 0; repo < listing->count; repo++) {
            if (listing->repositories[repo].number == place->number) {
                return &listing->repositories[repo];
            }
        }
    }
    return NULL;
}

naula_status sync_facts_of(const sync_model *model, const sync_repo *repo, sync_facts *facts) {
    size_t serving = repo->resolved ? cli_serving_home(&repo->resolution) : 0;
    memset(facts, 0, sizeof *facts);
    facts->repository = naula_repository_fresh();
    if (repo->resolved && serving == repo->resolution.home_count) {
        return NAULA_OK;
    }
    const naula_place *home = repo->resolved ? &repo->resolution.homes[serving] : &repo->place;
    const naula_repository *listed = home->kind == NAULA_HOME_PROVIDER ? listed_at(model, home) : NULL;
    const naula_repository *heard = repo->resolved ? &repo->resolution.repositories[serving] : listed;
    if (heard == NULL) {
        return NAULA_OK;
    }
    naula_status status = naula_repository_copy(heard, &facts->repository);
    if (status == NAULA_OK && listed != NULL) {
        status = naula_repository_take_facts(&facts->repository, listed, naula_repository_unread(&facts->repository));
    }
    if (status != NAULA_OK) {
        sync_facts_release(facts);
        return status;
    }
    facts->home = home;
    return NAULA_OK;
}

naula_status sync_complete_facts(cli_context *context, sync_facts *facts) {
    naula_refusal refusal = cli_fresh_refusal();
    if (facts->home == NULL || naula_repository_unread(&facts->repository) == 0) {
        return NAULA_OK;
    }
    const naula_place *home = facts->home;
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, &refusal);
    if (provider == NULL || !naula_provider_completes_facts(provider)) {
        return NAULA_OK;
    }
    naula_status status = provider->complete_facts(
        provider->context, home->host, cli_credentials_token(context->credentials, home->provider, home->host),
        &facts->repository, &refusal);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

void sync_facts_release(sync_facts *facts) {
    naula_repository_release(&facts->repository);
    facts->home = NULL;
}
