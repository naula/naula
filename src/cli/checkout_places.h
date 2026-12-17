#ifndef NAULA_CHECKOUT_PLACES_H
#define NAULA_CHECKOUT_PLACES_H

#include <stddef.h>

#include "cli.h"

/**
 * The provider places a checkout is known to have a home at, each once. `are_kept` says they are the `naula-at` custody
 * gave it as homes of one repo; else they are what a file or a person wrote there, and one may be a copy. `unheard` is
 * what the first host said that could not tell which repo a remote leads to, NULL for none. Start it zeroed.
 */
typedef struct checkout_places {
    naula_place items[CLI_LIST_LIMIT];
    size_t count;
    int are_kept;
    char *unheard;
} checkout_places;

/**
 * The places the checkout at `repository`, whose repo.json is `file`, names, into the zeroed `places`: those its remote
 * keeps as `naula-at`, else the homes its file states, else those its remotes' urls lead to, each by the number its host
 * answers. Offline only the first are read. There is none where no host answered.
 */
naula_status checkout_places_read(cli_context *context, const char *repository, const naula_repo_file *file,
                                  checkout_places *places, naula_refusal *refusal);
/** The same from the remotes alone, kept `naula-at` or urls, whatever is checked out. */
naula_status checkout_places_read_origins(cli_context *context, const char *repository, checkout_places *places,
                                          naula_refusal *refusal);
naula_status checkout_places_add(checkout_places *places, const char *provider, const char *host, uint64_t number);
void checkout_places_release(checkout_places *places);

/** Whether `places` hold the place. */
int checkout_places_hold(const checkout_places *places, const naula_place *place);

/** The id of the repo checked out at `repository`, as `naula check` derives it: the one `file` states, else HEAD's root. */
naula_status checkout_id_read(const char *repository, const naula_repo_file *file, char id[80], naula_refusal *refusal);

#endif
