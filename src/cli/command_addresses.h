#ifndef NAULA_COMMAND_ADDRESSES_H
#define NAULA_COMMAND_ADDRESSES_H

#include "cli.h"

/**
 * `naula update --addresses`: gives every place in the repo.json of the checkout the address its provider answers for its
 * number, or for a domain that of the home serving its newest commit, and writes the file in the present format. It is the
 * one command that reads a repo's own file in a past format. Where one place is silent nothing is written.
 */
int command_addresses(const cli_arguments *arguments);

#endif
