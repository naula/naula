#ifndef NAULA_DECIDE_LUA_CONFIG_H
#define NAULA_DECIDE_LUA_CONFIG_H

/**
 * What naula sets in Lua so that a script answers the same each run: lua.h includes this file itself, as LUA_USER_H, in
 * every file of Lua, so none of them is changed. Nothing a script sees may come from an address, a clock or the system.
 */

/** Writes `number` as Lua does, but a NaN always as `nan`, where systems write its sign or a word of their own. */
int decide_number_text(char *text, size_t size, double number);

#undef lua_number2str
#define lua_number2str(text, size, number) decide_number_text((text), (size), (number))

#define luai_makeseed(state) ((void)(state), 0x6E61756Cu)
#define l_randomizePivot() 0u

/**
 * @implNote Lua places a table or function used as a key by its address, so `pairs` over such keys came out in another
 * order each run. Here they all start at one place and follow each other as they were set, so a table
 * of n such keys costs n * n steps: 20000 take about a second. ltable.c alone places keys.
 */
#if defined(ltable_c)
#include "llimits.h"
#undef point2uint
#define point2uint(pointer) ((void)(pointer), 0u)
#endif

#endif
