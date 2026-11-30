#ifndef NAULA_CACHE_INTERNAL_H
#define NAULA_CACHE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/status.h"

#define NAULA_CACHE_PROBLEM_SIZE 256
#define NAULA_CACHE_ANCHOR_SIZE 65

/** The most homes one record holds: the writer never writes more than the reader accepts. */
#define NAULA_CACHE_HOME_LIMIT 64

/**
 * What a record says of a home. ADMITTED was admitted at the true tip the record keeps and alone is served offline;
 * GUARD is kept only so its number still guards its account. A number that answered gone is a GUARD
 * and is asked again on the next run: a 404 is definite only for the run that saw it, since an expired token on a
 * private repo answers the same.
 */
typedef enum cache_state { CACHE_ADMITTED = 1, CACHE_GUARD = 2 } cache_state;

/** One home, by number and the account it was under or by domain: its state, when it was last seen, its validator. */
typedef struct cache_home {
    naula_place place;
    char *account;
    cache_state state;
    int64_t seen;
    char *etag;
} cache_home;

/**
 * A record. `tip` is the true tip custody last reached, the commit the next run starts from, and `stated` the version
 * on its line that last stated `homes`, empty for none, so the next run walks only what came after `tip`. `line` is the
 * newest commit whose first-parent line was verified to reach `root`, the tip's first-parent root. `at` is the normalised
 * `at` the record was written for. `foreign` marks a record found under this
 * anchor's name for another `at`: it is not used, and never overwritten.
 */
typedef struct identity_cache {
    cache_home *homes;
    size_t count;
    char tip[65];
    char stated[65];
    int stated_known;
    char line[65];
    char root[65];
    int present;
    int foreign;
    char **at;
    size_t at_count;
} identity_cache;

/**
 * A consumer's `at`, normalised: each place in its text form (`github:7`, `gitea@git.example.com:12`,
 * `web:naula.dev` or the url) with hosts and domains lowercased, GitHub's own host dropped since a GitHub home may
 * write it or leave it out, numbers without leading zeros, sorted bytewise and without duplicates. Release with
 * naula_cache_release_texts.
 */
naula_status naula_cache_normal_at(const naula_place *places, size_t count, char ***texts, size_t *text_count);

void naula_cache_release_texts(char **texts, size_t count);

/**
 * The anchor a record belongs to: the 64 lowercase hex of the sha256 of the normalised `at` joined by "\n" with no
 * trailing newline. One record per anchor keeps a consumer's answer, offline or stale, its own: another consumer's
 * first contact with a copy never shapes it.
 */
naula_status naula_cache_anchor(const naula_place *places, size_t count, char anchor[NAULA_CACHE_ANCHOR_SIZE]);

/**
 * Reads `<directory>/identities/<hex>-<anchor>.json`. A missing file leaves `present` 0 and `problem` empty; a file
 * that cannot be read, is not a confirmation record for `hex`, or was written for an `at` other than `at` also leaves
 * `present` 0, with `problem` saying why, so it is never trusted; the last sets `foreign`. `at` NULL accepts the
 * record's own `at`, for reading another consumer's record. Answers NAULA_OUT_OF_MEMORY or NAULA_OK.
 */
naula_status naula_cache_read(const char *directory, const char *hex, const char *anchor, char *const *at,
                              size_t at_count, identity_cache *cache, char *problem);

/**
 * Replaces the record whole, stating `cache->at`: written to a temporary file beside it, then renamed over it. Past
 * NAULA_CACHE_HOME_LIMIT the oldest GUARD homes are left out; when ADMITTED homes alone pass it, nothing is written.
 * A record that could not be written is left as it was and `problem` says why. Answers NAULA_OUT_OF_MEMORY or
 * NAULA_OK.
 */
naula_status naula_cache_write(const char *directory, const char *hex, const char *anchor, const identity_cache *cache,
                               char *problem);

/** The anchors of every record of `hex` in the cache, other than `except`. Release with naula_cache_release_texts. */
naula_status naula_cache_other_anchors(const char *directory, const char *hex, const char *except, char ***anchors,
                                       size_t *count);

void naula_cache_release(identity_cache *cache);

/** Whether `name` is a temporary file a writer of records makes: `<hex>-<64 hex>.json.<anything>.tmp`. */
int naula_cache_is_temporary_name(const char *name);

/** How old a temporary file must be before a later writer removes it as left behind. */
#define NAULA_CACHE_STALE_SECONDS 3600

/** The whole file at `path`: NAULA_NOT_FOUND when there is none, NAULA_REFUSED when it cannot be read. */
naula_status naula_cache_file_read(const char *path, uint8_t **bytes, size_t *length);

/**
 * Makes `directory` and its `identities` folder, removes temporary files an earlier writer left there more than an
 * hour ago, writes `bytes` to a new temporary file and renames that over `path`, removing the temporary file on any
 * failure. NAULA_REFUSED when the file system refused.
 */
naula_status naula_cache_file_replace(const char *directory, const char *path, const uint8_t *bytes, size_t length);

/** The file names in `<directory>/identities`, none when it is missing. Release with naula_cache_release_texts. */
naula_status naula_cache_file_names(const char *directory, char ***names, size_t *count);

#endif
