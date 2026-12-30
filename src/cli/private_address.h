#ifndef NAULA_PRIVATE_ADDRESS_H
#define NAULA_PRIVATE_ADDRESS_H

#include "cli.h"

/** Told of each address of a private repo by the entry that holds it, as `dependencies[0].at[1]`, never by the address. */
typedef void (*private_address_visitor)(void *context, const char *entry);

/**
 * Names every address in `file` whose repo its own provider calls private. One whose host is silent, or whose repo naula
 * cannot tell, is passed over: only a private answer is a finding.
 */
naula_status private_address_each(cli_context *context, const naula_repo_file *file, private_address_visitor visit,
                                  void *visitor);

/**
 * Who may read the repo checked out at `repository`, by every place its remote and its homes name: public where one
 * of them is, private only where every one is, and unknown for a repo that has no place yet or whose host is silent.
 */
naula_status private_address_own_visibility(cli_context *context, const char *repository, const naula_repo_file *file,
                                            naula_visibility *visibility, naula_refusal *refusal);

/** For a command about to write `file`: refuses `private-address` in a public repo, and warns where that is unknown. */
naula_status private_address_refuse(cli_context *context, const char *repository, const naula_repo_file *file,
                                    naula_refusal *refusal);

#endif
