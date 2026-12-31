#ifndef NAULA_ADDRESS_PIN_H
#define NAULA_ADDRESS_PIN_H

#include "cli.h"

/** The plain address a provider answered for its repo, `*address` NULL where it answered none. */
naula_status address_of_repository(const naula_repository *repository, char **address);

/** What git is handed for a plain address: the address itself, and in a test build the local repository it stands for. */
char *address_fetch_url(const char *address);

/**
 * The url to fetch the dependency's pinned commit from: that of the first address of its `at` with a branch that holds the
 * commit, one of the id it states. Nobody is asked whose repo is there, since the commit names the bytes. A line on
 * standard error tells of each address passed over. `pin-not-held` where every one answered and none has it,
 * `pin-unserved` where one that did not answer may.
 */
naula_status address_pin_find(cli_context *context, const naula_dependency *dependency, char **url,
                              naula_refusal *refusal);

/**
 * That of the home custody admits now by the dependency's number, which must have the commit on a branch; no address of
 * `at` is taken at its word. `true-tip-unreadable`, or what the home said, where it could not be asked.
 */
naula_status address_pin_locate_at_home(cli_context *context, const naula_dependency *dependency, char **url,
                                        naula_refusal *refusal);

/** address_pin_find, and where no address has the commit the home custody admits now by the dependency's number. */
naula_status address_pin_locate(cli_context *context, const naula_dependency *dependency, char **url,
                                naula_refusal *refusal);

#endif
