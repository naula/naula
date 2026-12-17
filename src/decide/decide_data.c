#include "decide/decide_data.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "naula/json.h"
#include "naula/memory.h"

#define LARGEST_WHOLE_NUMBER 9007199254740992.0

typedef enum value_kind {
    VALUE_MISSING = 0,
    VALUE_TEXT,
    VALUE_WHOLE,
    VALUE_NUMBER,
    VALUE_FLAG,
    VALUE_TABLE,
    VALUE_UNREAD
} value_kind;

struct data_table;

typedef struct data_value {
    value_kind kind;
    const char *text;
    int64_t whole;
    double number;
    int flag;
    const struct data_table *table;
} data_value;

/** `name` is NULL in a list. */
typedef struct data_member {
    const char *name;
    data_value value;
} data_member;

/** `members` are in the order a walk takes; `by_name` sorts an object's for the lookup of one. */
typedef struct data_table {
    const decide_data *data;
    size_t number;
    data_member *members;
    const data_member **by_name;
    size_t count;
    int is_list;
} data_table;

/** The first of `tables` is the whole. `json` owns the texts of the settings; those of facts are the subject's. */
struct decide_data {
    const char *title;
    decide_unread unread;
    cJSON *json;
    data_table *tables;
    size_t table_count;
    data_member *members;
    const data_member **by_name;
    size_t member_count;
};

/** Their addresses alone count, as keys no script can make. */
static const char guards_key = 0;
static const char table_key = 0;

static void *allocate_zeroed(size_t count, size_t size) {
    void *block = naula_memory_allocate(count * size + 1);
    if (block != NULL) {
        memset(block, 0, count * size + 1);
    }
    return block;
}

static naula_status allocate_data(const char *title, size_t tables, size_t members, decide_data **data) {
    decide_data *made = allocate_zeroed(1, sizeof *made);
    *data = NULL;
    if (made == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    made->title = title;
    made->tables = allocate_zeroed(tables, sizeof *made->tables);
    made->members = allocate_zeroed(members, sizeof *made->members);
    made->by_name = allocate_zeroed(members, sizeof *made->by_name);
    if (made->tables == NULL || made->members == NULL || made->by_name == NULL) {
        decide_data_release(made);
        return NAULA_OUT_OF_MEMORY;
    }
    *data = made;
    return NAULA_OK;
}

void decide_data_release(decide_data *data) {
    if (data == NULL) {
        return;
    }
    cJSON_Delete(data->json);
    naula_memory_release(data->tables);
    naula_memory_release(data->members);
    naula_memory_release((void *)data->by_name);
    naula_memory_release(data);
}

/** The next table, with room for `count` members, all of them missing, numbered as they are taken. */
static data_table *take_table(decide_data *data, size_t count, int is_list) {
    data_table *table = &data->tables[data->table_count];
    table->data = data;
    table->number = data->table_count++;
    table->members = data->members + data->member_count;
    table->by_name = data->by_name + data->member_count;
    table->count = count;
    table->is_list = is_list;
    data->member_count += count;
    return table;
}

/** Equal names keep the order they were written in. */
static int compare_members(const void *left, const void *right) {
    const data_member *first = *(const data_member *const *)left;
    const data_member *second = *(const data_member *const *)right;
    int order = strcmp(first->name, second->name);
    return order != 0 ? order : (first > second) - (first < second);
}

static void sort_names(data_table *table) {
    for (size_t index = 0; index < table->count; index++) {
        table->by_name[index] = &table->members[index];
    }
    qsort((void *)table->by_name, table->count, sizeof *table->by_name, compare_members);
}

/** Of members with one name the first keeps its place and takes the last one's value, as JavaScript reads them. */
static void join_equal_names(data_table *table) {
    for (size_t start = 0; start < table->count;) {
        size_t end = start + 1;
        while (end < table->count && strcmp(table->by_name[start]->name, table->by_name[end]->name) == 0) {
            end++;
        }
        if (end - start > 1) {
            data_value last = table->by_name[end - 1]->value;
            for (size_t index = start; index < end; index++) {
                table->members[table->by_name[index] - table->members].value.kind = VALUE_MISSING;
            }
            table->members[table->by_name[start] - table->members].value = last;
        }
        start = end;
    }
}

static void drop_missing(data_table *table) {
    size_t kept = 0;
    for (size_t index = 0; index < table->count; index++) {
        if (table->members[index].value.kind != VALUE_MISSING) {
            table->members[kept++] = table->members[index];
        }
    }
    table->count = kept;
}

/** A list keeps a missing value between others, as a hole, and none at its end, so its length is its last value's place. */
static void cut_last_missing(data_table *table) {
    while (table->count > 0 && table->members[table->count - 1].value.kind == VALUE_MISSING) {
        table->count--;
    }
}

static void count_json(const cJSON *value, size_t *tables, size_t *members) {
    *tables += cJSON_IsObject(value) || cJSON_IsArray(value);
    for (const cJSON *member = value->child; member != NULL; member = member->next) {
        *members += 1;
        count_json(member, tables, members);
    }
}

static const data_table *fill_from_json(decide_data *data, const cJSON *value);

static data_value value_of_json(decide_data *data, const cJSON *value) {
    data_value made = {VALUE_MISSING, NULL, 0, 0, 0, NULL};
    if (cJSON_IsString(value)) {
        made.kind = VALUE_TEXT;
        made.text = value->valuestring;
    } else if (cJSON_IsNumber(value)) {
        made.number = value->valuedouble;
        int is_whole = fabs(made.number) <= LARGEST_WHOLE_NUMBER && floor(made.number) == made.number;
        made.kind = is_whole ? VALUE_WHOLE : VALUE_NUMBER;
        made.whole = is_whole ? (int64_t)made.number : 0;
    } else if (cJSON_IsBool(value)) {
        made.kind = VALUE_FLAG;
        made.flag = cJSON_IsTrue(value);
    } else if (!cJSON_IsNull(value)) {
        made.kind = VALUE_TABLE;
        made.table = fill_from_json(data, value);
    }
    return made;
}

static const data_table *fill_from_json(decide_data *data, const cJSON *value) {
    size_t count = 0;
    for (const cJSON *member = value->child; member != NULL; member = member->next) {
        count++;
    }
    data_table *table = take_table(data, count, cJSON_IsArray(value));
    size_t place = 0;
    for (const cJSON *member = value->child; member != NULL; member = member->next) {
        table->members[place].name = member->string;
        table->members[place++].value = value_of_json(data, member);
    }
    if (table->is_list) {
        cut_last_missing(table);
        return table;
    }
    sort_names(table);
    join_equal_names(table);
    drop_missing(table);
    sort_names(table);
    return table;
}

naula_status decide_data_from_json(const char *text, decide_data **data, const char **reason) {
    *data = NULL;
    cJSON *json = NULL;
    naula_status status = naula_json_parse((const uint8_t *)text, strlen(text), &json, reason);
    if (status == NAULA_OK && !cJSON_IsObject(json)) {
        *reason = "is no JSON object";
        status = NAULA_MALFORMED;
    }
    size_t tables = 0;
    size_t members = 0;
    if (status == NAULA_OK) {
        count_json(json, &tables, &members);
        status = allocate_data("the settings", tables, members, data);
    }
    if (status != NAULA_OK) {
        cJSON_Delete(json);
        return status;
    }
    (*data)->json = json;
    fill_from_json(*data, json);
    return NAULA_OK;
}

/**
 * @implNote The number is the place of the fact and not of the list among the lists that could be read: Lua keeps the table
 * under it, so the memory in use would tell that a list before this one is unread.
 */
static const data_table *fill_from_list(decide_data *data, const decide_fact *fact, size_t place) {
    data_table *table = take_table(data, fact->list_count, 1);
    table->number = place + 1;
    for (size_t index = 0; index < fact->list_count; index++) {
        table->members[index].value.kind = VALUE_TEXT;
        table->members[index].value.text = fact->list[index];
    }
    return table;
}

static data_value value_of_fact(decide_data *data, const decide_fact *fact, size_t place) {
    data_value made = {VALUE_UNREAD, NULL, 0, 0, 0, NULL};
    if (fact->kind == DECIDE_FACT_TEXT) {
        made.kind = VALUE_TEXT;
        made.text = fact->text;
    } else if (fact->kind == DECIDE_FACT_NUMBER) {
        made.kind = VALUE_WHOLE;
        made.whole = fact->number;
    } else if (fact->kind == DECIDE_FACT_FLAG) {
        made.kind = VALUE_FLAG;
        made.flag = fact->flag;
    } else if (fact->kind == DECIDE_FACT_LIST) {
        made.kind = VALUE_TABLE;
        made.table = fill_from_list(data, fact, place);
    }
    return made;
}

naula_status decide_data_from_facts(const decide_subject *subject, decide_unread unread, decide_data **data) {
    size_t members = subject->fact_count;
    for (size_t index = 0; index < subject->fact_count; index++) {
        members += subject->facts[index].list_count;
    }
    naula_status status = allocate_data("repo", subject->fact_count + 1, members, data);
    if (status != NAULA_OK) {
        return status;
    }
    (*data)->unread = unread;
    data_table *table = take_table(*data, subject->fact_count, 0);
    for (size_t index = 0; index < subject->fact_count; index++) {
        table->members[index].name = subject->facts[index].name;
        table->members[index].value = value_of_fact(*data, &subject->facts[index], index);
    }
    sort_names(table);
    return NAULA_OK;
}

static const data_table *table_at(lua_State *state, int index) {
    lua_rawgetp(state, index, &table_key);
    const data_table *table = lua_touserdata(state, -1);
    lua_pop(state, 1);
    return table;
}

int decide_data_holds(lua_State *state, int index) {
    return lua_istable(state, index) && table_at(state, index) != NULL;
}

/** Pushes the Lua table for `table`: the same one each time, so it equals itself. */
static void push_table(lua_State *state, const data_table *table) {
    luaL_checkstack(state, 4, "too many values");
    lua_rawgetp(state, LUA_REGISTRYINDEX, table->data);
    if (lua_rawgeti(state, -1, (lua_Integer)table->number + 1) == LUA_TNIL) {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_pushlightuserdata(state, (void *)table);
        lua_rawsetp(state, -2, &table_key);
        lua_rawgetp(state, LUA_REGISTRYINDEX, &guards_key);
        lua_setmetatable(state, -2);
        lua_pushvalue(state, -1);
        lua_rawseti(state, -3, (lua_Integer)table->number + 1);
    }
    lua_remove(state, -2);
}

static void push_value(lua_State *state, const data_value *value) {
    switch (value->kind) {
    case VALUE_TEXT:
        lua_pushstring(state, value->text);
        break;
    case VALUE_WHOLE:
        lua_pushinteger(state, value->whole);
        break;
    case VALUE_NUMBER:
        lua_pushnumber(state, value->number);
        break;
    case VALUE_FLAG:
        lua_pushboolean(state, value->flag);
        break;
    case VALUE_TABLE:
        push_table(state, value->table);
        break;
    default:
        lua_pushnil(state);
        break;
    }
}

static const data_member *find_in_list(lua_State *state, const data_table *table, int key) {
    int is_whole = 0;
    lua_Integer place = lua_type(state, key) == LUA_TNUMBER ? lua_tointegerx(state, key, &is_whole) : 0;
    return is_whole && place >= 1 && (lua_Unsigned)place <= table->count ? &table->members[place - 1] : NULL;
}

static const data_member *find_in_object(lua_State *state, const data_table *table, int key) {
    if (lua_type(state, key) != LUA_TSTRING) {
        return NULL;
    }
    size_t length = 0;
    const char *name = lua_tolstring(state, key, &length);
    size_t low = 0;
    size_t high = strlen(name) == length ? table->count : 0;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int order = strcmp(name, table->by_name[middle]->name);
        if (order == 0) {
            return table->by_name[middle];
        }
        if (order < 0) {
            high = middle;
        } else {
            low = middle + 1;
        }
    }
    return NULL;
}

static const data_member *find_member(lua_State *state, const data_table *table, int key) {
    return table->is_list ? find_in_list(state, table, key) : find_in_object(state, table, key);
}

static int read_member(lua_State *state) {
    const data_table *table = table_at(state, 1);
    const data_member *member = find_member(state, table, 2);
    if (member == NULL) {
        lua_pushnil(state);
    } else if (member->value.kind == VALUE_UNREAD) {
        return table->data->unread(state, member->name);
    } else {
        push_value(state, &member->value);
    }
    return 1;
}

static int measure_table(lua_State *state) {
    const data_table *table = table_at(state, 1);
    lua_pushinteger(state, table->is_list ? (lua_Integer)table->count : 0);
    return 1;
}

int decide_data_refuse_write(lua_State *state) {
    return luaL_error(state, "%s cannot be changed", table_at(state, 1)->data->title);
}

static int push_place(lua_State *state, const data_table *table, size_t place) {
    if (table->is_list) {
        lua_pushinteger(state, (lua_Integer)place + 1);
    } else {
        lua_pushstring(state, table->members[place].name);
    }
    push_value(state, &table->members[place].value);
    return 2;
}

int decide_data_next(lua_State *state) {
    const data_table *table = table_at(state, 1);
    size_t place = 0;
    if (!lua_isnil(state, 2)) {
        const data_member *member = find_member(state, table, 2);
        if (member == NULL) {
            return luaL_error(state, "invalid key to 'next'");
        }
        place = (size_t)(member - table->members) + 1;
    }
    while (place < table->count && table->members[place].value.kind == VALUE_MISSING) {
        place++;
    }
    for (size_t index = 0; table->data->unread != NULL && index < table->count && index <= place; index++) {
        if (table->members[index].value.kind == VALUE_UNREAD) {
            return table->data->unread(state, table->members[index].name);
        }
    }
    if (place < table->count) {
        return push_place(state, table, place);
    }
    lua_pushnil(state);
    return 1;
}

void decide_data_open(lua_State *state) {
    static const luaL_Reg guards[] = {{"__index", read_member},
                                      {"__newindex", decide_data_refuse_write},
                                      {"__len", measure_table},
                                      {NULL, NULL}};
    luaL_newlib(state, guards);
    lua_pushboolean(state, 0);
    lua_setfield(state, -2, "__metatable");
    lua_rawsetp(state, LUA_REGISTRYINDEX, &guards_key);
}

void decide_data_push(lua_State *state, const decide_data *data) {
    lua_newtable(state);
    lua_rawsetp(state, LUA_REGISTRYINDEX, data);
    push_table(state, &data->tables[0]);
}
