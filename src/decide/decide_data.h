#ifndef NAULA_DECIDE_DATA_H
#define NAULA_DECIDE_DATA_H

#include "decide/decide_exchange.h"
#include "lua.h"
#include "naula/status.h"

/**
 * What a script is given, `repo` or the settings, held outside Lua. The script sees tables that are empty to Lua itself:
 * each member is looked up here when it is asked for, and none can be written. So neither a length nor the memory in use
 * tells what is in them, and nothing a script does reaches the next repo.
 */
typedef struct decide_data decide_data;

/** Raises the error of a script that touched the fact `name`, which could not be read; never returns. */
typedef int (*decide_unread)(lua_State *state, const char *name);

/**
 * The settings: a JSON object, whose `null` members are missing and where the last of two members of one name counts.
 * NAULA_MALFORMED with `reason` for anything else. Release with decide_data_release.
 */
naula_status decide_data_from_json(const char *text, decide_data **data, const char **reason);

/** `repo`, its members in the order of the subject's facts. The subject must outlive it. */
naula_status decide_data_from_facts(const decide_subject *subject, decide_unread unread, decide_data **data);
void decide_data_release(decide_data *data);

/** Makes ready a fresh state for any decide_data_push. */
void decide_data_open(lua_State *state);

/** Pushes the table a script sees. `data` must outlive the state. */
void decide_data_push(lua_State *state, const decide_data *data);

/** Whether the value is a table decide_data_push made, or one within it. */
int decide_data_holds(lua_State *state, int index);

/**
 * `next` for such a table, with the table at 1 and the key at 2. It goes by the one order of the members, and touches
 * every one up to the member it answers, so it never passes an unread fact.
 */
int decide_data_next(lua_State *state);

/** Fails the script for a write to the table at 1. */
int decide_data_refuse_write(lua_State *state);

#endif
