#ifndef NAULA_FAKE_FORGE_H
#define NAULA_FAKE_FORGE_H

#include <stddef.h>
#include <stdint.h>

#include "naula/provider.h"

#define X "dd92836cca7c292258635112ecfe1acb7b4f6ecd"
#define ID "git:" X
#define FAKE_TOKEN "fake-token-for-the-forge"
#define HOME(account) "{\"provider\":\"forge\",\"account\":\"" account "\"}"
#define HOME_AT(host, account) "{\"provider\":\"forge\",\"host\":\"" host "\",\"account\":\"" account "\"}"

/**
 * One repository the forge serves. Every repository reads one shared commit graph, as clones of one history do, and
 * holds a commit only when one of its branches reaches it. `development` is the tip of its development branch, NULL
 * for none, `main_tip` the tip of its default branch.
 */
typedef struct fake_repo {
    const char *host;
    uint64_t number;
    const char *account;
    const char *name;
    const char *default_branch;
    const char *development;
    const char *main_tip;
    uint64_t fork_parent;
    int gone;
    int times_out;
    int find_times_out;
    int unreachable;
    int history_times_out;
} fake_repo;

void fake_forge_reset(void);

/**
 * A commit labelled `label` on `parent` (NULL for a root) holding `file`. Its id is derived from the label, so one
 * label grown twice is one commit.
 */
const char *fake_grow(const char *label, const char *parent, const char *file);

/** A merge commit whose first parent is `first` and second `second`, holding `file`. */
const char *fake_merge(const char *label, const char *first, const char *second, const char *file);

/** The root commit X, holding no repo.json. */
const char *fake_root(void);

/** Another root commit, by its whole id: a 64 hex id makes every commit grown on it 64 hex too. */
const char *fake_root_of(const char *id);

fake_repo *fake_add_repo(const char *host, uint64_t number, const char *account, const char *name, const char *tip);

fake_repo *fake_find_repo(const char *host, uint64_t number);

/** A repo.json text: `homes` NULL leaves the member out, `stated_id` NULL leaves `id` out. */
const char *fake_repo_file(const char *name, const char *homes, const char *stated_id);

/** A repo.json text carrying an org declaration whose accounts are `accounts` (a JSON list of homes), no `homes`. */
const char *fake_declaring_file(const char *name, const char *org_name, const char *accounts);

const char *fake_forge_log(void);
void fake_forge_forget_log(void);
int fake_forge_wrong_tokens(void);

const naula_provider *fake_forge_provider(void);

const char *fake_token(void *context, const char *provider, const char *host);

#endif
