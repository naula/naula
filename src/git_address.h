#ifndef NAULA_GIT_ADDRESS_H
#define NAULA_GIT_ADDRESS_H

/**
 * Whether `text` is an address git fetches from with nothing hidden in it: https or ssh, a host, perhaps a port, and a
 * path. An ssh address may name a user; a password, a query, a fragment and an encoded control character are refused, as is
 * a second spelling of a path: an empty, `.`, `..` or `~` segment, `.git.git`, or a character encoded that needs it not.
 */
int git_address_is_plain(const char *text);

#endif
