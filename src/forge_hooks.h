#ifndef NAULA_FORGE_HOOKS_H
#define NAULA_FORGE_HOOKS_H

/**
 * Replaces the deadline of every request a host is sent; 0 restores naula's own.
 *
 * @implNote Defined only when NAULA_TEST_HOOKS is set, which only the naula_test_hooks library does, so a test can
 * meet a stalled host in less than naula's own deadline. The plain http a loopback fixture serves is download's hook,
 * `download_allow_plain_http`, which naula_test_hooks reaches by linking download_test_hooks.
 */
void naula_forge_use_deadline(unsigned milliseconds);

#endif
