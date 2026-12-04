#ifndef NAULA_HISTORY_H
#define NAULA_HISTORY_H

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/provider.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * How custody reads a home's history (spec 5.3). The installer reads it through each provider's API; the command line
 * and the helper pass one backed by git. A `ref` is a branch or a whole commit. `contains` answers whether `ref` holds
 * `commit`; `commit` answers the commit a ref names with its first parent; `read_file` answers the bytes of `path` at a
 * whole commit. A ref the home does not have answers REFUSED `missing_commit_or_ref`, which is how custody learns there
 * is no development branch; a commit the home does not hold may answer that or `contained` 0, and a file a commit does
 * not hold answers REFUSED `missing_file_or_ref`. NAULA_NOT_FOUND is answered only for a home that is gone; a reader
 * that cannot read a kind of home refuses it, which custody reports as `unverifiable`. Bytes are released with
 * naula_memory_release. `root`, read only when `size` covers it and it is set, writes into `root` the root commit `ref`
 * reaches by first parents as a NUL-terminated whole id, of which custody compares no more than 65 bytes; a reader that
 * holds the history whole says in one call what id a tip is of. Without it custody cannot afford that walk at first
 * contact and trusts a parentless id the tip holds (spec 5.5). A read that times out leaves the home unheard. First shape ends
 * at `read_file`.
 */
typedef struct naula_history {
    uint32_t size;
    void *context;
    naula_status (*contains)(void *context, const naula_place *home, const char *ref, const char *commit,
                             int *contained, naula_refusal *refusal);
    naula_status (*commit)(void *context, const naula_place *home, const char *ref, naula_commit *commit,
                           naula_refusal *refusal);
    naula_status (*read_file)(void *context, const naula_place *home, const char *commit, const char *path,
                              uint8_t **bytes, size_t *length, naula_refusal *refusal);
    naula_status (*root)(void *context, const naula_place *home, const char *ref, char root[65],
                         naula_refusal *refusal);
} naula_history;

#ifdef __cplusplus
}
#endif

#endif
