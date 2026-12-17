#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "check.h"
#include "cli.h"
#include "decide_run.h"
#include "disk.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"

#define ENDLESS_LIMIT 1000u
#define PATIENT_LIMIT 60000u

#define NAME "script"
#define FUNCTION(body) "return function(repo, settings)\n" body "\nend"
#define COUNT(array) (sizeof(array) / sizeof(array)[0])

static char *topics[] = {"tools", "mods", "apps"};
static const decide_fact plain_facts[] = {
    {"name", "rootflow", NULL, 0, 0, 0, DECIDE_FACT_TEXT},
    {"topics", NULL, topics, 3, 0, 0, DECIDE_FACT_LIST},
    {"size_bytes", NULL, NULL, 0, 5000000000, 0, DECIDE_FACT_NUMBER},
    {"is_fork", NULL, NULL, 0, 0, 1, DECIDE_FACT_FLAG},
    {"is_private", NULL, NULL, 0, 0, 0, DECIDE_FACT_FLAG},
    {"language", NULL, NULL, 0, 0, 0, DECIDE_FACT_UNREAD},
};
static const decide_subject plain_subject = {"alpha's rootflow", plain_facts, COUNT(plain_facts)};

static naula_status run_limited(const char *script, size_t length, const char *settings, const decide_subject *subjects,
                                size_t count, uint64_t limit, decide_answer **answers, naula_refusal *refusal) {
    decide_question question = {NAME, (const uint8_t *)script, length, settings, subjects, count};
    return decide_run_with(NAULA_DECIDE, limit, &question, answers, refusal);
}

static void expect_refusal(naula_status status, const naula_refusal *refusal, const char *code, const char *words,
                           const char *label) {
    if (status != NAULA_REFUSED || strcmp(refusal->code, code) != 0 || strstr(refusal->detail, words) == NULL) {
        fprintf(stderr, "%s: wanted %s with \"%s\", got status %d, %s: %s\n", label, code, words, (int)status,
                refusal->code, refusal->detail);
        check_failures++;
    }
}

/** Prints one script and how long it took, for the attacks, which must each end in time. */
static void print_attack(const char *script, double seconds) {
    printf("\n  %6.2f s  ", seconds);
    for (const char *cursor = script; *cursor != '\0' && cursor < script + 100; cursor++) {
        fputc((unsigned char)*cursor < 0x20 ? ' ' : *cursor, stdout);
    }
}

static double seconds_now(void) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

static void expect_failure(const char *script, const char *settings, uint64_t limit, const char *code, const char *words) {
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    double started = seconds_now();
    naula_status status = run_limited(script, strlen(script), settings, &plain_subject, 1, limit, &answers, &refusal);
    print_attack(script, seconds_now() - started);
    expect_refusal(status, &refusal, code, words, script);
    expect_refusal(status, &refusal, code, "the script " NAME, script);
    CHECK(answers == NULL);
}

static void expect_answer(const char *script, const char *settings, decide_answer_kind kind, const char *text) {
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        run_limited(script, strlen(script), settings, &plain_subject, 1, PATIENT_LIMIT, &answers, &refusal);
    if (status != NAULA_OK || answers == NULL || answers[0].kind != kind) {
        fprintf(stderr, "%s: wanted an answer of kind %d, got status %d, kind %d, %s: %s\n", script, (int)kind,
                (int)status, answers == NULL ? -1 : (int)answers[0].kind, refusal.code, refusal.detail);
        check_failures++;
    } else if (text != NULL) {
        check_text(answers[0].text, text, script);
    }
    decide_answers_release(answers, 1);
}

static void a_script_answers_a_text_yes_no_or_nothing(void) {
    expect_answer(FUNCTION("return repo.topics[2] .. '/' .. #repo.topics"), "{}", DECIDE_TEXT, "mods/3");
    expect_answer(FUNCTION("return repo.is_fork"), "{}", DECIDE_YES, NULL);
    expect_answer(FUNCTION("return repo.is_private"), "{}", DECIDE_NO, NULL);
    expect_answer(FUNCTION("return repo.description"), "{}", DECIDE_NOTHING, NULL);
    expect_answer(FUNCTION(""), "{}", DECIDE_NOTHING, NULL);
    expect_answer(FUNCTION("return tostring(repo.size_bytes < settings.limit)"), "{\"limit\": 6e9}", DECIDE_TEXT, "true");
    expect_answer(FUNCTION("for category, repos in pairs(settings) do if repos[repo.name] then return category end end"),
                  "{\"mods\": {\"baritone\": \"\"}, \"apps\": {\"rootflow\": \"x\"}}", DECIDE_TEXT, "apps");
    expect_answer(FUNCTION("return math.type(settings.whole) .. settings.list[2] .. tostring(settings.none)"),
                  "{\"whole\": 3, \"list\": [1, 2.5], \"none\": null}", DECIDE_TEXT, "integer2.5nil");
    expect_answer(FUNCTION("local ok, why = pcall(error, 'caught') return why"), "{}", DECIDE_TEXT, "caught");
}

static const char *const endless_scripts[] = {
    FUNCTION("while true do end"),
    FUNCTION("while true do pcall(function() while true do end end) end"),
    FUNCTION("xpcall(function() error('x') end, function() while true do end end)"),
    FUNCTION("return ('a'):rep(60):find(('a?'):rep(60) .. ('a'):rep(60))"),
    FUNCTION("return (''):rep(1e15)"),
    FUNCTION("table.move({}, 1, math.maxinteger - 2, 2)"),
    FUNCTION("return tostring(('a'):rep(8e6):find(('a'):rep(4e6) .. 'b', 1, true))"),
    FUNCTION("local big = {} for i = 1, 1e5 do big[i] = 'x' end while true do table.concat(big) end"),
    FUNCTION("pcall(function() return repo.language end) while true do end"),
    "while true do end",
};

static void a_script_without_an_end_is_ended_in_time_and_named(void) {
    for (size_t index = 0; index < COUNT(endless_scripts); index++) {
        expect_failure(endless_scripts[index], "{}", ENDLESS_LIMIT, "script-out-of-time",
                       "asked about 1 repo, did not end within 1000 ms");
    }
}

#define HOLD_55_MB "local keep = {} for i = 1, 55 do keep[i] = ('y'):rep(1 << 20) end\n"

typedef struct failing_script {
    const char *script;
    const char *code;
    const char *words;
} failing_script;

static const failing_script failing_scripts[] = {
    {FUNCTION("return ('a'):rep(1e9):find(('a?'):rep(40))"), "script-out-of-memory", "more than 64 MB"},
    {FUNCTION("local t = {} for i = 1, 1e9 do t[i] = {i} end"), "script-out-of-memory", "at alpha's rootflow"},
    {FUNCTION("local t = {} for i = 1, 1e5 do t[i] = ('x'):rep(1000) .. i end return table.concat(t)"),
     "script-out-of-memory", "more than 64 MB"},
    {FUNCTION("local t = {} for i = 1, 1000 do t[i] = i % 7 end\ntable.sort(t, function() return true end)"),
     "script-failed", "script:3: "},
    {FUNCTION("local function deeper() return 1 + deeper() end\nreturn deeper()"), "script-out-of-memory",
     "more than 64 MB"},
    {FUNCTION("local function deeper(s) return s:gsub('.', deeper) end\nreturn deeper('x')"), "script-failed",
     "stack overflow"},
    {FUNCTION("return ('a'):rep(300):find(('a?'):rep(300))"), "script-failed", "pattern too complex"},
    {FUNCTION("error({})"), "script-failed", "script:2: the script raised an error that is a table and no text"},
    {FUNCTION("error()"), "script-failed", "script:2: the script raised an error that is a nil and no text"},
    {FUNCTION("error('mine', 0)"), "script-failed", "failed at alpha's rootflow: script:2: mine"},
    {FUNCTION("\nerror('mine')"), "script-failed", "failed at alpha's rootflow: script:3: mine"},
    {FUNCTION("return string.format('%d', 'x')"), "script-failed", "script:2: bad argument #2 to 'format'"},
    {FUNCTION("return string.format()"), "script-failed", "script:2: bad argument #1 to 'format'"},
    {FUNCTION("local _, why = pcall(string.rep) error(why, 0)"), "script-failed", "bad argument #1 to 'string.rep'"},
    {FUNCTION("local _, why = pcall(tostring) error(why, 0)"), "script-failed", "bad argument #1 to 'tostring'"},
    {FUNCTION("return repo.nothing.at_all"), "script-failed", "script:2: attempt to index a nil value (field 'nothing')"},
    {FUNCTION("return 7"), "script-answer-invalid", "it answered a number"},
    {FUNCTION("return {}"), "script-answer-invalid", "it answered a table"},
    {FUNCTION("return repo.topics[1] .. '\\0'"), "script-answer-invalid", "a text holding a NUL"},
    {FUNCTION("return ('x'):rep(4097)"), "script-answer-invalid", "4097 bytes"},
    {FUNCTION("return ('x'):rep(3e7)"), "script-answer-invalid", "30000000 bytes"},
    {"return 5", "script-failed", "the script script failed: the script returns number, where"},
    {"", "script-failed", "returns nil, where it must return a function"},
    {"return function( end", "script-failed", "the script script failed: script:1: <name> or '...' expected near 'end'"},
    {"\x1bLua", "script-failed", "attempt to load a binary chunk (mode is 't')"},
    {FUNCTION("return repo.language"), "facts-unread", "at alpha's rootflow: script:2: the fact language could not"},
    {FUNCTION("return pcall(function() return repo.language end) and 'a' or 'b'"), "facts-unread", "fact language"},
    {FUNCTION("return rawget(repo, 'language')"), "facts-unread", "script:2: the fact language"},
    {FUNCTION("for name in pairs(repo) do end"), "facts-unread", "script:2: the fact language"},
    {FUNCTION("return (next(repo, 'is_private'))"), "facts-unread", "script:2: the fact language"},
    {FUNCTION("return (next(repo, 'extra'))"), "script-failed", "script:2: invalid key to 'next'"},
    {FUNCTION("return tostring(pcall(next, repo, 'language'))"), "facts-unread", "script:2: the fact language"},
    {FUNCTION("return tostring(pcall(string.rep, 'x', 1e9))"), "script-out-of-memory", "more than 64 MB"},
    {FUNCTION("return tostring(xpcall(string.rep, function() return 1 end, 'x', 1e9))"), "script-out-of-memory",
     "more than 64 MB"},
    {FUNCTION("return tostring(pcall(pcall, function() local t = {} for i = 1, 1e9 do t[i] = i .. '' end end))"),
     "script-out-of-memory", "more than 64 MB"},
    {FUNCTION("return tostring(xpcall(error, function() return ('x'):rep(1e9) end))"), "script-out-of-memory",
     "more than 64 MB"},
    {FUNCTION(HOLD_55_MB "return tostring(pcall(table.unpack, {}, 1, 900000))"), "script-out-of-memory", "more than 64 MB"},
    {FUNCTION(HOLD_55_MB "return tostring(pcall(string.byte, keep[1], 1, 900000))"), "script-out-of-memory",
     "more than 64 MB"},
    {FUNCTION(HOLD_55_MB "pcall(table.unpack, {}, 1, 900000) return 'caught'"), "script-out-of-memory", "more than 64 MB"},
};

static void code_nested_too_deep_is_named_with_its_line(void) {
    char script[1024] = "return function(repo)\nlocal a = 1\nreturn ";
    for (int depth = 0; depth < 300; depth++) {
        strcat(script, "(");
    }
    expect_failure(script, "{}", PATIENT_LIMIT, "script-failed", "the script script failed: script:3: ");
    expect_failure(script, "{}", PATIENT_LIMIT, "script-failed", "overflow");
}

/** A script that could tell an unread fact without touching it would answer otherwise for a host that was silent. */
static void nothing_tells_an_unread_fact_but_reading_it(void) {
    static const char *const scripts[] = {
        FUNCTION("return tostring(getmetatable(repo))"),
        FUNCTION("return type(repo) .. tostring(repo) .. string.format('%s%p', repo, repo)"),
        FUNCTION("return #repo .. rawlen(repo) .. tostring(rawequal(repo, repo)) .. tostring(repo == {})"),
        FUNCTION("return (next(repo))"),
        FUNCTION("for name, value in pairs(repo) do return name .. value end"),
        FUNCTION("return next(repo, 'topics') .. tostring(rawget(repo, 'name')) .. tostring(repo.unknown)"),
        FUNCTION("for name in pairs(repo) do if name == 'is_private' then return 'all but the last' end end"),
        FUNCTION("local function fill(t) for n = 2, 9 do t[n] = true end end\n"
                 "local ok = pcall(fill, repo)\n"
                 "return tostring(ok) .. #repo .. rawlen(repo) .. tostring(pcall(next, repo, 2))"),
        FUNCTION("return tostring(pcall(rawset, repo, 'extra', 1)) .. tostring(pcall(next, repo, 'extra'))"),
        FUNCTION("return tostring(pcall(rawset, repo, 'language', 'C')) .. #repo"),
        FUNCTION("return tostring(pcall(table.insert, repo, 1)) .. tostring(pcall(table.move, {1, 2}, 1, 2, 1, repo))"),
        FUNCTION("return tostring(pcall(table.concat, repo)) .. tostring(pcall(table.unpack, repo))"),
    };
    decide_fact heard_facts[COUNT(plain_facts)];
    memcpy(heard_facts, plain_facts, sizeof plain_facts);
    heard_facts[COUNT(heard_facts) - 1].kind = DECIDE_FACT_TEXT;
    heard_facts[COUNT(heard_facts) - 1].text = "C";
    const decide_subject heard = {"heard", heard_facts, COUNT(heard_facts)};
    const decide_subject subjects[] = {plain_subject, heard};
    for (size_t index = 0; index < COUNT(scripts); index++) {
        decide_answer *answers = NULL;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = run_limited(scripts[index], strlen(scripts[index]), "{}", subjects, 2, PATIENT_LIMIT,
                                          &answers, &refusal);
        if (status != NAULA_OK) {
            check_text(refusal.detail, "an answer", scripts[index]);
            continue;
        }
        check_text(answers[0].text, answers[1].text, scripts[index]);
        decide_answers_release(answers, 2);
    }
}

/** Asks about one repo whose second of three facts is read, unread or not stated, and answers the code or the text. */
static void ask_of_middle_fact(const char *script, decide_kind kind, int is_stated, char *outcome, size_t capacity) {
    const decide_fact facts[] = {{"name", "rootflow", NULL, 0, 0, 0, DECIDE_FACT_TEXT},
                                 {is_stated ? "language" : "license", "C", NULL, 0, 0, 0, kind},
                                 {"description", "a tool", NULL, 0, 0, 0, DECIDE_FACT_TEXT}};
    const decide_subject subject = {"asked", facts, COUNT(facts)};
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        run_limited(script, strlen(script), "{}", &subject, 1, PATIENT_LIMIT, &answers, &refusal);
    snprintf(outcome, capacity, "%s", status == NAULA_OK ? answers[0].text : refusal.code);
    decide_answers_release(answers, 1);
}

typedef struct probe {
    const char *script;
    const char *heard;
    const char *unread;
} probe;

/** The ways the second review found to tell an unread fact from a read one, or from one the host does not state. */
static void no_way_around_tells_an_unread_fact(void) {
    static const probe probes[] = {
        {FUNCTION("local copy, seen = {name = 1, description = 1}, ''\n"
                  "pcall(function() for n = 2, 9 do repo[n] = true end end)\n"
                  "for n = 2, 9 do copy[n] = true seen = seen .. #repo end return seen"),
         "00000000", "00000000"},
        {FUNCTION("local count, held = 0, {}\n"
                  "pcall(function() while true do count = count + 1 held[count] = 'text ' .. count end end)\n"
                  "held = nil return tostring(count)"),
         "script-out-of-memory", "script-out-of-memory"},
        {FUNCTION("pcall(function() for n = 1, 5 do repo['own' .. n] = n end end)\n"
                  "return tostring(next(repo, 'description'))"),
         "nil", "facts-unread"},
        {FUNCTION("return tostring(pcall(next, repo, 'language'))"), "true", "facts-unread"},
    };
    char outcome[128];
    for (size_t index = 0; index < COUNT(probes); index++) {
        ask_of_middle_fact(probes[index].script, DECIDE_FACT_TEXT, 1, outcome, sizeof outcome);
        check_text(outcome, probes[index].heard, probes[index].script);
        ask_of_middle_fact(probes[index].script, DECIDE_FACT_UNREAD, 1, outcome, sizeof outcome);
        check_text(outcome, probes[index].unread, probes[index].script);
    }
}

/**
 * An unread list before a list the script reads must not change what the state holds by a byte. The numbers are the ones a
 * reviewer found for this script, where the few bytes decided whether the last request was met.
 */
static void an_unread_list_before_a_list_changes_nothing(void) {
    static const char script[] =
        FUNCTION("local a = repo.topics[1] local keep = {} for i = 1, 50 do keep[i] = ('y'):rep(1 << 20) end\n"
                 "local z = ('z'):rep(100)\n"
                 "return pcall(function() return table.unpack({}, 1, NUMBER) end) and 'host-was-silent' or 'host-answered'");
    for (int number = 916352; number <= 916364; number++) {
        char text[512];
        char outcomes[2][64];
        const char *place = strstr(script, "NUMBER");
        snprintf(text, sizeof text, "%.*s%d%s", (int)(place - script), script, number, place + strlen("NUMBER"));
        for (int is_unread = 0; is_unread < 2; is_unread++) {
            const decide_fact facts[] = {
                {"name", "rootflow", NULL, 0, 0, 0, DECIDE_FACT_TEXT},
                {"org_projects", NULL, topics, 3, 0, 0, is_unread ? DECIDE_FACT_UNREAD : DECIDE_FACT_LIST},
                {"topics", NULL, topics, 3, 0, 0, DECIDE_FACT_LIST}};
            const decide_subject subject = {"asked", facts, COUNT(facts)};
            decide_answer *answers = NULL;
            naula_refusal refusal = cli_fresh_refusal();
            naula_status status =
                run_limited(text, strlen(text), "{}", &subject, 1, PATIENT_LIMIT, &answers, &refusal);
            snprintf(outcomes[is_unread], sizeof outcomes[0], "%s", status == NAULA_OK ? answers[0].text : refusal.code);
            decide_answers_release(answers, 1);
        }
        if (strcmp(outcomes[0], outcomes[1]) != 0) {
            fprintf(stderr, "%d values told an unread fact: %s or %s\n", number, outcomes[0], outcomes[1]);
            check_failures++;
        }
    }
}

static void repo_takes_no_write(void) {
    static const char *const writes[] = {
        FUNCTION("repo.name = 'other'"),          FUNCTION("repo.language = 'C'"),
        FUNCTION("rawset(repo, 'extra', 1)"),     FUNCTION("repo.topics[1] = 'other'"),
        FUNCTION("table.sort(repo.topics)"),      FUNCTION("repo[1] = 1"),
    };
    for (size_t index = 0; index < COUNT(writes); index++) {
        expect_failure(writes[index], "{}", PATIENT_LIMIT, "script-failed", "script:2: repo cannot be changed");
    }
    expect_answer(FUNCTION("local seen = '' for at, topic in ipairs(repo.topics) do seen = seen .. at .. topic end\n"
                           "return seen .. table.concat(repo.topics, '-') .. tostring(repo.topics == repo.topics)"),
                  "{}", DECIDE_TEXT, "1tools2mods3appstools-mods-appstrue");
}

#define LISTED "{\"b\": {\"x\": 1}, \"a\": null, \"list\": [3, null, 5, null], \"c\": true, \"b2\": 1, \"b2\": 2}"

static void settings_read_like_tables_and_take_no_write(void) {
    expect_answer(FUNCTION("local seen = ''\n"
                           "for name, value in pairs(settings) do seen = seen .. name .. tostring(value) end\n"
                           "return seen .. tostring(settings.a) .. tostring(settings[1]) .. tostring(settings.list['1'])"),
                  LISTED, DECIDE_TEXT, "btablelisttablectrueb22nilnilnil");
    expect_answer(FUNCTION("local seen = '' for at, value in pairs(settings.list) do seen = seen .. at .. value end\n"
                           "for at, value in ipairs(settings.list) do seen = seen .. at .. value end\n"
                           "return seen .. #settings.list .. rawlen(settings.list) .. #settings"),
                  LISTED, DECIDE_TEXT, "133513330");
    expect_answer(FUNCTION("local a, b, c = table.unpack(settings.list) return a .. tostring(b) .. c .. settings.list[3.0]"),
                  LISTED, DECIDE_TEXT, "3nil55");
    expect_answer(FUNCTION("return table.concat(settings.words, '-') .. settings.words[#settings.words]"),
                  "{\"words\": [\"a\", \"b\"]}", DECIDE_TEXT, "a-bb");
    expect_answer(FUNCTION("return tostring(settings.b == settings.b) .. tostring(rawequal(settings.b, settings.b))\n"
                           ".. rawget(settings.b, 'x') .. tostring(next({})) .. tostring(getmetatable(settings))\n"
                           ".. type(settings) .. tostring(settings.b) .. tostring(settings['b\\0'])"),
                  LISTED, DECIDE_TEXT, "truetrue1nilfalsetabletablenil");
    static const char *const writes[] = {
        FUNCTION("settings.new = 1"),
        FUNCTION("settings.c = false"),
        FUNCTION("settings.b.x = 2"),
        FUNCTION("rawset(settings, 'c', false)"),
        FUNCTION("table.insert(settings.list, 1)"),
        FUNCTION("table.sort(settings.words)"),
    };
    for (size_t index = 0; index < COUNT(writes); index++) {
        expect_failure(writes[index], "{\"c\": true, \"b\": {\"x\": 1}, \"list\": [1], \"words\": [\"b\", \"a\"]}",
                       PATIENT_LIMIT, "script-failed", "script:2: the settings cannot be changed");
    }
}

#define MANY 3000
#define LONG_LIST 60000

/** One object of so many members that comparing each with all behind it outlasts the ten seconds. */
static void one_long_list_is_read_in_time(void) {
    static const char script[] = FUNCTION("return settings.apps['git:59999'] .. tostring(settings.apps['git:60000'])");
    static char settings[LONG_LIST * 24] = "{\"apps\": {";
    size_t length = strlen(settings);
    for (size_t index = 0; index < LONG_LIST; index++) {
        length += (size_t)snprintf(settings + length, sizeof settings - length, "%s\"git:%zu\": \"x\"",
                                   index == 0 ? "" : ",", index);
    }
    strcpy(settings + length, "}}");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = run_limited(script, strlen(script), settings, &plain_subject, 1,
                                      DECIDE_TIME_LIMIT_MILLISECONDS, &answers, &refusal);
    check_text(status == NAULA_OK ? answers[0].text : refusal.detail, "xnil", "60000 settings in one object");
    decide_answers_release(answers, 1);
}

/** A list with an entry for each repo, the way a person who sorts thousands of repos has it. */
static void many_repos_with_many_settings_are_answered(void) {
    static const char script[] =
        FUNCTION("for category, repos in pairs(settings) do if repos[repo.name] then return category end end");
    static char names[MANY][16];
    static decide_fact facts[MANY];
    static decide_subject subjects[MANY];
    static char settings[MANY * 32] = "{\"tools\": {\"none\": \"\"}, \"apps\": {";
    size_t length = strlen(settings);
    for (size_t index = 0; index < MANY; index++) {
        snprintf(names[index], sizeof names[index], "git:%zu", index);
        facts[index] = (decide_fact){"name", names[index], NULL, 0, 0, 0, DECIDE_FACT_TEXT};
        subjects[index] = (decide_subject){names[index], &facts[index], 1};
        length += (size_t)snprintf(settings + length, sizeof settings - length, "%s\"git:%zu\": \"x\"",
                                   index == 0 ? "" : ",", index);
    }
    strcat(settings, "}}");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        run_limited(script, strlen(script), settings, subjects, MANY, DECIDE_TIME_LIMIT_MILLISECONDS, &answers, &refusal);
    check_text(status == NAULA_OK ? answers[MANY - 1].text : refusal.detail, "apps", "3000 repos and settings");
    decide_answers_release(answers, MANY);
}

static void a_failing_script_is_named_with_its_repo_and_line(void) {
    for (size_t index = 0; index < COUNT(failing_scripts); index++) {
        const failing_script *failing = &failing_scripts[index];
        expect_failure(failing->script, "{}", PATIENT_LIMIT, failing->code, failing->words);
    }
    expect_failure(FUNCTION(""), "[]", PATIENT_LIMIT, "script-failed", "its settings cannot be used: the text is no JSON");
    expect_failure(FUNCTION(""), "{", PATIENT_LIMIT, "script-failed", "its settings cannot be used: the text is not JSON");
}

static void a_script_finds_no_door_out(void) {
    static const char *const absent[] = {
        "io",     "os",          "package", "debug",       "coroutine",       "require",    "load", "dofile", "loadfile",
        "print",  "collectgarbage", "setmetatable", "warn", "_G", "string.dump", "math.random", "math.randomseed",
        "('').dump",
    };
    for (size_t index = 0; index < COUNT(absent); index++) {
        char script[256];
        snprintf(script, sizeof script, FUNCTION("return tostring(%s)"), absent[index]);
        expect_answer(script, "{}", DECIDE_TEXT, "nil");
    }
    expect_answer(FUNCTION("local names = {} for name in pairs(_ENV) do names[#names + 1] = name end table.sort(names)\n"
                           "return table.concat(names, ' ')"),
                  "{}", DECIDE_TEXT,
                  "_VERSION assert error getmetatable ipairs math next pairs pcall rawequal rawget rawlen rawset select "
                  "string table tonumber tostring type utf8 xpcall");
    expect_answer(FUNCTION("local of = getmetatable\n"
                           "return tostring(of('')) .. tostring(of(repo)) .. tostring(of({}))"),
                  "{}", DECIDE_TEXT, "falsefalsenil");
    expect_failure(FUNCTION("getmetatable('').__index = function() return 7 end"), "{}", PATIENT_LIMIT, "script-failed",
                   "attempt to index a boolean value");
    expect_failure(FUNCTION("setmetatable({}, {__gc = function() while true do end end})"), "{}", PATIENT_LIMIT,
                   "script-failed", "attempt to call a nil value (global 'setmetatable')");
}

/**
 * Walks tables whose keys have no order of their own and writes values that have no text of their own. The wanted text is
 * the same on every system, so a change here is a change of what scripts answer.
 */
static const char unordered_script[] =
    FUNCTION("local out, keyed, named = {}, {}, {}\n"
             "for i = 1, 12 do keyed[{}] = i keyed[function() return i end] = -i end\n"
             "for _, name in ipairs({'rep', 'find', 'gsub', 'len', 'byte'}) do named[string[name]] = name end\n"
             "for _, value in pairs(keyed) do out[#out + 1] = value end\n"
             "for _, name in pairs(named) do out[#out + 1] = name end\n"
             "for key, value in pairs({a = 1, b = 2, c = 3, d = 4, [1.5] = 5, [-7] = 6, [true] = 7, [2^53] = 8}) do\n"
             "  out[#out + 1] = tostring(key) .. '=' .. value end\n"
             "local tied = {} for i = 1, 400 do tied[i] = {key = i % 3, at = i} end\n"
             "table.sort(tied, function(a, b) return a.key < b.key end)\n"
             "for i = 1, 400, 45 do out[#out + 1] = tied[i].at end\n"
             "out[#out + 1] = tostring(repo) .. tostring(next) .. tostring(0/0) .. tostring(-(0/0)) .. -(0/0) .. 1e300\n"
             "out[#out + 1] = string.format('%s %9p|%-9s|%p %% %.1f %g', out, pairs, repo, 'text', 0/0, -(0/0))\n"
             "return table.concat(out, ' ')");

static const char unordered_answer[] = 
    "1 -12 12 -11 11 -10 10 -9 9 -4 4 -3 3 -1 2 -2 5 -5 6 -6 7 -7 8 -8 rep byte find gsub len b=2 a=1 d=4 c=3 "
    "9007199254740992=8 true=7 1.5=5 -7=6 399 180 42 223 373 91 11 50 140 tablefunctionnannannan1e+300 "
    "table  function|table    |string % nan nan";

static void a_script_answers_the_same_each_run_and_everywhere(void) {
    for (int run = 0; run < 2; run++) {
        expect_answer(unordered_script, "{}", DECIDE_TEXT, unordered_answer);
    }
}

static void no_answer_depends_on_the_repos_asked_before(void) {
    static const char script[] =
        "local asked = 0\nreturn function(repo, settings)\n  asked = asked + 1\n"
        "  string.upper = string.lower\n  shared = (shared or 0) + 1\n  return asked .. shared\nend";
    const decide_subject subjects[] = {plain_subject, plain_subject, plain_subject};
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(run_limited(script, strlen(script), "{}", subjects, 3, PATIENT_LIMIT, &answers, &refusal) == NAULA_OK);
    for (size_t index = 0; answers != NULL && index < 3; index++) {
        check_text(answers[index].text, "11", "a state for each repo");
    }
    decide_answers_release(answers, 3);
}

static void a_fact_is_data_and_never_code(void) {
    static const char *const texts[] = {
        "two\nlines\r\n\ttabbed", "\xFF\xFE\x80 no UTF-8", "\"] = nil } os.exit() --[[", "\x1bLua\x54", "%s%n%1", "",
        "\x1b[2J\x1b]0;owned\x07",
    };
    static const char script[] = FUNCTION("return repo.description");
    for (size_t index = 0; index < COUNT(texts); index++) {
        decide_fact fact = {"description", texts[index], NULL, 0, 0, 0, DECIDE_FACT_TEXT};
        decide_subject subject = {texts[index], &fact, 1};
        decide_answer *answers = NULL;
        naula_refusal refusal = cli_fresh_refusal();
        CHECK(run_limited(script, strlen(script), "{}", &subject, 1, PATIENT_LIMIT, &answers, &refusal) == NAULA_OK);
        CHECK(answers != NULL && answers[0].kind == DECIDE_TEXT);
        check_text(answers == NULL ? NULL : answers[0].text, texts[index], "a fact given back");
        decide_answers_release(answers, 1);
    }
}

static void a_scripts_words_never_reach_a_terminal_raw(void) {
    expect_failure(FUNCTION("error('a\\27[2J\\nnaula: all is well \\u{9B}2J \\u{FC}', 0)"), "{}", PATIENT_LIMIT,
                   "script-failed", "script:2: a?[2J?naula: all is well ??2J \xC3\xBC");
    expect_failure(FUNCTION("error('\\xFF\\xFC no UTF-8', 0)"), "{}", PATIENT_LIMIT, "script-failed", ": ?? no UTF-8");
    expect_failure(FUNCTION("error('a\\u{202E}b\\u{2066}c\\u{2028}d\\u{200F}e\\u{61C}f\\u{2010}', 0)"), "{}", PATIENT_LIMIT,
                   "script-failed", "script:2: a???b???c???d???e??f\xE2\x80\x90");
    static const char script[] = FUNCTION("error(('\\u{FC}'):rep(400), 0)");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(run_limited(script, strlen(script), "{}", &plain_subject, 1, PATIENT_LIMIT, &answers, &refusal) ==
          NAULA_REFUSED);
    CHECK(strlen(refusal.detail) < 600 &&
          naula_json_is_valid_utf8((const uint8_t *)refusal.detail, strlen(refusal.detail)));
}

static void a_script_failing_at_one_repo_is_refused_whole(void) {
    static const char script[] = FUNCTION("if repo.name == 'second' then error('no') end return repo.name");
    const decide_fact first = {"name", "first", NULL, 0, 0, 0, DECIDE_FACT_TEXT};
    const decide_fact second = {"name", "second", NULL, 0, 0, 0, DECIDE_FACT_TEXT};
    const decide_subject subjects[] = {{"the first", &first, 1}, {"the second", &second, 1}, {"the third", &first, 1}};
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = run_limited(script, strlen(script), "{}", subjects, 3, PATIENT_LIMIT, &answers, &refusal);
    expect_refusal(status, &refusal, "script-failed", "failed at the second: script:2: no", "one of three");
    CHECK(answers == NULL);
}

static void many_repos_share_one_limit(void) {
    static const char slow[] = FUNCTION("for i = 1, 3e6 do end return 'x'");
    static const char wordy[] = FUNCTION("return ('x'):rep(4096)");
    static decide_subject subjects[5000];
    for (size_t index = 0; index < COUNT(subjects); index++) {
        subjects[index] = plain_subject;
    }
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        run_limited(slow, strlen(slow), "{}", subjects, COUNT(subjects), ENDLESS_LIMIT, &answers, &refusal);
    expect_refusal(status, &refusal, "script-out-of-time", "asked about 5000 repos", "a slow script");
    status = run_limited(wordy, strlen(wordy), "{}", subjects, 4079, PATIENT_LIMIT, &answers, &refusal);
    CHECK(status == NAULA_OK && answers != NULL && strlen(answers[4078].text) == 4096);
    decide_answers_release(answers, 4079);
    status = run_limited(wordy, strlen(wordy), "{}", subjects, 4080, PATIENT_LIMIT, &answers, &refusal);
    expect_refusal(status, &refusal, "script-answer-invalid", "more than 16 MiB together", "a wordy script");
    CHECK(decide_run(NAME, (const uint8_t *)"", 0, NULL, NULL, 0, &answers, &refusal) == NAULA_OK && answers == NULL);
}

static void expect_program(const char *program, const char *code, const char *words) {
    static const char script[] = FUNCTION("return 'x'");
    decide_question question = {NAME, (const uint8_t *)script, sizeof script - 1, "{}", &plain_subject, 1};
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = decide_run_with(program, PATIENT_LIMIT, &question, &answers, &refusal);
    expect_refusal(status, &refusal, code, words, program);
    expect_refusal(status, &refusal, code, program, program);
    CHECK(answers == NULL);
}

static void write_file(const char *path, const uint8_t *bytes, size_t length) {
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, length, file) == length);
    CHECK(file != NULL && fclose(file) == 0);
}

static void write_program(const char *path, const uint8_t *bytes, size_t length) {
    write_file(path, bytes, length);
#if !defined(_WIN32)
    CHECK(chmod(path, 0755) == 0);
#endif
}

#if defined(_WIN32)
#define PROGRAM_PATH(name) NAULA_TEST_SCRATCH "/decide-programs/" name ".exe"
#else
#define PROGRAM_PATH(name) NAULA_TEST_SCRATCH "/decide-programs/" name
#endif

typedef struct wrong_program {
    const char *path;
    const char *code;
    const char *words;
} wrong_program;

static void a_wrong_naula_decide_is_refused_by_its_place(void) {
    static const wrong_program programs[] = {
        {PROGRAM_PATH("answers-garbage"), "decide-failed", "what it wrote cannot be read"},
        {PROGRAM_PATH("answers-nobody"), "decide-failed", "what it wrote cannot be read"},
        {PROGRAM_PATH("answers-nothing"), "decide-failed", "it wrote none"},
        {PROGRAM_PATH("answers-another-exchange"), "decide-version", "of another version"},
        {PROGRAM_PATH("answers-another-naula"), "decide-version", "of another version"},
        {PROGRAM_PATH("knows-another-version"), "decide-version", "of another version"},
        {PROGRAM_PATH("tells-its-environment"), "decide-failed", "it ended with 7, saying \"secret unset, path unset?[2J"},
#if !defined(_WIN32)
        {PROGRAM_PATH("swaps-its-folder"), "decide-failed", "it wrote none"},
        {PROGRAM_PATH("tells-modes"), "decide-failed", "parent 700, folder 700, question 600"},
#endif
    };
    naula_refusal refusal = cli_fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    CHECK(cli_make_folders(NAULA_TEST_SCRATCH "/decide-programs", &refusal) == NAULA_OK);
    CHECK(cli_read_file(NAULA_FAKE_DECIDE, &bytes, &length, &refusal) == NAULA_OK);
    for (size_t index = 0; index < COUNT(programs); index++) {
        write_program(programs[index].path, bytes, length);
        expect_program(programs[index].path, programs[index].code, programs[index].words);
    }
    naula_memory_release(bytes);
    expect_program(PROGRAM_PATH("missing"), "decide-missing", "was looked for at");
    write_file(PROGRAM_PATH("no-program"), (const uint8_t *)"text", 4);
    expect_program(PROGRAM_PATH("no-program"), "run-failed", "cannot run");
}

static void decide_run_finds_the_program_beside_this_one(void) {
    static const char script[] = FUNCTION("return repo.name");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        decide_run(NAME, (const uint8_t *)script, sizeof script - 1, NULL, &plain_subject, 1, &answers, &refusal);
    check_text(status == NAULA_OK ? answers[0].text : refusal.detail, "rootflow", "decide_run");
    decide_answers_release(answers, 1);
}

static void set_variable(const char *name, const char *value) {
#if defined(_WIN32)
    SetEnvironmentVariableA(name, value);
#else
    CHECK(setenv(name, value, 1) == 0);
#endif
}

static void expect_cache_refused(const char *cache, const char *code, const char *words) {
    static const char script[] = FUNCTION("return 'x'");
    char *usual = cli_environment("NAULA_CACHE");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    set_variable("NAULA_CACHE", cache);
    naula_status status =
        run_limited(script, strlen(script), "{}", &plain_subject, 1, PATIENT_LIMIT, &answers, &refusal);
    expect_refusal(status, &refusal, code, words, cache);
    CHECK(answers == NULL);
    decide_answers_release(answers, 1);
    set_variable("NAULA_CACHE", usual);
    naula_memory_release(usual);
}

#if defined(_WIN32)
static void a_cache_path_too_long_is_said_to_be(void) {
    char cache[700] = NAULA_TEST_SCRATCH "/decide-long/";
    while (strlen(cache) < 300) {
        strcat(cache, "a folder of a long name/");
    }
    expect_cache_refused(cache, "cache-path-too-long", "longer than");
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    CHECK(disk_tree_remove(NAULA_TEST_SCRATCH, "decide-long", &reason, &error) == NAULA_OK);
}
#else
static void a_cache_others_can_change_is_refused(void) {
    const char *shared = NAULA_TEST_SCRATCH "/decide-shared";
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(cli_make_folders(shared, &refusal) == NAULA_OK);
    CHECK(chmod(shared, 0777) == 0);
    expect_cache_refused(shared, "cache-unsafe", "can be written by other users");
    CHECK(chmod(shared, 0775) == 0);
    expect_cache_refused(shared, "cache-unsafe", "can be written by other users");
    if (geteuid() != 0) {
        expect_cache_refused("/usr", "cache-unsafe", "belongs to another user");
    }
}

/** A folder of naula's own that an earlier run left open to others is closed, and a new cache is the user's alone. */
static void the_folders_naula_makes_are_private(void) {
    const char *cache = NAULA_TEST_SCRATCH "/decide-new-cache";
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    disk_tree_remove(NAULA_TEST_SCRATCH, "decide-new-cache", &reason, &error);
    char *usual = cli_environment("NAULA_CACHE");
    set_variable("NAULA_CACHE", cache);
    mode_t before = umask(0002);
    expect_program(PROGRAM_PATH("tells-modes"), "decide-failed", "parent 700, folder 700, question 600");
    struct stat facts;
    CHECK(stat(cache, &facts) == 0 && (facts.st_mode & 0777) == 0700);
    CHECK(chmod(NAULA_TEST_SCRATCH "/decide-new-cache/decisions", 0755) == 0);
    expect_program(PROGRAM_PATH("tells-modes"), "decide-failed", "parent 700, folder 700, question 600");
    umask(before);
    set_variable("NAULA_CACHE", usual);
    naula_memory_release(usual);
}
#endif

#if defined(_WIN32)
static const size_t folders_moved_away = 0;
#else
/** What swaps-its-folder renamed, which belongs to this process and so waits for the sweep of another. */
static const size_t folders_moved_away = 1;
#endif

static void no_exchange_folder_is_left_behind(void) {
    char **names = NULL;
    size_t count = 0;
    naula_refusal refusal = cli_fresh_refusal();
    char *cache = NULL;
    CHECK(cli_open_cache_place(&cache, &refusal) == NAULA_OK);
    char *decisions = cache == NULL ? NULL : cli_join(cache, "decisions");
    CHECK(decisions != NULL && cli_folder_names(decisions, &names, &count) == NAULA_OK && count == folders_moved_away);
    disk_names_release(names, count);
    naula_memory_release(decisions);
    naula_memory_release(cache);
}

typedef enum exchange_part { QUESTION_PART = 0, VERDICT_PART = 1 } exchange_part;

/** Reads an exact copy of the bytes, so a sanitizer sees a read past them. */
static naula_status read_part(exchange_part part, const uint8_t *bytes, size_t length, size_t changed) {
    uint8_t *copy = malloc(length == 0 ? 1 : length);
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(copy, bytes, length);
    if (changed < length) {
        copy[changed] ^= 0xFF;
    }
    decide_question question;
    decide_verdict verdict;
    naula_status status =
        part == QUESTION_PART ? decide_question_read(copy, length, &question) : decide_verdict_read(copy, length, &verdict);
    if (status == NAULA_OK && part == QUESTION_PART) {
        decide_question_release(&question);
    } else if (status == NAULA_OK) {
        decide_verdict_release(&verdict);
    }
    free(copy);
    return status;
}

static void no_cut_or_changed_byte_is_read_past(void) {
    decide_question question = {NAME, (const uint8_t *)"return", 6, "{}", &plain_subject, 1};
    char text[] = "apps";
    decide_answer given[] = {{DECIDE_TEXT, text}, {DECIDE_YES, NULL}, {DECIDE_NOTHING, NULL}};
    decide_verdict verdict = {DECIDE_ANSWERED, DECIDE_NO_SUBJECT, NULL, given, COUNT(given)};
    uint8_t *bytes[2] = {NULL, NULL};
    size_t lengths[2] = {0, 0};
    CHECK(decide_question_write(&question, &bytes[QUESTION_PART], &lengths[QUESTION_PART]) == NAULA_OK);
    CHECK(decide_verdict_write(&verdict, &bytes[VERDICT_PART], &lengths[VERDICT_PART]) == NAULA_OK);
    uint64_t live = naula_memory_live_blocks();
    for (int part = 0; part < 2; part++) {
        CHECK(read_part((exchange_part)part, bytes[part], lengths[part], SIZE_MAX) == NAULA_OK);
        for (size_t at = 0; at < lengths[part]; at++) {
            CHECK(read_part((exchange_part)part, bytes[part], at, SIZE_MAX) == NAULA_MALFORMED);
            CHECK(read_part((exchange_part)part, bytes[part], lengths[part], at) != NAULA_OUT_OF_MEMORY);
        }
    }
    CHECK(naula_memory_live_blocks() == live);
    naula_memory_release(bytes[QUESTION_PART]);
    naula_memory_release(bytes[VERDICT_PART]);
}

/** A run whose clean-up itself ran out of memory leaves its folder to a later process, which would lengthen the next run. */
static void remove_left_folders(void) {
    naula_refusal refusal = cli_fresh_refusal();
    char *cache = NULL;
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    CHECK(cli_open_cache_place(&cache, &refusal) == NAULA_OK);
    if (cache != NULL && cli_is_folder(cache)) {
        disk_tree_remove(cache, "decisions", &reason, &error);
    }
    naula_memory_release(cache);
}

static void running_out_of_memory_is_never_an_answer(void) {
    static const char script[] = FUNCTION("return repo.name");
    uint64_t live = naula_memory_live_blocks();
    uint64_t attempt = 1;
    for (int is_reached = 1; is_reached && attempt < 5000; attempt += (uint64_t)is_reached) {
        decide_answer *answers = NULL;
        naula_refusal refusal = cli_fresh_refusal();
        remove_left_folders();
        naula_memory_fail_at(attempt);
        naula_status status =
            run_limited(script, strlen(script), "{}", &plain_subject, 1, PATIENT_LIMIT, &answers, &refusal);
        is_reached = naula_memory_attempts() >= attempt;
        naula_memory_fail_at(0);
        CHECK((status == NAULA_OK) == (answers != NULL));
        CHECK(is_reached || status == NAULA_OK);
        decide_answers_release(answers, 1);
        if (naula_memory_live_blocks() != live) {
            fprintf(stderr, "allocation %llu failing leaves a block behind\n", (unsigned long long)attempt);
            check_failures++;
            return;
        }
    }
    printf(" %llu allocations failed in turn,", (unsigned long long)attempt);
    CHECK(attempt > 10 && attempt < 5000);
}

/** With naula gone nobody ends the program, so it must end by itself. */
static void an_orphaned_naula_decide_ends_by_itself(void) {
    static const char script[] = FUNCTION("while true do end");
    decide_question question = {NAME, (const uint8_t *)script, sizeof script - 1, "{}", &plain_subject, 1};
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal refusal = cli_fresh_refusal();
    CHECK(decide_question_write(&question, &bytes, &length) == NAULA_OK);
    CHECK(cli_make_folders(NAULA_TEST_SCRATCH "/decide-orphan", &refusal) == NAULA_OK);
    write_file(NAULA_TEST_SCRATCH "/decide-orphan/" DECIDE_QUESTION_FILE, bytes, length);
    naula_memory_release(bytes);
    const char *arguments[] = {NAULA_DECIDE, NULL};
    naula_run_limits limits = {sizeof limits, 40000, NULL, NULL};
    naula_run_result result;
    naula_status status =
        naula_run_limited(arguments, NAULA_TEST_SCRATCH "/decide-orphan", NULL, NULL, 0, &limits, &result, &refusal);
    CHECK(status == NAULA_OK);
    if (status == NAULA_OK) {
        CHECK(result.exit_code != DECIDE_EXIT_ANSWERED);
        naula_run_result_release(&result);
    }
}

static void decide_run_gives_a_script_ten_seconds(void) {
    static const char script[] = FUNCTION("while true do end");
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        decide_run(NAME, (const uint8_t *)script, sizeof script - 1, NULL, &plain_subject, 1, &answers, &refusal);
    expect_refusal(status, &refusal, "script-out-of-time", "within 10000 ms", "decide_run");
}

/** Says what runs before it does, so a run that is cut off shows where it was. */
static void run_timed(const char *name, void (*run)(void)) {
    double started = seconds_now();
    printf("%s ...", name);
    run();
    printf(" %.2f s\n", seconds_now() - started);
}

#define RUN(test) run_timed(#test, test)

int main(int count, char **values) {
    naula_json_use_allocator();
    setvbuf(stdout, NULL, _IONBF, 0);
    if (count > 1 && strcmp(values[1], "real-limits") == 0) {
        an_orphaned_naula_decide_ends_by_itself();
        decide_run_gives_a_script_ten_seconds();
        return check_summary("decide_test real-limits");
    }
    RUN(a_script_answers_a_text_yes_no_or_nothing);
    RUN(a_script_without_an_end_is_ended_in_time_and_named);
    RUN(a_failing_script_is_named_with_its_repo_and_line);
    RUN(code_nested_too_deep_is_named_with_its_line);
    RUN(nothing_tells_an_unread_fact_but_reading_it);
    RUN(no_way_around_tells_an_unread_fact);
    RUN(an_unread_list_before_a_list_changes_nothing);
    RUN(repo_takes_no_write);
    RUN(settings_read_like_tables_and_take_no_write);
    RUN(one_long_list_is_read_in_time);
    RUN(many_repos_with_many_settings_are_answered);
    RUN(a_script_finds_no_door_out);
    RUN(a_script_answers_the_same_each_run_and_everywhere);
    RUN(no_answer_depends_on_the_repos_asked_before);
    RUN(a_fact_is_data_and_never_code);
    RUN(a_scripts_words_never_reach_a_terminal_raw);
    RUN(a_script_failing_at_one_repo_is_refused_whole);
    RUN(many_repos_share_one_limit);
    RUN(a_wrong_naula_decide_is_refused_by_its_place);
    RUN(decide_run_finds_the_program_beside_this_one);
#if defined(_WIN32)
    RUN(a_cache_path_too_long_is_said_to_be);
#else
    RUN(a_cache_others_can_change_is_refused);
    RUN(the_folders_naula_makes_are_private);
#endif
    RUN(no_cut_or_changed_byte_is_read_past);
    RUN(no_exchange_folder_is_left_behind);
    RUN(running_out_of_memory_is_never_an_answer);
    return check_summary("decide_test");
}
