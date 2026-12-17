#ifndef NAULA_CHAIN_FIXTURE_H
#define NAULA_CHAIN_FIXTURE_H

#include <stddef.h>

#include "cJSON.h"
#include "cli_fixture.h"

/** Repos on the forge that depend on each other, with a root of checkouts beside them, for the tests of a chain. */

#define ANY_PUSH "on: push\n"
#define WORKFLOW ".github/workflows/test.yml"
#define RUN(state) "[{\"workflow\":\"" WORKFLOW "\",\"branch\":\"main\",\"event\":\"push\",\"state\":\"" state "\"}]"
#define EVERY(state) "{\"*\":[" RUN(state) "]}"

/** The forge's own repos lie in the case folder `forge`, beside the root of checkouts. */
void folder_of(const char *name, char *path);
void tip_of(const char *name, char tip[65]);
void clone_into_root(const char *name, const char *folder);
/** Serves `name` of the account `org` at `number`, with `extra` members in its file, and clones it to `root/org/name`. */
void publish_with(unsigned number, const char *name, const char *extra, const char *workflow, const char *checks);
void publish(unsigned number, const char *name, const char *extra);
/** A fork of `name` on the forge, one commit ahead of it. */
void fork_repo(unsigned number, const char *name, const char *fork, unsigned parent);
/** One entry of a `dependencies` list: `name`, served at `number`, at its newest commit now. */
void pin(char *out, size_t size, const char *name, unsigned number, const char *more);
void depend(char *out, size_t size, const char *first, const char *second);
void advance(const char *name);
/** `base`; `left` and `right` on it; `top` on both; and `apart` on none. base then gets a newer commit. */
void make_diamond(void);
/** Drops the carriage returns a text stream adds on Windows, so whole lines compare on every system. */
void drop_returns(char *text);
const cJSON *member(const cJSON *object, const char *name);
const char *text_at(const cJSON *object, const char *name);
/** The entry of `list` whose `name` is `name`, NULL for none. */
const cJSON *named(const cJSON *list, const char *name);
void expect_git(const char *path, const char *const *arguments, const char *wanted, const char *label);
void in_root(const char *name, char *path);
void id_of(const char *name, char id[80]);
/** A newer commit in the forge's repo, each one another. */
void go_on(const char *name);
void write_hook(const char *repository, const char *name, const char *text);

/** The checks that failed in here, which are counted apart from the driver's; add them before the summary. */
int chain_fixture_check_failures(void);

#endif
