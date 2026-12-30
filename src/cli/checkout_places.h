#ifndef NAULA_CHECKOUT_PLACES_H
#define NAULA_CHECKOUT_PLACES_H

#include <stddef.h>

#include "cli.h"

/**
 * The provider places a checkout is known to have a home at, each once. `are_kept` says they are the `naula-at` custody
 * gave it as homes of one repo; else they are what a file or a person wrote there, and one may be a copy. `unheard` is
 * what the first host said that could not tell which repo a remote leads to, NULL for none, and `unheard_home` with
 * `unheard_name` the account and name that were asked for. `is_unshown` says that a host was asked and showed no such
 * repo, which one that is gone, renamed or hidden from the credential all look like. Start it zeroed.
 */
typedef struct checkout_places {
    naula_place items[CLI_LIST_LIMIT];
    size_t count;
    int are_kept;
    int is_unshown;
    char *unheard;
    naula_home unheard_home;
    char *unheard_name;
} checkout_places;

/**
 * The places the checkout at `repository`, whose repo.json is `file`, names, into the zeroed `places`: those its remote
 * keeps as `naula-at`, else the homes its file states, else those its remotes' urls lead to, each by the number its host
 * answers. Offline only the first are read. There is none where no host answered.
 */
naula_status checkout_places_read(cli_context *context, const char *repository, const naula_repo_file *file,
                                  checkout_places *places, naula_refusal *refusal);
naula_status checkout_places_add(checkout_places *places, const char *provider, const char *host, uint64_t number);
void checkout_places_release(checkout_places *places);

/** Whether `places` hold the place. */
int checkout_places_hold(const checkout_places *places, const naula_place *place);

/**
 * One remote of a checkout and where it leads: its kept `naula-at`, else what its url names. `is_unknown` is a url off this
 * disk whose host naula cannot tell. No place, with neither that nor `places.unheard`, is a repo its host does not have.
 */
typedef struct checkout_remote {
    char *name;
    checkout_places places;
    int is_unknown;
    int is_local;
} checkout_remote;

/** Every remote of the checkout, whatever is checked out in it, released with checkout_remotes_release. */
naula_status checkout_remotes_read(cli_context *context, const char *repository, checkout_remote **remotes,
                                   size_t *count, naula_refusal *refusal);
void checkout_remotes_release(checkout_remote *remotes, size_t count);

/** The id of the repo checked out at `repository`, as `naula check` derives it: the one `file` states, else HEAD's root. */
naula_status checkout_id_read(const char *repository, const naula_repo_file *file, char id[80], naula_refusal *refusal);

#endif
