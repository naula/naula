#include "decide/decide_settings.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "naula/json.h"
#include "naula/memory.h"

#define LARGEST_WHOLE_NUMBER 9007199254740992.0

/** One value of an object or a list. `name` is NULL in a list, and `table` is set for an object or a list alone. */
typedef struct settings_member {
    const char *name;
    const cJSON *value;
    size_t table;
} settings_member;

/** `members` are in the order they are written in; `by_name` sorts an object's for the lookup of one. */
typedef struct settings_table {
    settings_member *members;
    const settings_member **by_name;
    size_t count;
    int is_list;
} settings_table;

struct decide_settings {
    cJSON *root;
    settings_table *tables;
    size_t table_count;
    settings_member *members;
    const settings_member **by_name;
    size_t member_count;
};

/** Their addresses alone count: where the settings, the tables made of them and the number of each are kept in Lua. */
static const char settings_key = 0;
static const char made_tables_key = 0;
static const char number_key = 0;

static int is_table(const cJSON *value) {
    return cJSON_IsObject(value) || cJSON_IsArray(value);
}

static void count_tables(const cJSON *value, size_t *tables, size_t *members) {
    *tables += 1;
    for (const cJSON *member = value->child; member != NULL; member = member->next) {
        *members += 1;
        if (is_table(member)) {
            count_tables(member, tables, members);
        }
    }
}

static int compare_names(const void *left, const void *right) {
    const settings_member *first = *(const settings_member *const *)left;
    const settings_member *second = *(const settings_member *const *)right;
    return strcmp(first->name, second->name);
}

/** A list keeps a `null` between its values, as a hole, and none at its end, so its length is its last value's place. */
static void cut_last_nulls(settings_table *table) {
    while (table->is_list && table->count > 0 && cJSON_IsNull(table->members[table->count - 1].value)) {
        table->count--;
    }
}

static size_t fill_table(decide_settings *settings, const cJSON *value) {
    size_t number = settings->table_count++;
    settings_table *table = &settings->tables[number];
    table->members = settings->members + settings->member_count;
    table->by_name = settings->by_name + settings->member_count;
    table->is_list = cJSON_IsArray(value);
    for (const cJSON *member = value->child; member != NULL; member = member->next) {
        if (table->is_list || !cJSON_IsNull(member)) {
            table->members[table->count].name = member->string;
            table->members[table->count].value = member;
            table->count++;
        }
    }
    cut_last_nulls(table);
    settings->member_count += table->count;
    for (size_t index = 0; index < table->count; index++) {
        table->by_name[index] = &table->members[index];
        if (is_table(table->members[index].value)) {
            table->members[index].table = fill_table(settings, table->members[index].value);
        }
    }
    if (!table->is_list) {
        qsort((void *)table->by_name, table->count, sizeof *table->by_name, compare_names);
    }
    return number;
}

static void *allocate_zeroed(size_t count, size_t size) {
    void *block = naula_memory_allocate(count * size + 1);
    if (block != NULL) {
        memset(block, 0, count * size + 1);
    }
    return block;
}

naula_status decide_settings_read(const char *text, decide_settings **settings, const char **reason) {
    *settings = NULL;
    cJSON *root = NULL;
    naula_status status = naula_json_parse_keeping_last_value((const uint8_t *)text, strlen(text), &root, reason);
    if (status == NAULA_OK && !cJSON_IsObject(root)) {
        *reason = "is no JSON object";
        cJSON_Delete(root);
        return NAULA_MALFORMED;
    }
    if (status != NAULA_OK) {
        return status;
    }
    decide_settings *made = allocate_zeroed(1, sizeof *made);
    if (made == NULL) {
        cJSON_Delete(root);
        return NAULA_OUT_OF_MEMORY;
    }
    size_t tables = 0;
    size_t members = 0;
    count_tables(root, &tables, &members);
    made->root = root;
    made->tables = allocate_zeroed(tables, sizeof *made->tables);
    made->members = allocate_zeroed(members, sizeof *made->members);
    made->by_name = allocate_zeroed(members, sizeof *made->by_name);
    if (made->tables == NULL || made->members == NULL || made->by_name == NULL) {
        decide_settings_release(made);
        return NAULA_OUT_OF_MEMORY;
    }
    fill_table(made, root);
    *settings = made;
    return NAULA_OK;
}

void decide_settings_release(decide_settings *settings) {
    if (settings == NULL) {
        return;
    }
    cJSON_Delete(settings->root);
    naula_memory_release(settings->tables);
    naula_memory_release(settings->members);
    naula_memory_release((void *)settings->by_name);
    naula_memory_release(settings);
}

static const settings_table *table_at(lua_State *state, int index) {
    lua_rawgetp(state, LUA_REGISTRYINDEX, &settings_key);
    const decide_settings *settings = lua_touserdata(state, -1);
    lua_pop(state, 1);
    lua_rawgetp(state, index, &number_key);
    size_t number = (size_t)lua_tointeger(state, -1);
    lua_pop(state, 1);
    return &settings->tables[number];
}

int decide_settings_holds(lua_State *state, int index) {
    if (!lua_istable(state, index)) {
        return 0;
    }
    int type = lua_rawgetp(state, index, &number_key);
    lua_pop(state, 1);
    return type == LUA_TNUMBER;
}

/** Pushes the Lua table for a table of the settings: the same one each time, so it equals itself. */
static void push_table(lua_State *state, size_t number) {
    luaL_checkstack(state, 4, "the settings are nested too deep");
    lua_rawgetp(state, LUA_REGISTRYINDEX, &made_tables_key);
    if (lua_rawgeti(state, -1, (lua_Integer)number + 1) == LUA_TNIL) {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_pushinteger(state, (lua_Integer)number);
        lua_rawsetp(state, -2, &number_key);
        lua_getmetatable(state, -2);
        lua_setmetatable(state, -2);
        lua_pushvalue(state, -1);
        lua_rawseti(state, -3, (lua_Integer)number + 1);
    }
    lua_remove(state, -2);
}

static void push_number(lua_State *state, double number) {
    if (number >= -LARGEST_WHOLE_NUMBER && number <= LARGEST_WHOLE_NUMBER && floor(number) == number) {
        lua_pushinteger(state, (lua_Integer)number);
    } else {
        lua_pushnumber(state, number);
    }
}

static void push_member(lua_State *state, const settings_member *member) {
    if (member == NULL || cJSON_IsNull(member->value)) {
        lua_pushnil(state);
    } else if (is_table(member->value)) {
        push_table(state, member->table);
    } else if (cJSON_IsString(member->value)) {
        lua_pushstring(state, member->value->valuestring);
    } else if (cJSON_IsNumber(member->value)) {
        push_number(state, member->value->valuedouble);
    } else {
        lua_pushboolean(state, cJSON_IsTrue(member->value));
    }
}

static const settings_member *find_in_list(lua_State *state, const settings_table *table, int key) {
    int is_whole = 0;
    lua_Integer place = lua_type(state, key) == LUA_TNUMBER ? lua_tointegerx(state, key, &is_whole) : 0;
    return is_whole && place >= 1 && (lua_Unsigned)place <= table->count ? &table->members[place - 1] : NULL;
}

static const settings_member *find_in_object(lua_State *state, const settings_table *table, int key) {
    if (lua_type(state, key) != LUA_TSTRING) {
        return NULL;
    }
    size_t length = 0;
    settings_member wanted = {lua_tolstring(state, key, &length), NULL, 0};
    const settings_member *wanted_place = &wanted;
    if (strlen(wanted.name) != length || table->count == 0) {
        return NULL;
    }
    const settings_member **found =
        bsearch(&wanted_place, table->by_name, table->count, sizeof *table->by_name, compare_names);
    return found == NULL ? NULL : *found;
}

static const settings_member *find_member(lua_State *state, const settings_table *table, int key) {
    return table->is_list ? find_in_list(state, table, key) : find_in_object(state, table, key);
}

static int read_member(lua_State *state) {
    push_member(state, find_member(state, table_at(state, 1), 2));
    return 1;
}

static int measure_table(lua_State *state) {
    const settings_table *table = table_at(state, 1);
    lua_pushinteger(state, table->is_list ? (lua_Integer)table->count : 0);
    return 1;
}

int decide_settings_refuse_write(lua_State *state) {
    return luaL_error(state, "the settings cannot be changed");
}

int decide_settings_next(lua_State *state) {
    const settings_table *table = table_at(state, 1);
    size_t place = 0;
    if (!lua_isnil(state, 2)) {
        const settings_member *member = find_member(state, table, 2);
        if (member == NULL) {
            return luaL_error(state, "invalid key to 'next'");
        }
        place = (size_t)(member - table->members) + 1;
    }
    while (place < table->count && cJSON_IsNull(table->members[place].value)) {
        place++;
    }
    if (place == table->count) {
        lua_pushnil(state);
        return 1;
    }
    if (table->is_list) {
        lua_pushinteger(state, (lua_Integer)place + 1);
    } else {
        lua_pushstring(state, table->members[place].name);
    }
    push_member(state, &table->members[place]);
    return 2;
}

void decide_settings_push(lua_State *state, const decide_settings *settings) {
    static const luaL_Reg guards[] = {{"__index", read_member},
                                      {"__newindex", decide_settings_refuse_write},
                                      {"__len", measure_table},
                                      {NULL, NULL}};
    lua_pushlightuserdata(state, (void *)settings);
    lua_rawsetp(state, LUA_REGISTRYINDEX, &settings_key);
    lua_newtable(state);
    luaL_newlib(state, guards);
    lua_pushboolean(state, 0);
    lua_setfield(state, -2, "__metatable");
    lua_setmetatable(state, -2);
    lua_rawsetp(state, LUA_REGISTRYINDEX, &made_tables_key);
    push_table(state, 0);
}
