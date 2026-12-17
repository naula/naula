#include "decide/decide_sandbox.h"
#include "decide/decide_data.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "naula/memory.h"

#define MESSAGE_SIZE 1024
#define UNREAD_MESSAGE "the fact %s could not be read now"

/** A request over the limit that Lua has not repeated yet, as it does at once after it collected; `size` 0 for none. */
typedef struct refused_request {
    const void *block;
    size_t old_size;
    size_t size;
} refused_request;

typedef struct sandbox {
    const decide_question *question;
    const decide_data *settings;
    const decide_data *repo;
    int is_asking;
    size_t memory_used;
    refused_request refused;
    int ran_out_of_memory;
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

/**
 * Whether a script asked for more than it may hold, once a request to grow has been judged.
 *
 * @implNote Lua does not always raise a memory error for it: where it grows its stack on request it answers that it cannot,
 * and the caller raises an error like any other. So the request itself is remembered, and only Lua's own retry, the next
 * request to grow, can make good for it.
 */
static int has_run_out(const sandbox *box) {
    return box->ran_out_of_memory || box->refused.size != 0;
}

/** Judges a request to grow: 1 where there is room. */
static int take_room(sandbox *box, const void *block, size_t old_size, size_t held, size_t new_size) {
    refused_request before = box->refused;
    int is_retry = before.size == new_size && before.block == block && before.old_size == old_size;
    int has_room = new_size - held <= DECIDE_MEMORY_LIMIT - box->memory_used;
    memset(&box->refused, 0, sizeof box->refused);
    if (before.size != 0 && !(is_retry && has_room)) {
        box->ran_out_of_memory = 1;
    }
    if (!has_room) {
        box->refused.block = block;
        box->refused.old_size = old_size;
        box->refused.size = new_size;
    }
    return has_room;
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
    if (new_size > held && !take_room(box, block, old_size, held, new_size)) {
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

static int script_next(lua_State *state) {
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 2);
    if (decide_data_holds(state, 1)) {
        return decide_data_next(state);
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
    if (decide_data_holds(state, 1)) {
        lua_gettable(state, 1);
    } else {
        lua_rawget(state, 1);
    }
    return 1;
}

static int script_rawset(lua_State *state) {
    luaL_checktype(state, 1, LUA_TTABLE);
    luaL_checkany(state, 2);
    luaL_checkany(state, 3);
    lua_settop(state, 3);
    if (decide_data_holds(state, 1)) {
        return decide_data_refuse_write(state);
    }
    lua_rawset(state, 1);
    return 1;
}

static int script_rawlen(lua_State *state) {
    int type = lua_type(state, 1);
    luaL_argexpected(state, type == LUA_TTABLE || type == LUA_TSTRING, 1, "table or string");
    lua_pushinteger(state, decide_data_holds(state, 1) ? luaL_len(state, 1) : (lua_Integer)lua_rawlen(state, 1));
    return 1;
}

/**
 * What `pcall` and `xpcall` answer, the result of the call behind `true` at `first`. Running out of memory is no answer but
 * the end of the script, as running out of time is: caught, it would let a script measure what the state holds.
 */
static int answer_protected(lua_State *state, int status, int first) {
    if (status == LUA_ERRMEM) {
        return lua_error(state);
    }
    if (has_run_out(sandbox_of(state))) {
        return luaL_error(state, "not enough memory");
    }
    if (status != LUA_OK) {
        lua_pushboolean(state, 0);
        lua_insert(state, -2);
        return 2;
    }
    return lua_gettop(state) - first + 1;
}

static int script_pcall(lua_State *state) {
    luaL_checkany(state, 1);
    lua_pushboolean(state, 1);
    lua_insert(state, 1);
    return answer_protected(state, lua_pcall(state, lua_gettop(state) - 2, LUA_MULTRET, 0), 1);
}

static int script_xpcall(lua_State *state) {
    int arguments = lua_gettop(state) - 2;
    luaL_checktype(state, 2, LUA_TFUNCTION);
    lua_pushboolean(state, 1);
    lua_pushvalue(state, 1);
    lua_rotate(state, 3, 2);
    return answer_protected(state, lua_pcall(state, arguments, LUA_MULTRET, 2), 3);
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

/**
 * `string.format`, its upvalue Lua's own, with `%p` written as `%s`.
 *
 * @implNote Lua's own runs as this very call and not as one below it, so its errors name `format` and the script's line.
 */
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
    return lua_tocfunction(state, lua_upvalueindex(1))(state);
}

/** What a script finds of the base library, by name, so that nothing a later Lua adds comes with it. */
static const char *const kept_functions[] = {"assert", "error",    "getmetatable", "ipairs",  "rawequal",
                                             "select", "tonumber", "type",         "_VERSION"};

static const luaL_Reg own_functions[] = {{"next", script_next},     {"pairs", script_pairs},
                                         {"pcall", script_pcall},   {"rawget", script_rawget},
                                         {"rawlen", script_rawlen}, {"rawset", script_rawset},
                                         {"tostring", script_tostring}, {"xpcall", script_xpcall},
                                         {NULL, NULL}};

/** Enters the table on top as a loaded library, where Lua looks for a function's name when an error is about it. */
static void name_library(lua_State *state, const char *name) {
    luaL_getsubtable(state, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_pushvalue(state, -2);
    lua_setfield(state, -2, name);
    lua_pop(state, 1);
}

static void open_library(lua_State *state, const char *name, lua_CFunction open) {
    lua_pushcfunction(state, open);
    lua_call(state, 0, 1);
    name_library(state, name);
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
    name_library(state, LUA_GNAME);
    lua_rawseti(state, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pop(state, 1);
}

/** The script's bytes, given to Lua a line at a time, so the line it read last is known when it gives up. */
typedef struct script_lines {
    const char *at;
    size_t left;
    int line;
} script_lines;

static const char *next_line(lua_State *state, void *context, size_t *length) {
    (void)state;
    script_lines *lines = context;
    if (lines->left == 0) {
        *length = 0;
        return NULL;
    }
    const char *start = lines->at;
    const char *end = memchr(start, '\n', lines->left);
    *length = end == NULL ? lines->left : (size_t)(end - start) + 1;
    lines->at += *length;
    lines->left -= *length;
    lines->line++;
    return start;
}

static int names_place(const char *message, const char *script) {
    size_t length = strlen(script);
    return strncmp(message, script, length) == 0 && message[length] == ':';
}

/** Leaves the script's chunk, or raises why it is none, with the line where Lua does not say it. */
static void load_script(lua_State *state, const decide_question *question) {
    script_lines lines = {(const char *)question->script, question->script_length, 0};
    const char *chunk_name = lua_pushfstring(state, "@%s", question->script_name);
    int status = lua_load(state, next_line, &lines, chunk_name, "t");
    if (status == LUA_OK) {
        return;
    }
    lua_Debug place;
    if (status != LUA_ERRMEM && luaL_loadbuffer(state, "", 0, chunk_name) == LUA_OK &&
        lua_getinfo(state, ">S", &place) && !names_place(lua_tostring(state, -1), place.short_src)) {
        lua_pushfstring(state, "%s:%d: %s", place.short_src, lines.line, lua_tostring(state, -1));
    }
    lua_error(state);
}

/** The whole of one subject's answer, run protected, since anything in Lua may raise an error for want of memory. */
static int ask(lua_State *state) {
    sandbox *box = sandbox_of(state);
    open_globals(state);
    load_script(state, box->question);
    lua_call(state, 0, 1);
    if (!lua_isfunction(state, -1)) {
        return luaL_error(state, "the script returns %s, where it must return a function", luaL_typename(state, -1));
    }
    box->is_asking = 1;
    decide_data_open(state);
    decide_data_push(state, box->repo);
    decide_data_push(state, box->settings);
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
    if (!names_place(message, place.short_src)) {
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
    if (status == LUA_ERRMEM || has_run_out(box)) {
        note(box, "it needs more than 64 MB of memory");
        return DECIDE_OUT_OF_MEMORY;
    }
    if (status != LUA_OK) {
        note(box, lua_type(state, -1) == LUA_TSTRING ? lua_tostring(state, -1) : "it failed without a text");
        return DECIDE_SCRIPT_FAILED;
    }
    return DECIDE_ANSWERED;
}

static naula_status ask_in_fresh_state(sandbox *box, decide_answer *answer, decide_failure *failure) {
    box->is_asking = 0;
    box->memory_used = 0;
    box->ran_out_of_memory = 0;
    memset(&box->refused, 0, sizeof box->refused);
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

static naula_status answer_subject(sandbox *box, const decide_subject *subject, decide_answer *answer,
                                   decide_failure *failure) {
    decide_data *repo = NULL;
    naula_status status = decide_data_from_facts(subject, refuse_unread, &repo);
    if (status == NAULA_OK) {
        box->repo = repo;
        status = ask_in_fresh_state(box, answer, failure);
    }
    decide_data_release(repo);
    return status;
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
        naula_status status = answer_subject(box, &question->subjects[index], &verdict->answers[index], &failure);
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

naula_status decide_sandbox_run(const decide_question *question, decide_verdict *verdict) {
    memset(verdict, 0, sizeof *verdict);
    verdict->subject = DECIDE_NO_SUBJECT;
    decide_data *settings = NULL;
    const char *reason = NULL;
    sandbox box;
    memset(&box, 0, sizeof box);
    naula_status status = decide_data_from_json(question->settings, &settings, &reason);
    if (status == NAULA_OK) {
        box.question = question;
        box.settings = settings;
        status = answer_subjects(&box, verdict);
    } else if (status == NAULA_MALFORMED) {
        snprintf(box.message, sizeof box.message, "its settings cannot be used: the text %s", reason);
        status = fail_verdict(verdict, DECIDE_SCRIPT_FAILED, DECIDE_NO_SUBJECT, box.message);
    }
    decide_data_release(settings);
    if (status != NAULA_OK) {
        decide_verdict_release(verdict);
    }
    return status;
}
