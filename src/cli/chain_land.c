#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "chain_land.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "chain_clone.h"
#include "chain_decide.h"
#include "chain_ground.h"
#include "chain_report.h"
#include "naula/git.h"
#include "naula/memory.h"

#define MINUTE_MILLISECONDS (60 * 1000)
#define LOCK_DIGITS 16

/**
 * One run of a landing. `landings` has one for each repo of the chain, at its index there. `lost_ms` is the time the
 * machine stood still, which its clock leaves out.
 */
typedef struct chain_run {
    const chain *chain;
    const cli_arguments *arguments;
    const char *cache;
    chain_landing *landings;
    chain_limits limits;
    int64_t poll_ms;
    int64_t lost_ms;
    size_t stopped_by;
    int is_stopped;
    chain_report report;
} chain_run;

#if defined(NAULA_TEST_HOOKS)
static int64_t time_from(const char *name, int64_t fallback) {
    char *text = cli_environment(name);
    long long value = text == NULL ? 0 : strtoll(text, NULL, 10);
    naula_memory_release(text);
    return value > 0 ? (int64_t)value : fallback;
}
#else
static int64_t time_from(const char *name, int64_t fallback) {
    (void)name;
    return fallback;
}
#endif

naula_status chain_land_lock(const char *cache_directory, const char *root, disk_lock **lock, naula_refusal *refusal) {
    char *key = NULL;
    char hex[LOCK_DIGITS + 1];
    int is_busy = 0;
    unsigned long error = 0;
    naula_status status = cli_root_key(root, &key, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    chain_clone_hash(key, LOCK_DIGITS, hex);
    naula_memory_release(key);
    char *name = cli_format("chain-%s.lock", hex);
    status = name == NULL ? NAULA_OUT_OF_MEMORY : disk_lock_try(cache_directory, name, &is_busy, lock, &error);
    naula_memory_release(name);
    if (status == NAULA_REFUSED && is_busy) {
        naula_refuse(refusal, "chain-running", "wait for it to end; a run started then goes on from there",
                     "another naula lands a chain on %s", root);
    } else if (status == NAULA_REFUSED) {
        char why[256];
        disk_error_text(error, why, sizeof why);
        naula_refuse(refusal, "cache-unwritable", "check the cache folder is writable", "cannot lock %s: %s",
                     cache_directory, why);
    }
    return status;
}

/** Puts the text on one line, since a host answers in several and an event is one. */
static void put_on_one_line(char *text) {
    static const char blank[] = " \t\r\n";
    char *end = text;
    for (const char *word = text + strspn(text, blank); *word != '\0'; word += strspn(word, blank)) {
        size_t length = strcspn(word, blank);
        if (end != text) {
            *end++ = ' ';
        }
        memmove(end, word, length);
        end += length;
        word += length;
    }
    *end = '\0';
}

/** Takes `text` over, NULL being a text no memory was left for, and keeps no credential an address in it holds. */
static naula_status put(char **slot, char *text) {
    naula_memory_release(*slot);
    *slot = text;
    if (text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_git_hide_credentials(text);
    put_on_one_line(text);
    return NAULA_OK;
}

static naula_status put_refusal(char **slot, const naula_refusal *refusal) {
    return put(slot, cli_format("%s: %s", refusal->code, refusal->detail));
}

static void forget_answer(commit_answer *answer) {
    naula_memory_release(answer->url);
    memset(answer, 0, sizeof *answer);
}

/** The run's own clock, which stands still while the machine does. */
static int64_t clock_of(const chain_run *run) {
    return cli_steady_milliseconds() - run->lost_ms;
}

static int is_planned(const chain_run *run, size_t repo) {
    return run->chain->repos[repo].step > 0;
}

static int is_done(const chain_landing *landing) {
    return landing->end == CHAIN_END_LANDED || landing->end == CHAIN_END_CURRENT;
}

static naula_status say(chain_run *run, size_t repo, chain_event event, const char *reason, const char *url) {
    return chain_report_event(&run->report, repo, event, reason, url);
}

/** Ends the repo short of a landing, and with it the start of anything new. Takes `reason` over. */
static naula_status stop(chain_run *run, size_t repo, chain_end end, char *reason, const char *url) {
    chain_landing *landing = &run->landings[repo];
    naula_status status = put(&landing->reason, reason);
    if (status == NAULA_OK && url != NULL) {
        status = put(&landing->url, naula_memory_duplicate_text(url));
    }
    if (status != NAULA_OK) {
        return status;
    }
    landing->end = end;
    landing->is_waiting = 0;
    run->stopped_by = run->is_stopped ? run->stopped_by : repo;
    run->is_stopped = 1;
    return say(run, repo, CHAIN_EVENT_STOPPED, landing->reason, landing->url);
}

/** How long the part of a home is that names its host: all before its number. */
static size_t host_length(const char *home) {
    const char *colon = home == NULL ? NULL : strrchr(home, ':');
    return colon == NULL ? 0 : (size_t)(colon - home);
}

static int is_host_silent_already(const chain_run *run, size_t repo) {
    const char *home = run->chain->repos[repo].home;
    size_t length = host_length(home);
    for (size_t index = 0; index < run->chain->repo_count; index++) {
        const char *other = run->chain->repos[index].home;
        const chain_landing *landing = &run->landings[index];
        if (index != repo && landing->is_silent && landing->end == CHAIN_END_NONE && host_length(other) == length &&
            strncmp(home, other, length) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Notes that something was not answered, and until when a host that named a time is left alone. */
static naula_status hear_nothing(chain_run *run, size_t repo, const naula_refusal *refusal) {
    chain_landing *landing = &run->landings[repo];
    int is_news = !landing->is_silent && !is_host_silent_already(run, repo);
    landing->is_silent = 1;
    landing->budget_until = chain_budget_until(refusal->detail, (int64_t)time(NULL));
    naula_status status = put_refusal(&landing->refused, refusal);
    return status == NAULA_OK && is_news ? say(run, repo, CHAIN_EVENT_SILENT, landing->refused, NULL) : status;
}

static int is_left_alone(const chain_landing *landing) {
    return chain_is_left_alone(landing->budget_until, (int64_t)time(NULL));
}

static int is_resting(const chain_run *run, size_t repo) {
    return clock_of(run) < run->landings[repo].not_before;
}

/** Whether a repo of the plan is to pin this one at a commit that was not known when it was made. */
static int is_awaited(const chain_run *run, size_t repo) {
    for (size_t index = 0; index < run->chain->repo_count; index++) {
        const chain_repo *other = &run->chain->repos[index];
        for (size_t move = 0; other->step > 0 && move < other->move_count; move++) {
            if (other->moves[move].target == repo && other->moves[move].to[0] == '\0') {
                return 1;
            }
        }
    }
    return 0;
}

/** Each pin the plan moves, at the commit it names or else at the one its repo landed. */
static chain_pin *pins_of(const chain_run *run, const chain_repo *repo) {
    chain_pin *pins = naula_memory_allocate((repo->move_count + 1) * sizeof *pins);
    for (size_t index = 0; pins != NULL && index < repo->move_count; index++) {
        const chain_move *move = &repo->moves[index];
        pins[index].id = run->chain->repos[move->target].id;
        pins[index].commit = move->to[0] != '\0' ? move->to : run->landings[move->target].commit;
    }
    return pins;
}

static void begin_waiting(const chain_run *run, size_t repo, const char *commit) {
    chain_landing *landing = &run->landings[repo];
    landing->is_begun = 1;
    landing->is_waiting = 1;
    landing->failed_pushes = 0;
    landing->since = clock_of(run);
    snprintf(landing->commit, sizeof landing->commit, "%s", commit);
}

/**
 * Takes a repo whose working branch holds every pin already. What needs it pins its newest commit, so that has to pass as
 * one of naula's own would.
 */
static naula_status take_current(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    if (landing->update.has_pin_beside) {
        return stop(run, repo, CHAIN_END_FAILED,
                    cli_format("a pin of it is at a commit its dependency's development branch does not hold"), NULL);
    }
    begin_waiting(run, repo, landing->update.start);
    if (is_awaited(run, repo)) {
        landing->is_there = 1;
        return say(run, repo, CHAIN_EVENT_WAITING, NULL, NULL);
    }
    landing->is_waiting = 0;
    landing->end = CHAIN_END_CURRENT;
    return say(run, repo, CHAIN_EVENT_CURRENT, NULL, NULL);
}

static naula_status take_update(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    const chain_update *update = &landing->update;
    if (update->prepared == CHAIN_NOTHING) {
        return take_current(run, repo);
    }
    if (update->prepared == CHAIN_FOREIGN_BRANCH) {
        return stop(run, repo, CHAIN_END_FAILED,
                    cli_format("%s holds work naula does not know, which a person has to land or take away",
                               update->branch),
                    update->branch_url);
    }
    begin_waiting(run, repo, update->commit);
    chain_event event = update->prepared == CHAIN_READY ? CHAIN_EVENT_PREPARED : CHAIN_EVENT_TAKEN_UP;
    naula_status status = say(run, repo, event, NULL, update->branch_url);
    return status == NAULA_OK ? say(run, repo, CHAIN_EVENT_WAITING, NULL, NULL) : status;
}

/** What a look found, for the decision on it. */
static chain_wait wait_of(const chain_run *run, size_t repo, chain_ground ground) {
    const chain_landing *landing = &run->landings[repo];
    int64_t now = clock_of(run);
    chain_wait wait;
    memset(&wait, 0, sizeof wait);
    wait.waited_ms = chain_elapsed(landing->since, now);
    wait.answered_ms = landing->is_answered ? chain_elapsed(landing->answered_since, now) : 0;
    wait.ground = ground;
    wait.verdict = landing->answer.verdict;
    wait.restarts = landing->restarts;
    wait.failed_pushes = landing->failed_pushes;
    wait.is_skipped = landing->answer.is_skipped;
    wait.refused_looks = landing->refused_looks;
    wait.is_resting = is_resting(run, repo);
    return wait;
}

/** Notes a push the home did not take, which is tried as often as the limits say. */
static naula_status count_failed_push(chain_run *run, size_t repo, const naula_refusal *refusal) {
    chain_landing *landing = &run->landings[repo];
    landing->failed_pushes++;
    landing->not_before = clock_of(run) + run->poll_ms;
    naula_status status = put_refusal(&landing->refused, refusal);
    return status == NAULA_OK ? say(run, repo, CHAIN_EVENT_REFUSED, landing->refused, NULL) : status;
}

/**
 * Whether the update's own push is to be tried again: by the rule for a landing, as it is the same home that takes both.
 */
static int may_push_again(const chain_run *run, size_t repo) {
    chain_wait wait = wait_of(run, repo, CHAIN_GROUND_STANDS);
    wait.verdict = COMMIT_PASSED;
    wait.is_resting = 0;
    wait.failed_pushes++;
    return chain_decide(&wait, &run->limits) == CHAIN_LAND;
}

/**
 * Whether the pin that was not found is one this run landed. Its home took the commit then, and only shows it later, as a
 * copy behind the host may.
 */
static int is_not_shown_yet(const chain_run *run, size_t repo, const naula_refusal *refusal) {
    const chain_repo *of = &run->chain->repos[repo];
    int is_landed = 0;
    for (size_t index = 0; index < of->move_count; index++) {
        const chain_landing *target = &run->landings[of->moves[index].target];
        is_landed |= target->end == CHAIN_END_LANDED && strstr(refusal->detail, target->commit) != NULL;
    }
    return is_landed && strcmp(refusal->code, "pin-not-on-branch") == 0;
}

/** Ends a repo whose update could not be made in the time there is, which is the rule for one that waits. */
static naula_status stop_in_time(chain_run *run, size_t repo) {
    chain_wait wait = wait_of(run, repo, CHAIN_GROUND_UNHEARD);
    if (chain_decide(&wait, &run->limits) == CHAIN_WAIT) {
        return NAULA_OK;
    }
    return stop(run, repo, CHAIN_END_UNANSWERED,
                cli_format("its update could not be made in time: %s", run->landings[repo].refused), NULL);
}

/** Stops a repo whose update was refused, and asks again later for one that was only not answered. Takes `reason` over. */
static naula_status take_refusal(chain_run *run, size_t repo, naula_status prepared, const naula_refusal *refusal,
                                 char *reason) {
    int is_silence = chain_is_silence(prepared, refusal) || is_not_shown_yet(run, repo, refusal);
    if (!is_silence && (strcmp(refusal->code, "push-refused") != 0 || !may_push_again(run, repo))) {
        return stop(run, repo, CHAIN_END_FAILED, reason, NULL);
    }
    naula_memory_release(reason);
    if (!is_silence) {
        return count_failed_push(run, repo, refusal);
    }
    naula_status status = hear_nothing(run, repo, refusal);
    return status == NAULA_OK ? stop_in_time(run, repo) : status;
}

static naula_status prepare(chain_run *run, size_t repo, char **reason, naula_refusal *refusal) {
    const chain_repo *of = &run->chain->repos[repo];
    cli_context context;
    chain_pin *pins = pins_of(run, of);
    if (pins == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = cli_context_open(run->arguments, &context, refusal);
    if (status == NAULA_OK) {
        status = chain_prepare(&context, of, pins, of->move_count, &run->landings[repo].update, refusal);
        *reason = status == NAULA_OK ? NULL : chain_reason(&context, of->id, refusal);
        cli_context_close(&context);
    } else {
        *reason = cli_format("%s: %s", refusal->code, refusal->detail);
    }
    naula_memory_release(pins);
    return status;
}

/**
 * Puts the repo's update on its branch.
 *
 * @implNote Each update has a context of its own: what an earlier one remembers of a host is older than what landed since,
 * and a host whose budget was spent then would be taken for spent for good.
 */
static naula_status start(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    naula_refusal refusal = cli_fresh_refusal();
    char *reason = NULL;
    chain_update_release(&landing->update);
    if (!landing->is_timed) {
        landing->is_timed = 1;
        landing->since = clock_of(run);
    }
    (void)CHAIN_REACH("starting", run->chain->repos[repo].name);
    naula_status status = prepare(run, repo, &reason, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        naula_memory_release(reason);
        return status;
    }
    if (status != NAULA_OK) {
        return take_refusal(run, repo, status, &refusal, reason);
    }
    landing->is_silent = 0;
    (void)CHAIN_REACH("prepared", run->chain->repos[repo].name);
    return take_update(run, repo);
}

/** The home the update is at, released with naula_place_release where that went well. */
static naula_status home_of(const chain_landing *landing, naula_place *home, naula_refusal *refusal) {
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    return naula_place_parse(landing->update.home, home, refusal);
}

static naula_status read_answer(const chain_run *run, size_t repo, cli_context *context, naula_refusal *refusal) {
    chain_landing *landing = &run->landings[repo];
    const chain_update *update = &landing->update;
    const char *branch = landing->is_there ? update->working_branch : update->branch;
    naula_place home;
    naula_status status = home_of(landing, &home, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    forget_answer(&landing->answer);
    status = commit_answer_read(context, &home, landing->commit, branch, &landing->answer, refusal);
    naula_place_release(&home);
    if (status == NAULA_OK && !landing->is_answered) {
        landing->is_answered = 1;
        landing->answered_since = clock_of(run);
    }
    return status;
}

/** What was asked of the run the verdict hangs on, NULL where it was never asked to run again. */
static chain_rerun *find_rerun(const chain_landing *landing) {
    for (size_t index = 0; index < landing->rerun_count; index++) {
        if (landing->reruns[index].number == landing->answer.number) {
            return &landing->reruns[index];
        }
    }
    return NULL;
}

/** @implNote An attempt below the one asked for is an answer older than the last, so the rerun is pending then too. */
static void weigh_reruns(const chain_run *run, const chain_landing *landing, chain_wait *wait) {
    const chain_rerun *rerun = find_rerun(landing);
    wait->is_rerunnable = landing->answer.number != 0 && (rerun == NULL || rerun->refusals < run->limits.tries);
    wait->is_rerun_pending = rerun != NULL && rerun->is_asked && landing->answer.attempt <= rerun->attempt;
    wait->failed_reruns = rerun == NULL ? 0 : rerun->failures;
}

static naula_status ask_for_rerun(cli_context *context, const naula_place *home, uint64_t number, naula_refusal *refusal) {
    uint32_t supported = 0;
    int is_anonymous = 0;
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    naula_status status = provider->describe(provider->context, &supported, &is_anonymous);
    if (status == NAULA_OK && (supported & NAULA_OP_RERUN) == 0) {
        naula_refuse(refusal, "unsupported_operation", "run the job again on its host",
                     "its host runs no job again for naula");
        return NAULA_REFUSED;
    }
    if (status != NAULA_OK) {
        return status;
    }
    const char *token = cli_credentials_token(context->credentials, home->provider, home->host);
    return provider->rerun(provider->context, home->host, home->number, number, token, refusal);
}

static naula_status send_rerun(cli_context *context, const chain_landing *landing, naula_refusal *refusal) {
    naula_place home;
    naula_status status = home_of(landing, &home, refusal);
    if (status == NAULA_OK) {
        status = ask_for_rerun(context, &home, landing->answer.number, refusal);
        naula_place_release(&home);
    }
    return status;
}

/** The note on the run the verdict hangs on, made where there is none yet; NULL when memory ran out. */
static chain_rerun *note_rerun(chain_landing *landing) {
    chain_rerun *known = find_rerun(landing);
    chain_rerun *grown = known != NULL ? NULL : chain_grow(landing->reruns, landing->rerun_count, sizeof *grown);
    if (grown == NULL) {
        return known;
    }
    landing->reruns = grown;
    grown[landing->rerun_count].number = landing->answer.number;
    return &grown[landing->rerun_count++];
}

/**
 * Asks for the failed jobs again. Where the host did not answer it is asked once more at the next look, which is no second
 * rerun: had the first arrived, that look would find a newer attempt.
 */
static naula_status run_again(chain_run *run, size_t repo, cli_context *context) {
    chain_landing *landing = &run->landings[repo];
    int is_failure = landing->answer.verdict == COMMIT_FAILED;
    naula_refusal refusal = cli_fresh_refusal();
    chain_rerun *rerun = note_rerun(landing);
    if (rerun == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status sent = send_rerun(context, landing, &refusal);
    if (sent == NAULA_OK) {
        rerun->is_asked = 1;
        rerun->attempt = landing->answer.attempt;
        rerun->failures += is_failure;
        return say(run, repo, CHAIN_EVENT_RERUN, is_failure ? "a job failed" : "no machine took a job",
                   landing->answer.url);
    }
    if (sent == NAULA_OUT_OF_MEMORY) {
        return sent;
    }
    rerun->refusals += !chain_is_silence(sent, &refusal);
    return put_refusal(&landing->refused, &refusal);
}

static naula_status finish(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    landing->is_waiting = 0;
    landing->end = landing->is_there ? CHAIN_END_CURRENT : CHAIN_END_LANDED;
    naula_status status = say(run, repo, landing->is_there ? CHAIN_EVENT_CURRENT : CHAIN_EVENT_LANDED, NULL, NULL);
    (void)CHAIN_REACH("landed", run->chain->repos[repo].name);
    return status;
}

/**
 * Lands the commit. Whatever is not as the look found it, a push that failed but arrived included, the next look finds.
 *
 * @implNote Each way not to land counts as a failed push: a commit that passed is landed at every look, so a home that
 * answers the look and never the landing would keep the run going for good.
 */
static naula_status land(chain_run *run, size_t repo, chain_ground ground, cli_context *context) {
    chain_landing *landing = &run->landings[repo];
    chain_push pushed = CHAIN_PUSH_REFUSED;
    naula_refusal refusal = cli_fresh_refusal();
    if (ground == CHAIN_GROUND_HELD) {
        return finish(run, repo);
    }
    naula_status status = chain_ground_land(run->cache, &landing->update, landing->commit, &pushed, &refusal);
    if (context != NULL) {
        cli_context_forget_hosts(context);
    }
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status == NAULA_OK && pushed == CHAIN_PUSH_LANDED) {
        (void)CHAIN_REACH("pushed", run->chain->repos[repo].name);
        return finish(run, repo);
    }
    if (status == NAULA_OK && pushed == CHAIN_PUSH_CHANGED) {
        naula_refuse(&refusal, "branch-changed", NULL, "its branches are not where they were a moment ago");
    }
    return count_failed_push(run, repo, &refusal);
}

/** Ends the repo without a stop: its CI has said all it ever will there, and that is neither a pass nor a failure. */
static naula_status leave_out(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    naula_status status = put(&landing->reason, cli_format("its CI skips every branch but its own"));
    if (status == NAULA_OK && landing->answer.url != NULL) {
        status = put(&landing->url, naula_memory_duplicate_text(landing->answer.url));
    }
    landing->is_waiting = 0;
    landing->end = CHAIN_END_LEFT_OUT;
    return status == NAULA_OK ? say(run, repo, CHAIN_EVENT_LEFT_OUT, landing->reason, landing->url) : status;
}

/** Forgets the update, so that it is made anew from where the branches are now. */
static naula_status start_again(chain_run *run, size_t repo) {
    chain_landing *landing = &run->landings[repo];
    landing->restarts++;
    landing->failed_pushes = 0;
    landing->is_waiting = 0;
    landing->is_there = 0;
    landing->is_answered = 0;
    landing->is_timed = 0;
    landing->rerun_count = 0;
    forget_answer(&landing->answer);
    return say(run, repo, CHAIN_EVENT_AGAIN, landing->moved, NULL);
}

static char *word_failure(const chain_landing *landing, const chain_wait *wait) {
    const char *words = landing->refused == NULL ? "" : landing->refused;
    if (wait->ground == CHAIN_GROUND_DROPPED) {
        return cli_format("its update branch was deleted while it waited");
    }
    if (wait->ground == CHAIN_GROUND_UNHEARD) {
        return cli_format("its home refuses to say what its CI says: %s", words);
    }
    if (wait->ground == CHAIN_GROUND_MOVED) {
        return cli_format("%s, and it was started on again %u times already", landing->moved, wait->restarts);
    }
    if (wait->verdict == COMMIT_PASSED) {
        return cli_format("its home did not take the landing: %s", words);
    }
    if (wait->failed_reruns > 0) {
        return cli_format("its CI failed, and failed again when it ran once more");
    }
    return wait->is_rerunnable || find_rerun(landing) == NULL
               ? cli_format("its CI failed, with no way or no time to run it again")
               : cli_format("its CI failed and could not be run again: %s", words);
}

static char *word_silence(const chain_landing *landing, const chain_wait *wait) {
    if (wait->ground == CHAIN_GROUND_UNHEARD) {
        return cli_format("its home did not answer in time: %s", landing->refused == NULL ? "" : landing->refused);
    }
    switch (wait->verdict) {
        case COMMIT_UNCLAIMED:
            return cli_format("no machine took a job of its CI in time");
        case COMMIT_UNTESTED:
        case COMMIT_WITHOUT_CI:
            return cli_format("no run of its CI that tests it appeared in time; a commit by a person on that branch "
                              "starts one");
        default:
            return cli_format("its CI did not end in time");
    }
}

static naula_status act(chain_run *run, size_t repo, const chain_wait *wait, cli_context *context) {
    const chain_landing *landing = &run->landings[repo];
    int is_read = wait->ground == CHAIN_GROUND_STANDS || wait->ground == CHAIN_GROUND_HELD;
    const char *url = is_read && wait->verdict != COMMIT_PASSED ? landing->answer.url : NULL;
    switch (chain_decide(wait, &run->limits)) {
        case CHAIN_RERUN:
            return run_again(run, repo, context);
        case CHAIN_LAND:
            return land(run, repo, wait->ground, context);
        case CHAIN_START_AGAIN:
            return start_again(run, repo);
        case CHAIN_LEAVE_OUT:
            return leave_out(run, repo);
        case CHAIN_FAIL:
            return stop(run, repo, CHAIN_END_FAILED, word_failure(landing, wait), url);
        case CHAIN_UNANSWERED:
            return stop(run, repo, CHAIN_END_UNANSWERED, word_silence(landing, wait), url);
        default:
            return NAULA_OK;
    }
}

/** Asks for the ground and, where the commit is still the one that waits, for its verdict. */
static naula_status ask_home(chain_run *run, size_t repo, cli_context *context, chain_ground *ground,
                             naula_refusal *refusal) {
    chain_landing *landing = &run->landings[repo];
    naula_status status = CHAIN_REACH("look", run->chain->repos[repo].name);
    if (status == NAULA_OK) {
        status = chain_ground_find(run->cache, &landing->update, landing->commit, ground, &landing->moved, refusal);
    }
    int is_waiting_still = *ground == CHAIN_GROUND_STANDS || *ground == CHAIN_GROUND_HELD;
    return status == NAULA_OK && is_waiting_still ? read_answer(run, repo, context, refusal) : status;
}

/** Whether the host knows the caller and does not let it ask, which no time changes. */
static int is_refusal_of_caller(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_REFUSED &&
           (strcmp(refusal->code, "forbidden") == 0 || strcmp(refusal->code, "token_needed") == 0);
}

/**
 * Looks at one waiting repo. What cannot be read is no answer, whatever the reason, and is asked again at the next look.
 * `context` is NULL where none could be opened, for what `unopened` says.
 */
static naula_status look(chain_run *run, size_t repo, cli_context *context, const naula_refusal *unopened) {
    chain_landing *landing = &run->landings[repo];
    chain_ground ground = CHAIN_GROUND_UNHEARD;
    naula_refusal refusal = *unopened;
    naula_status read = NAULA_REFUSED;
    if (is_resting(run, repo)) {
        return NAULA_OK;
    }
    if (is_left_alone(landing)) {
        chain_wait wait = wait_of(run, repo, CHAIN_GROUND_UNHEARD);
        return act(run, repo, &wait, context);
    }
    if (context != NULL) {
        read = ask_home(run, repo, context, &ground, &refusal);
    }
    landing->refused_looks = is_refusal_of_caller(read, &refusal) ? landing->refused_looks + 1 : 0;
    if (read != NAULA_OK) {
        naula_status status = read == NAULA_OUT_OF_MEMORY ? read : hear_nothing(run, repo, &refusal);
        chain_wait wait = wait_of(run, repo, CHAIN_GROUND_UNHEARD);
        return status == NAULA_OK ? act(run, repo, &wait, context) : status;
    }
    landing->is_silent = 0;
    chain_wait wait = wait_of(run, repo, ground);
    weigh_reruns(run, landing, &wait);
    return act(run, repo, &wait, context);
}

/** How many of the repos it needs are still to land. */
static size_t count_open_needs(const chain_run *run, size_t repo) {
    const chain_repo *of = &run->chain->repos[repo];
    size_t open = 0;
    for (size_t index = 0; index < of->need_count; index++) {
        open += is_planned(run, of->needs[index]) && !is_done(&run->landings[of->needs[index]]);
    }
    return open;
}

static int is_to_start(const chain_run *run, size_t repo) {
    const chain_landing *landing = &run->landings[repo];
    return is_planned(run, repo) && landing->end == CHAIN_END_NONE && !landing->is_waiting &&
           chain_decide_turn(landing->is_begun, run->is_stopped, count_open_needs(run, repo)) == CHAIN_TURN_COMES;
}

static naula_status start_ready(chain_run *run) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->chain->repo_count; index++) {
        if (is_to_start(run, index) && is_left_alone(&run->landings[index])) {
            status = stop_in_time(run, index);
        } else if (is_to_start(run, index) && !is_resting(run, index)) {
            status = start(run, index);
        }
    }
    return status;
}

/**
 * Looks at every waiting repo once.
 *
 * @implNote All share one context, so a host whose budget is spent is asked once and not for each, and the next round has
 * one of its own, so nothing a host said in this one answers there.
 */
static naula_status look_at_all(chain_run *run) {
    cli_context context;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status opened = cli_context_open(run->arguments, &context, &refusal);
    naula_status status = opened == NAULA_OUT_OF_MEMORY ? opened : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->chain->repo_count; index++) {
        if (run->landings[index].is_waiting) {
            status = look(run, index, opened == NAULA_OK ? &context : NULL, &refusal);
        }
    }
    if (opened == NAULA_OK) {
        cli_context_close(&context);
    }
    return status;
}

/** Whether some repo is on its way or may be started. `*is_now` says that one may be at once. */
static int goes_on(const chain_run *run, int *is_now) {
    int goes = 0;
    *is_now = 0;
    for (size_t index = 0; index < run->chain->repo_count; index++) {
        int is_next = is_to_start(run, index);
        goes |= is_next || run->landings[index].is_waiting;
        *is_now |= is_next && !run->landings[index].is_silent && !is_resting(run, index);
    }
    return goes;
}

/** Waits for the next look. A machine that slept meanwhile loses none of the time an answer has. */
static void pause(chain_run *run) {
    int64_t before = cli_steady_milliseconds();
    (void)CHAIN_REACH("pause", "-");
    cli_pause_milliseconds((unsigned)run->poll_ms);
    run->lost_ms += chain_lost_time(chain_elapsed(before, cli_steady_milliseconds()), run->poll_ms);
}

static naula_status carry_out(chain_run *run) {
    int is_now = 0;
    naula_status status = NAULA_OK;
    while (status == NAULA_OK && goes_on(run, &is_now)) {
        status = start_ready(run);
        if (status == NAULA_OK) {
            status = look_at_all(run);
        }
        if (status == NAULA_OK && goes_on(run, &is_now) && !is_now) {
            pause(run);
        }
    }
    return status;
}

/** Why a repo was never started: what it needs that did not land, or else the stop before its turn. */
static char *word_not_reached(const chain_run *run, size_t repo) {
    const chain_repo *of = &run->chain->repos[repo];
    for (size_t index = 0; index < of->need_count; index++) {
        const chain_landing *needed = &run->landings[of->needs[index]];
        if (is_planned(run, of->needs[index]) && !is_done(needed) && needed->end != CHAIN_END_LEFT_OUT) {
            return cli_format("waits for %s, which %s", run->chain->repos[of->needs[index]].name,
                              needed->end == CHAIN_END_FAILED       ? "failed"
                              : needed->end == CHAIN_END_UNANSWERED ? "got no answer"
                                                                    : "was not reached");
        }
    }
    return cli_format("nothing new was started once %s stopped", run->chain->repos[run->stopped_by].name);
}

static int is_unreached(const chain_run *run, size_t repo) {
    chain_end end = run->landings[repo].end;
    return is_planned(run, repo) && (end == CHAIN_END_NONE || end == CHAIN_END_NOT_REACHED);
}

/**
 * The repo it needs that turned out not to land without being a failure, or that waits for such a one; `repo_count` where
 * there is none or a need that ended in another way holds it up too. One the plan left out itself holds nobody up.
 */
static size_t left_out_need(const chain_run *run, size_t repo) {
    const chain_repo *of = &run->chain->repos[repo];
    size_t found = run->chain->repo_count;
    for (size_t index = 0; index < of->need_count; index++) {
        const chain_landing *needed = &run->landings[of->needs[index]];
        if (!is_planned(run, of->needs[index]) || is_done(needed)) {
            continue;
        }
        if (needed->end != CHAIN_END_LEFT_OUT) {
            return run->chain->repo_count;
        }
        found = found == run->chain->repo_count ? of->needs[index] : found;
    }
    return found;
}

/** Leaves out what waits for a repo left out, however many are in between. */
static naula_status leave_out_waiting(chain_run *run) {
    naula_status status = NAULA_OK;
    int is_changed = 1;
    while (status == NAULA_OK && is_changed) {
        is_changed = 0;
        for (size_t index = 0; status == NAULA_OK && index < run->chain->repo_count; index++) {
            size_t need = left_out_need(run, index);
            if (is_unreached(run, index) && need < run->chain->repo_count) {
                const char *name = run->chain->repos[need].name;
                status = put(&run->landings[index].reason, cli_format("waits for %s, which is left out", name));
                run->landings[index].end = CHAIN_END_LEFT_OUT;
                is_changed = 1;
            }
        }
    }
    return status;
}

static naula_status name_unreached(chain_run *run) {
    naula_status status = leave_out_waiting(run);
    for (size_t index = 0; status == NAULA_OK && index < run->chain->repo_count; index++) {
        if (is_unreached(run, index)) {
            status = put(&run->landings[index].reason, word_not_reached(run, index));
            run->landings[index].end = CHAIN_END_NOT_REACHED;
        }
    }
    return status;
}

static naula_status read_later_runs(const chain_repo *repo, cli_context *context, const naula_place *home,
                                    chain_landing *landing, naula_refusal *refusal) {
    if (repo->later_count == 0) {
        return NAULA_OK;
    }
    landing->later_runs = naula_memory_allocate(repo->later_count * sizeof *landing->later_runs);
    if (landing->later_runs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    return workflow_answers_read(context, home, landing->commit, landing->update.working_branch, repo->later,
                                 repo->later_count, landing->later_runs, refusal);
}

static naula_status read_later_of(const chain_repo *repo, cli_context *context, chain_landing *landing) {
    naula_place home;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = home_of(landing, &home, &ignored);
    if (status == NAULA_OK) {
        status = commit_answer_read_on(context, &home, landing->commit, landing->update.working_branch, &landing->later,
                                       &ignored);
        if (status == NAULA_OK) {
            status = read_later_runs(repo, context, &home, landing, &ignored);
        }
        naula_place_release(&home);
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Reads once what CI says of each landed commit on its working branch, which decides nothing and is not waited for. */
static naula_status read_later(chain_run *run) {
    cli_context context;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status opened = cli_context_open(run->arguments, &context, &refusal);
    naula_status status = opened == NAULA_OUT_OF_MEMORY ? opened : NAULA_OK;
    for (size_t index = 0; opened == NAULA_OK && status == NAULA_OK && index < run->chain->repo_count; index++) {
        if (run->landings[index].end == CHAIN_END_LANDED) {
            status = read_later_of(&run->chain->repos[index], &context, &run->landings[index]);
        }
    }
    if (opened == NAULA_OK) {
        cli_context_close(&context);
    }
    return status;
}

static const char *reason_left_out(const chain *chain, size_t repo) {
    for (size_t index = 0; index < chain->left_out_count; index++) {
        if (chain->left_out[index].repo == repo) {
            return chain->left_out[index].reason;
        }
    }
    return "";
}

static const char *detail_of_failure(const chain *chain, size_t repo) {
    for (size_t index = 0; index < chain->failure_count; index++) {
        if (chain->failures[index].repo == repo) {
            return chain->failures[index].detail;
        }
    }
    return "";
}

static int names_repo(const chain_unmoved *entry, size_t repo) {
    for (size_t index = 0; index < entry->repo_count; index++) {
        if (entry->repos[index] == repo) {
            return 1;
        }
    }
    return 0;
}

/** Why a repo the plan lands nothing in is not up to date all the same: a pin of it that stays where it is. */
static char *word_pin_left(const chain *chain, size_t repo) {
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        const chain_unmoved *entry = &chain->unmoved[index];
        if (entry->kind == CHAIN_STAYS_FOR_A_REASON && names_repo(entry, repo)) {
            return cli_format("its pin of %s stays: %s", chain_called(chain, entry->name), entry->detail);
        }
    }
    return cli_format("a pin of it stays");
}

/** Gives a repo the plan lands nothing in its end; one the plan is not about gets none. */
static naula_status settle_by_plan(const chain *chain, size_t index, chain_landing *landing) {
    const chain_repo *repo = &chain->repos[index];
    if (repo->would_fail) {
        landing->end = CHAIN_END_WOULD_FAIL;
        return put(&landing->reason, naula_memory_duplicate_text(detail_of_failure(chain, index)));
    }
    if (repo->is_left_out) {
        landing->end = CHAIN_END_LEFT_OUT;
        return put(&landing->reason, naula_memory_duplicate_text(reason_left_out(chain, index)));
    }
    if (repo->is_in_chain && repo->has_a_pin_left) {
        landing->end = CHAIN_END_LEFT_OUT;
        return put(&landing->reason, word_pin_left(chain, index));
    }
    landing->end = repo->is_in_chain ? CHAIN_END_CURRENT : CHAIN_END_NONE;
    return NAULA_OK;
}

/**
 * Whether a repo of the plan ended as a run without fault leaves it: one whose CI answers for its own branch alone does.
 */
static int is_without_fault(const chain_landing *landing) {
    return is_done(landing) || landing->end == CHAIN_END_LEFT_OUT;
}

static int has_landed_whole(const chain_run *run) {
    if (run->chain->is_incomplete) {
        return 0;
    }
    for (size_t index = 0; index < run->chain->repo_count; index++) {
        const chain_landing *landing = &run->landings[index];
        if ((is_planned(run, index) && !is_without_fault(landing)) || landing->end == CHAIN_END_WOULD_FAIL) {
            return 0;
        }
    }
    return 1;
}

static void release(chain_run *run) {
    for (size_t index = 0; run->landings != NULL && index < run->chain->repo_count; index++) {
        chain_landing *landing = &run->landings[index];
        chain_update_release(&landing->update);
        naula_memory_release(landing->reruns);
        naula_memory_release(landing->answer.url);
        naula_memory_release(landing->later.url);
        for (size_t each = 0; landing->later_runs != NULL && each < run->chain->repos[index].later_count; each++) {
            naula_memory_release(landing->later_runs[each].url);
        }
        naula_memory_release(landing->later_runs);
        naula_memory_release(landing->refused);
        naula_memory_release(landing->reason);
        naula_memory_release(landing->url);
    }
    naula_memory_release(run->landings);
}

static naula_status open_run(const chain *chain, const cli_arguments *arguments, chain_run *run) {
    size_t size = (chain->repo_count + 1) * sizeof *run->landings;
    memset(run, 0, sizeof *run);
    run->chain = chain;
    run->arguments = arguments;
    run->cache = chain->context->cache_directory;
    run->limits.appear_ms = time_from("NAULA_TEST_CHAIN_APPEAR_MS", 10 * MINUTE_MILLISECONDS);
    run->limits.answer_ms = time_from("NAULA_TEST_CHAIN_ANSWER_MS", 3 * 60 * MINUTE_MILLISECONDS);
    run->limits.failed_reruns = 1;
    run->limits.restarts = 3;
    run->limits.tries = 3;
    run->poll_ms = time_from("NAULA_TEST_CHAIN_POLL_MS", MINUTE_MILLISECONDS);
    run->landings = naula_memory_allocate(size);
    if (run->landings == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(run->landings, 0, size);
    run->report.chain = chain;
    run->report.landings = run->landings;
    run->report.as_json = arguments->json;
    chain_report_flush(&run->report);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < chain->repo_count; index++) {
        status = is_planned(run, index) ? NAULA_OK : settle_by_plan(chain, index, &run->landings[index]);
    }
    return status;
}

/**
 * @implNote Where a reader closes its pipe, whatever is said next would end the process, in the middle of a chain nobody
 * then finishes before the next run. The programs naula starts still get the signal.
 */
static void outlive_the_reader(void) {
#if !defined(_WIN32)
    signal(SIGPIPE, SIG_IGN);
#endif
}

static naula_status end_run(chain_run *run, int *is_whole, naula_refusal *refusal) {
    naula_status status = name_unreached(run);
    if (status == NAULA_OK) {
        status = read_later(run);
    }
    if (status == NAULA_OK) {
        *is_whole = has_landed_whole(run);
        status = chain_report_summary(&run->report, *is_whole);
    }
    if (status == NAULA_OK && run->report.is_closed) {
        naula_refuse(refusal, "output-closed", "run naula update --chain to see what is left",
                     "whoever read the output went away; the chain was carried out all the same");
        status = NAULA_REFUSED;
    }
    return status;
}

naula_status chain_land(const chain *chain, const cli_arguments *arguments, int *is_whole, naula_refusal *refusal) {
    chain_run run;
    *is_whole = 0;
    outlive_the_reader();
    naula_status status = open_run(chain, arguments, &run);
    if (status == NAULA_OK) {
        status = carry_out(&run);
    }
    if (status == NAULA_OK) {
        status = end_run(&run, is_whole, refusal);
    }
    if (status == NAULA_OUT_OF_MEMORY && run.landings != NULL) {
        chain_report_without_memory(&run.report);
    }
    release(&run);
    return status;
}
