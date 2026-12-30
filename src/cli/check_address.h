#ifndef NAULA_CHECK_ADDRESS_H
#define NAULA_CHECK_ADDRESS_H

#include "check_run.h"

/**
 * Compares each address `reference` gives beside a number with where that number's repo is. `address-moved` warns that the
 * number answers another address; `address-mismatch` is the error that another repo is at the written one. `resolution` is
 * NULL where the reference could not be resolved: then only the second can be told.
 */
void check_addresses(check_findings *findings, cli_context *context, const char *label, const naula_reference *reference,
                     const naula_resolution *resolution);

/**
 * `private-address`: an error in a file of a public repo, a warning where naula cannot tell whether it is public.
 * `private-unchecked` warns of an address whose host did not show the repo there.
 */
void check_private_addresses(check_run *run, cli_context *context);

#endif
