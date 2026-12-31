#ifndef NAULA_PRIVATE_ADDRESS_H
#define NAULA_PRIVATE_ADDRESS_H

#include "cli.h"

/** Whether the provider of the place calls its repo public or private; NAULA_VISIBILITY_UNKNOWN where it gave no answer. */
naula_visibility private_address_visibility(cli_context *context, const naula_place *place);

/** Told of an address by the entry that holds it, as `dependencies[0].at[1]`, never by the address itself. */
typedef void (*private_address_visitor)(void *context, const char *entry, naula_visibility visibility);

/**
 * Names every address in `file` whose repo its own provider calls private, and as of NAULA_VISIBILITY_UNKNOWN every one
 * it was asked for and gave no answer: a private repo the credential does not see looks like one that is gone. An
 * address on a host naula knows no provider of is passed over.
 */
naula_status private_address_each(cli_context *context, const naula_repo_file *file, private_address_visitor visit,
                                  void *visitor);

/** Why a host that was asked for the repo itself did not say who may read it. */
typedef enum private_address_silence {
    PRIVATE_ADDRESS_ANSWERED,
    PRIVATE_ADDRESS_NO_SUCH_REPO,
    PRIVATE_ADDRESS_UNHEARD
} private_address_silence;

/**
 * Who may read the repo checked out at `repository`, by every place its remote and its homes name: public where one
 * of them is, private only where every one is, and unknown else. `*silence` says whether a host naula knows was asked
 * and did not say.
 */
naula_status private_address_own_visibility(cli_context *context, const char *repository, const naula_repo_file *file,
                                            naula_visibility *visibility, private_address_silence *silence,
                                            naula_refusal *refusal);

/**
 * For a command about to write `file`: refuses `private-address` where the repo is public or a host naula knows did not
 * say, and only warns where there is no such host to ask, as before the first push.
 */
naula_status private_address_refuse(cli_context *context, const char *repository, const naula_repo_file *file,
                                    naula_refusal *refusal);

#endif
