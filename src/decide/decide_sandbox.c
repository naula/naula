#include "decide/decide_sandbox.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "naula/json.h"
#include "naula/memory.h"

#define MESSAGE_SIZE 1024
#define UNREAD_MESSAGE "the fact %s could not be read now"
#define LARGEST_WHOLE_NUMBER 9007199254740992.0

typedef struct sandbox {
    const decide_question *question;
    const cJSON *settings;
    const decide_subject *subject;
    int is_asking;
    size_t memory_used;
    int system_memory_ran_out;
    int touched_an_unread_fact;
    size_t answers_size;
    char message[MESSAGE_SIZE];
} sandbox;

int decide_number_text(char *text, size_t size, double number) {
    return isnan(number) ? snprintf(text, size, "nan") : snprintf(text, size, "%.14g", number);
}

static sandbox *sandbox_of(lua_State *state) {
    return *(sandbox **)lua_getextraspace(state);
}

/** @implNote For a new block Lua passes the kind of object in `old_size`, not a size. */
static void *allocate_within_limit(void *context, void *block, size_t old_size, size_t new_size) {
    sandbox *box = context;
    size_t held = block == NULL ? 0 : old_size;
    if (new_size == 0) {
        naula_memory_release(block);
        box->memory_used -= held;
        return NULL;
    }
    if (new_size > held && new_size - held > DECIDE_MEMORY_LIMIT - box->memory_used) {
        return NULL;
    }
    void *moved = naula_memory_reallocate(block, new_size);
    if (moved == NULL) {
        box->system_memory_ran_out = 1;
        return NULL;
    }
    box->memory_used = box->memory_used - held + new_size;
    return moved;
}

/** Finds the innermost line of the script that is running; 0 where none is, as for a script that does not compile. */
static int find_place(lua_State *state, lua_Debug *place) {
    for (int level = 0; lua_getstack(state, level, place); level++) {
        lua_getinfo(state, "Sl", place);
        if (place->currentline > 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Fails the script for the fact `name`. The sandbox remembers it, so a script that catches the error still fails for it,
 * whatever it answers then.
 */
static int refuse_unread(lua_State *state, const char *name) {
    sandbox *box = sandbox_of(state);
    lua_Debug place;
    if (!box->touched_an_unread_fact) {
        snprintf(box->message, sizeof box->message, UNREAD_MESSAGE, name);
    }
    if (!box->touched_an_unread_fact && find_place(state, &place)) {
        snprintf(box->message, sizeof box->message, "%s:%d: " UNREAD_MESSAGE, place.short_src, place.currentline, name);
    }
    box->touched_an_unread_fact = 1;
    return luaL_error(state, UNREAD_MESSAGE, name);
}

/** `repo`'s __index, whose upvalue holds the names of its unread facts. */
static int read_missing_fact(lua_State *state) {
    lua_settop(state, 2);
    lua_pushvalue(state, 2);
    if (lua_rawget(state, lua_upvalueindex(1)) != LUA_TNIL) {
        return refuse_unread(state, lua_tostring(state, 2));
    }
    return 1;
}

/** Whether the table is a `repo` with unread facts: a script cannot give a table a metatable, so no other has one. */
static int has_unread_facts(lua_State *state, int index) {
    if (!lua_getmetatable(state, index)) {
        return 0;
    }
    lua_pop(state, 1);
    return 1;
}

static const char *first_unread_fact(const decide_subject *subject) {
    for (size_t index = 0; index < subject->fact_count; index++) {
        if (subject->facts[index].kind == DECIDE_FACT_UNREAD) {
            return subject->facts[index].name;
        }
    }
    return "";
}

/** `next`, for which walking a `repo` is reading every fact of it. */
static int script_next(lua_State *state) {
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 2);
    if (has_unread_facts(state, 1)) {
        return refuse_unread(state, first_unread_fact(sandbox_of(state)->subject));
    }
    if (lua_next(state, 1)) {
        return 2;
    }
    lua_pushnil(state);
    return 1;
}

static int script_pairs(lua_State *state) {
    luaL_checkany(state, 1);
    lua_pushcfunction(state, script_next);
    lua_pushvalue(state, 1);
    lua_pushnil(state);
    return 3;
}

static int script_rawget(lua_State *state) {
    luaL_checktype(state, 1, LUA_TTABLE);
    luaL_checkany(state, 2);
    lua_settop(state, 2);
    if (has_unread_facts(state, 1)) {
        lua_gettable(state, 1);
    } else {
        lua_rawget(state, 1);
    }
    return 1;
}

/** Whether Lua writes the value as an address, which differs each run. */
static int is_written_as_address(lua_State *state, int index) {
    int type = lua_type(state, index);
    return type == LUA_TTABLE || type == LUA_TFUNCTION || type == LUA_TUSERDATA || type == LUA_TLIGHTUSERDATA ||
           type == LUA_TTHREAD;
}

static int script_tostring(lua_State *state) {
    luaL_checkany(state, 1);
    if (is_written_as_address(state, 1)) {
        lua_pushstring(state, luaL_typename(state, 1));
    } else {
        luaL_tolstring(state, 1, NULL);
    }
    return 1;
}

static void replace_argument(lua_State *state, int argument, const char *text) {
    lua_pushstring(state, text);
    lua_replace(state, argument);
}

/** Makes the argument one `format` writes alike each run and on every system: no address, and no signed NaN. */
static void settle_argument(lua_State *state, int argument, char conversion) {
    if (conversion == 'p' || (conversion == 's' && is_written_as_address(state, argument))) {
        replace_argument(state, argument, luaL_typename(state, argument));
    } else if (lua_type(state, argument) == LUA_TNUMBER && isnan(lua_tonumber(state, argument))) {
        lua_pushnumber(state, fabs((double)NAN));
        lua_replace(state, argument);
    }
}

/** `string.format`, its upvalue Lua's own, with `%p` written as `%s`. */
static int script_format(lua_State *state) {
    size_t length = 0;
    const char *format = luaL_checklstring(state, 1, &length);
    int last = lua_gettop(state);
    int argument = 1;
    luaL_Buffer settled;
    luaL_buffinit(state, &settled);
    for (size_t index = 0; index < length; index++) {
        luaL_addchar(&settled, format[index]);
        if (format[index] != '%' || index + 1 == length) {
            continue;
        }
        size_t conversion = index + 1;
        while (conversion < length && format[conversion] != '\0' && strchr("-+ #.0123456789", format[conversion]) != NULL) {
            luaL_addchar(&settled, format[conversion]);
            conversion++;
        }
        index = conversion;
        if (conversion == length) {
            break;
        }
        luaL_addchar(&settled, format[conversion] == 'p' ? 's' : format[conversion]);
        if (format[conversion] != '%' && ++argument <= last) {
            settle_argument(state, argument, format[conversion]);
        }
    }
    luaL_pushresult(&settled);
    lua_replace(state, 1);
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, last, 1);
    return 1;
}

/** What a script finds of the base library, by name, so that nothing a later Lua adds comes with it. */
static const char *const kept_functions[] = {"assert", "error",  "getmetatable", "ipairs",   "pcall",  "rawequal", "rawlen",
                                             "rawset", "select", "tonumber",     "type",     "xpcall", "_VERSION"};

static const luaL_Reg own_functions[] = {
    {"next", script_next}, {"pairs", script_pairs}, {"rawget", script_rawget}, {"tostring", script_tostring}, {NULL, NULL}};

static void open_library(lua_State *state, const char *name, lua_CFunction open) {
    lua_pushcfunction(state, open);
    lua_call(state, 0, 1);
    lua_setfield(state, -2, name);
}

static void remove_member(lua_State *state, const char *library, const char *member) {
    lua_getfield(state, -1, library);
    lua_pushnil(state);
    lua_setfield(state, -2, member);
    lua_pop(state, 1);
}

static void settle_format(lua_State *state) {
    lua_getfield(state, -1, "string");
    lua_getfield(state, -1, "format");
    lua_pushcclosure(state, script_format, 1);
    lua_setfield(state, -2, "format");
    lua_pop(state, 1);
}

static void hide_string_metatable(lua_State *state) {
    lua_pushliteral(state, "");
    lua_getmetatable(state, -1);
    lua_pushboolean(state, 0);
    lua_setfield(state, -2, "__metatable");
    lua_pop(state, 2);
}

static void open_globals(lua_State *state) {
    lua_pushcfunction(state, luaopen_base);
    lua_call(state, 0, 1);
    lua_newtable(state);
    for (size_t index = 0; index < sizeof kept_functions / sizeof kept_functions[0]; index++) {
        lua_getfield(state, -2, kept_functions[index]);
        lua_setfield(state, -2, kept_functions[index]);
    }
    luaL_setfuncs(state, own_functions, 0);
    open_library(state, "string", luaopen_string);
    open_library(state, "table", luaopen_table);
    open_library(state, "math", luaopen_math);
    open_library(state, "utf8", luaopen_utf8);
    remove_member(state, "string", "dump");
    remove_member(state, "math", "random");
    remove_member(state, "math", "randomseed");
    settle_format(state);
    hide_string_metatable(state);
    lua_rawseti(state, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pop(state, 1);
}

static void push_json_number(lua_State *state, double number) {
    if (number >= -LARGEST_WHOLE_NUMBER && number <= LARGEST_WHOLE_NUMBER && floor(number) == number) {
        lua_pushinteger(state, (lua_Integer)number);
    } else {
        lua_pushnumber(state, number);
    }
}

/** Pushes the value; a `null` is nil, so a member holding one is missing. */
static void push_json(lua_State *state, const cJSON *value) {
    luaL_checkstack(state, 4, "the settings are nested too deep");
    if (cJSON_IsString(value)) {
        lua_pushstring(state, value->valuestring);
    } else if (cJSON_IsNumber(value)) {
        push_json_number(state, value->valuedouble);
    } else if (cJSON_IsBool(value)) {
        lua_pushboolean(state, cJSON_IsTrue(value));
    } else if (cJSON_IsObject(value) || cJSON_IsArray(value)) {
        lua_newtable(state);
        lua_Integer position = 1;
        for (const cJSON *member = value->child; member != NULL; member = member->next) {
            push_json(state, member);
            if (cJSON_IsArray(value)) {
                lua_rawseti(state, -2, position++);
            } else {
                lua_setfield(state, -2, member->string);
            }
        }
    } else {
        lua_pushnil(state);
    }
}

static void push_fact(lua_State *state, const decide_fact *fact) {
    if (fact->kind == DECIDE_FACT_TEXT) {
        lua_pushstring(state, fact->text);
    } else if (fact->kind == DECIDE_FACT_NUMBER) {
        lua_pushinteger(state, fact->number);
    } else if (fact->kind == DECIDE_FACT_FLAG) {
        lua_pushboolean(state, fact->flag);
    } else {
        lua_newtable(state);
        for (size_t index = 0; index < fact->list_count; index++) {
            lua_pushstring(state, fact->list[index]);
            lua_rawseti(state, -2, (lua_Integer)index + 1);
        }
    }
}

/** Gives the `repo` on top a metatable that fails the script at any of the unread facts, and that no script reaches. */
static void guard_unread_facts(lua_State *state, const decide_subject *subject) {
    lua_newtable(state);
    lua_newtable(state);
    for (size_t index = 0; index < subject->fact_count; index++) {
        if (subject->facts[index].kind == DECIDE_FACT_UNREAD) {
            lua_pushboolean(state, 1);
            lua_setfield(state, -2, subject->facts[index].name);
        }
    }
    lua_pushcclosure(state, read_missing_fact, 1);
    lua_setfield(state, -2, "__index");
    lua_pushboolean(state, 0);
    lua_setfield(state, -2, "__metatable");
    lua_setmetatable(state, -2);
}

static void push_repo(lua_State *state, const decide_subject *subject) {
    int has_unread = 0;
    lua_newtable(state);
    for (size_t index = 0; index < subject->fact_count; index++) {
        const decide_fact *fact = &subject->facts[index];
        if (fact->kind == DECIDE_FACT_UNREAD) {
            has_unread = 1;
        } else {
            push_fact(state, fact);
            lua_setfield(state, -2, fact->name);
        }
    }
    if (has_unread) {
        guard_unread_facts(state, subject);
    }
}

/** The whole of one subject's answer, run protected, since anything in Lua may raise an error for want of memory. */
static int ask(lua_State *state) {
    sandbox *box = sandbox_of(state);
    const decide_question *question = box->question;
    open_globals(state);
    const char *chunk_name = lua_pushfstring(state, "@%s", question->script_name);
    if (luaL_loadbufferx(state, (const char *)question->script, question->script_length, chunk_name, "t") != LUA_OK) {
        return lua_error(state);
    }
    lua_call(state, 0, 1);
    if (!lua_isfunction(state, -1)) {
        return luaL_error(state, "the script returns %s, where it must return a function", luaL_typename(state, -1));
    }
    box->is_asking = 1;
    push_repo(state, box->subject);
    push_json(state, box->settings);
    lua_call(state, 2, 1);
    return 1;
}

/** Leaves the error as a text that names the script and the line, where Lua or the script did not say it. */
static int explain(lua_State *state) {
    if (!lua_isstring(state, 1)) {
        lua_pushfstring(state, "the script raised an error that is a %s and no text", luaL_typename(state, 1));
        lua_replace(state, 1);
    }
    lua_settop(state, 1);
    lua_Debug place;
    if (!find_place(state, &place)) {
        return 1;
    }
    const char *message = lua_tostring(state, 1);
    size_t name_length = strlen(place.short_src);
    if (strncmp(message, place.short_src, name_length) != 0 || message[name_length] != ':') {
        lua_pushfstring(state, "%s:%d: %s", place.short_src, place.currentline, message);
    }
    return 1;
}

static void note(sandbox *box, const char *message) {
    snprintf(box->message, sizeof box->message, "%s", message);
}

static decide_failure judge_text(lua_State *state, sandbox *box) {
    size_t length = 0;
    const char *text = lua_tolstring(state, -1, &length);
    if (length > DECIDE_ANSWER_LIMIT) {
        snprintf(box->message, sizeof box->message, "it answered a text of %zu bytes, more than %u", length,
                 DECIDE_ANSWER_LIMIT);
        return DECIDE_ANSWER_INVALID;
    }
    if (strlen(text) != length) {
        note(box, "it answered a text holding a NUL");
        return DECIDE_ANSWER_INVALID;
    }
    box->answers_size += length;
    return DECIDE_ANSWERED;
}

static naula_status take_answer(lua_State *state, sandbox *box, decide_answer *answer, decide_failure *failure) {
    int type = lua_type(state, -1);
    if (type == LUA_TNIL) {
        answer->kind = DECIDE_NOTHING;
    } else if (type == LUA_TBOOLEAN) {
        answer->kind = lua_toboolean(state, -1) ? DECIDE_YES : DECIDE_NO;
    } else if (type == LUA_TSTRING) {
        *failure = judge_text(state, box);
        answer->text = *failure == DECIDE_ANSWERED ? naula_memory_duplicate_text(lua_tostring(state, -1)) : NULL;
        answer->kind = DECIDE_TEXT;
        return *failure == DECIDE_ANSWERED && answer->text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        snprintf(box->message, sizeof box->message,
                 "it answered a %s, where only a text, true, false or nothing is an answer", lua_typename(state, type));
        *failure = DECIDE_ANSWER_INVALID;
    }
    return NAULA_OK;
}

static decide_failure failure_of(lua_State *state, sandbox *box, int status) {
    if (box->touched_an_unread_fact) {
        return DECIDE_FACTS_UNREAD;
    }
    if (status == LUA_ERRMEM) {
        note(box, "it needs more than 64 MB of memory");
        return DECIDE_OUT_OF_MEMORY;
    }
    if (status != LUA_OK) {
        note(box, lua_type(state, -1) == LUA_TSTRING ? lua_tostring(state, -1) : "it failed without a text");
        return DECIDE_SCRIPT_FAILED;
    }
    return DECIDE_ANSWERED;
}

static naula_status answer_subject(sandbox *box, decide_answer *answer, decide_failure *failure) {
    box->is_asking = 0;
    box->memory_used = 0;
    lua_State *state = lua_newstate(allocate_within_limit, box);
    if (state == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *(sandbox **)lua_getextraspace(state) = box;
    lua_pushcfunction(state, explain);
    lua_pushcfunction(state, ask);
    *failure = failure_of(state, box, lua_pcall(state, 0, 1, 1));
    naula_status status = *failure == DECIDE_ANSWERED ? take_answer(state, box, answer, failure) : NAULA_OK;
    lua_close(state);
    return box->system_memory_ran_out ? NAULA_OUT_OF_MEMORY : status;
}

/** Turns the verdict into a failed one, which keeps no answer. */
static naula_status fail_verdict(decide_verdict *verdict, decide_failure failure, size_t subject, const char *message) {
    decide_answers_release(verdict->answers, verdict->answer_count);
    verdict->answers = NULL;
    verdict->answer_count = 0;
    verdict->failure = failure;
    verdict->subject = subject;
    verdict->message = naula_memory_duplicate_text(message);
    return verdict->message == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status answer_subjects(sandbox *box, decide_verdict *verdict) {
    const decide_question *question = box->question;
    if (question->subject_count == 0) {
        return NAULA_OK;
    }
    verdict->answers = naula_memory_allocate(question->subject_count * sizeof *verdict->answers);
    if (verdict->answers == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(verdict->answers, 0, question->subject_count * sizeof *verdict->answers);
    verdict->answer_count = question->subject_count;
    box->answers_size = DECIDE_ANSWERS_FRAME + question->subject_count * DECIDE_ANSWER_FRAME;
    for (size_t index = 0; index < question->subject_count; index++) {
        decide_failure failure = DECIDE_ANSWERED;
        box->subject = &question->subjects[index];
        naula_status status = answer_subject(box, &verdict->answers[index], &failure);
        if (status != NAULA_OK) {
            return status;
        }
        if (failure == DECIDE_ANSWERED && box->answers_size > DECIDE_ANSWERS_LIMIT) {
            note(box, "its answers are more than 16 MiB together");
            failure = DECIDE_ANSWER_INVALID;
        }
        if (failure != DECIDE_ANSWERED) {
            return fail_verdict(verdict, failure, box->is_asking ? index : DECIDE_NO_SUBJECT, box->message);
        }
    }
    return NAULA_OK;
}

static naula_status parse_settings(const char *text, cJSON **settings, const char **reason) {
    naula_status status = naula_json_parse((const uint8_t *)text, strlen(text), settings, reason);
    if (status == NAULA_OK && !cJSON_IsObject(*settings)) {
        *reason = "is no JSON object";
        return NAULA_MALFORMED;
    }
    return status;
}

naula_status decide_sandbox_run(const decide_question *question, decide_verdict *verdict) {
    memset(verdict, 0, sizeof *verdict);
    verdict->subject = DECIDE_NO_SUBJECT;
    cJSON *settings = NULL;
    const char *reason = NULL;
    sandbox box;
    memset(&box, 0, sizeof box);
    naula_status status = parse_settings(question->settings, &settings, &reason);
    if (status == NAULA_OK) {
        box.question = question;
        box.settings = settings;
        status = answer_subjects(&box, verdict);
    } else if (status == NAULA_MALFORMED) {
        snprintf(box.message, sizeof box.message, "its settings cannot be used: the text %s", reason);
        status = fail_verdict(verdict, DECIDE_SCRIPT_FAILED, DECIDE_NO_SUBJECT, box.message);
    }
    cJSON_Delete(settings);
    if (status != NAULA_OK) {
        decide_verdict_release(verdict);
    }
    return status;
}
