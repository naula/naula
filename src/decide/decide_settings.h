#ifndef NAULA_DECIDE_SETTINGS_H
#define NAULA_DECIDE_SETTINGS_H

#include "lua.h"
#include "naula/status.h"

/**
 * A script's settings, read once and shown to the Lua state of each repo: only what a script touches is made in it, so
 * their size does not count again for each repo. A script sees read-only tables, so nothing it does reaches the next one.
 */
typedef struct decide_settings decide_settings;

/** Reads a JSON object; NAULA_MALFORMED with `reason` for anything else. Release with decide_settings_release. */
naula_status decide_settings_read(const char *text, decide_settings **settings, const char **reason);
void decide_settings_release(decide_settings *settings);

/** Pushes the settings as a table. `settings` must outlive the state. */
void decide_settings_push(lua_State *state, const decide_settings *settings);

/** Whether the value is a table of the settings. */
int decide_settings_holds(lua_State *state, int index);

/**
 * `next` for a table of the settings, with the table at 1 and the key at 2: members come in the order they are written
 * in, and one that is `null` is missing.
 */
int decide_settings_next(lua_State *state);

/** Fails the script for a write to the settings. */
int decide_settings_refuse_write(lua_State *state);

#endif
