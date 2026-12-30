#ifndef NAULA_PRIVATE_ADDRESS_H
#define NAULA_PRIVATE_ADDRESS_H

#include "cli.h"

/** Told of an address by the entry that holds it, as `dependencies[0].at[1]`, never by the address itself. */
typedef void (*private_address_visitor)(void *context, const char *entry, naula_visibility visibility);

/**
 * Names every address in `file` whose repo its own provider calls private, and as of NAULA_VISIBILITY_UNKNOWN every one
 * it was asked for and gave no answer: a private repo the credential does not see looks like one that is gone. An
 * address on a host naula knows no provider of is passed over.
 */
naula_status private_address_each(cli_context *context, const naula_repo_file *file, private_address_visitor visit,
                                  void *visitor);

/**
 * Who may read the repo checked out at `repository`, by every place its remote and its homes name: public where one
 * of them is, private only where every one is, and unknown for a repo that has no place yet or whose host is silent.
 */
naula_status private_address_own_visibility(cli_context *context, const char *repository, const naula_repo_file *file,
                                            naula_visibility *visibility, naula_refusal *refusal);

/** For a command about to write or print `file`: refuses `private-address` unless the repo is known to be private. */
naula_status private_address_refuse(cli_context *context, const char *repository, const naula_repo_file *file,
                                    naula_refusal *refusal);

#endif
