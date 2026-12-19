#ifndef NAULA_REDIRECTING_HOME_H
#define NAULA_REDIRECTING_HOME_H

/**
 * Sends every push to the forge's repo at `folder` to a host that answers each request for it with a redirect to another
 * repo, as a host that picks where a write goes would. The case's git configuration holds an address with a password.
 */
void redirecting_home_start(const char *folder);

/** Ends it, and expects that a push was tried, that nothing asked for the other repo, and no password in the output. */
void redirecting_home_stop(const char *label);

#endif
