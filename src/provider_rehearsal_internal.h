#ifndef NAULA_PROVIDER_REHEARSAL_INTERNAL_H
#define NAULA_PROVIDER_REHEARSAL_INTERNAL_H

#include "naula/provider.h"

/** Turns the registry's copy of a provider into a rehearsal of it; `owned` is released with naula_rehearsal_release. */
naula_status naula_rehearsal_wrap(naula_provider *entry, void **owned);
void naula_rehearsal_release(void *owned);

/** Gives the registry's copy back the provider it rehearsed and releases `owned`. */
void naula_rehearsal_unwrap(naula_provider *entry, void *owned);

#endif
