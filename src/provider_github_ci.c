#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "provider_github_internal.h"

#define FOLDER ".github/workflows/"
#define JOB_NAME_LIMIT 64
#define COMMIT_ENDING "-commit"
#define MINUTES_AROUND_THE_COMMANDS 30
#define NAULA_NUMBER "1472199689"
#define CHECKOUT "actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1 # v7.0.1"
#define UPLOAD_ARTIFACT "actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9 # v7.0.2"
#define DOWNLOAD_ARTIFACT "actions/download-artifact@9000827ccba6bdab643e8b6fd33ac0654aef8333 # v8.0.2"

const char naula_github_ci_made[] = FOLDER "naula-*.yml";
const char *const naula_github_ci_protected[] = {".github", NULL};

/** A text that grows; `is_whole` is 0 once memory ran out, and stays it. */
typedef struct growing_text {
    char *bytes;
    size_t length;
    int is_whole;
} growing_text;

static void append(growing_text *text, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int added = vsnprintf(NULL, 0, format, arguments);
    va_end(arguments);
    char *grown = text->is_whole && added >= 0
                      ? naula_memory_reallocate(text->bytes, text->length + (size_t)added + 1) : NULL;
    if (grown == NULL) {
        text->is_whole = 0;
        return;
    }
    va_start(arguments, format);
    vsnprintf(grown + text->length, (size_t)added + 1, format, arguments);
    va_end(arguments);
    text->bytes = grown;
    text->length += (size_t)added;
}

typedef struct hosted_machine {
    const char *system;
    const char *runner;
} hosted_machine;

static const hosted_machine MACHINES[] = {{"linux-x64", "ubuntu-24.04"},     {"linux-arm64", "ubuntu-24.04-arm"},
                                          {"windows-x64", "windows-2025"},   {"windows-arm64", "windows-11-arm"},
                                          {"macos-x64", "macos-15-intel"},   {"macos-arm64", "macos-15"}};

/** The machine GitHub hosts for `system`, NULL for a system it has none for. */
static const char *runner_of(const char *system) {
    for (size_t index = 0; index < sizeof MACHINES / sizeof MACHINES[0]; index++) {
        if (strcmp(MACHINES[index].system, system) == 0) {
            return MACHINES[index].runner;
        }
    }
    return NULL;
}

static int holds_only(const char *text, const char *allowed) {
    return text[0] != '\0' && text[strspn(text, allowed)] == '\0';
}

static int is_job_name(const char *name) {
    return strlen(name) <= JOB_NAME_LIMIT && name[0] >= 'a' && name[0] <= 'z' &&
           holds_only(name, "abcdefghijklmnopqrstuvwxyz0123456789-");
}

static int is_commit(const char *text) {
    size_t length = strlen(text);
    return (length == 40 || length == 64) && holds_only(text, "0123456789abcdef");
}

static naula_status refuse_text(const char *what, const char *text, naula_refusal *refusal) {
    naula_refuse(refusal, "ci-text-unsafe", "write it as ci.json's own rules say",
                 "%s \"%.200s\" could mean something else in a workflow file", what, text);
    return NAULA_REFUSED;
}

/**
 * What keeps a text of ci.json from being read as an expression, a quote or shell: these three are all of it that is written,
 * each in quotes, since `true` and a commit of digits alone are no texts in YAML.
 */
static const naula_ci_job *find_job(const naula_ci_graph *graph, const char *name) {
    for (size_t index = 0; index < graph->job_count; index++) {
        if (strcmp(graph->jobs[index].name, name) == 0) {
            return &graph->jobs[index];
        }
    }
    return NULL;
}

static naula_status check_texts(const naula_ci_graph *graph, const naula_ci_job *job, naula_refusal *refusal) {
    if (!is_commit(graph->naula)) {
        return refuse_text("the commit", graph->naula, refusal);
    }
    if (!is_job_name(job->name)) {
        return refuse_text("the job name", job->name, refusal);
    }
    if (job->schedule != NULL && !holds_only(job->schedule, "0123456789*/,- ")) {
        return refuse_text("the schedule", job->schedule, refusal);
    }
    for (size_t index = 0; index < job->system_count; index++) {
        if (runner_of(job->systems[index]) == NULL) {
            return refuse_text("the system", job->systems[index], refusal);
        }
    }
    for (size_t index = 0; index < job->setting_count; index++) {
        if (!holds_only(job->settings[index], "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")) {
            return refuse_text("the setting", job->settings[index], refusal);
        }
    }
    for (size_t index = 0; index < job->mark_count; index++) {
        if (find_job(graph, job->marks[index]) == NULL) {
            return refuse_text("the job of a mark", job->marks[index], refusal);
        }
    }
    for (size_t index = 0; index < job->need_count; index++) {
        if (find_job(graph, job->needs[index]) == NULL) {
            return refuse_text("the needed job", job->needs[index], refusal);
        }
    }
    return NAULA_OK;
}

static void append_push_trigger(growing_text *text, const naula_ci_job *job) {
    if (!job->push_default && !job->push_development && !job->push_any && !job->tag) {
        return;
    }
    append(text, "  push:\n");
    if (job->push_default || job->push_any) {
        append(text, "    branches: ['**']\n");
    } else if (job->push_development) {
        append(text, "    branches: [development]\n");
    }
    if (job->tag) {
        append(text, "    tags: ['**']\n");
    }
}

/** The jobs of one file, which those that need each other share, since a job waits only for one of its own file. */
typedef struct job_group {
    const naula_ci_graph *graph;
    /** For each job of the graph the first one of its file. */
    const size_t *first;
    size_t own;
    size_t count;
} job_group;

static int is_member(const job_group *group, size_t index) {
    return group->first[index] == group->own;
}

/** Of its first job that waits for none, so the file keeps its name whatever order the jobs are listed in by file. */
static const char *name_of(const job_group *group) {
    size_t index = group->own;
    while (index < group->graph->job_count && (!is_member(group, index) || group->graph->jobs[index].need_count > 0)) {
        index++;
    }
    return group->graph->jobs[index < group->graph->job_count ? index : group->own].name;
}

/** All that starts one of the group's jobs, its schedules aside. */
static naula_ci_job starts_of(const job_group *group) {
    naula_ci_job all = {.name = name_of(group)};
    for (size_t index = group->own; index < group->graph->job_count; index++) {
        const naula_ci_job *job = &group->graph->jobs[index];
        if (is_member(group, index)) {
            all.push_default |= job->push_default;
            all.push_development |= job->push_development;
            all.push_any |= job->push_any;
            all.pull |= job->pull;
            all.tag |= job->tag;
            all.manual |= job->manual;
            all.writes |= job->writes;
        }
    }
    return all;
}

static int is_earlier_schedule(const job_group *group, size_t before) {
    for (size_t index = group->own; index < before; index++) {
        const char *schedule = group->graph->jobs[index].schedule;
        if (is_member(group, index) && schedule != NULL && strcmp(schedule, group->graph->jobs[before].schedule) == 0) {
            return 1;
        }
    }
    return 0;
}

static void append_schedules(growing_text *text, const job_group *group) {
    int is_first = 1;
    for (size_t index = group->own; index < group->graph->job_count; index++) {
        const char *schedule = group->graph->jobs[index].schedule;
        if (is_member(group, index) && schedule != NULL && !is_earlier_schedule(group, index)) {
            append(text, "%s    - cron: '%s'\n", is_first ? "  schedule:\n" : "", schedule);
            is_first = 0;
        }
    }
}

static void append_triggers(growing_text *text, const job_group *group) {
    const naula_ci_job starts = starts_of(group);
    const naula_ci_job *job = &starts;
    append(text, "on:\n");
    append_push_trigger(text, job);
    if (job->pull) {
        append(text, "  pull_request:\n");
    }
    append_schedules(text, group);
    if (job->manual) {
        append(text, "  workflow_dispatch:\n");
    }
}

/** `on` takes no expression, so a push to any branch starts the file and only the default branch's starts the job. */
static void append_branch_condition(growing_text *text, const naula_ci_job *job) {
    if (!job->push_default) {
        return;
    }
    append(text, "    if: >-\n      github.event_name != 'push' ||\n");
    if (job->push_development) {
        append(text, "      github.ref == 'refs/heads/development' ||\n");
    }
    if (job->tag) {
        append(text, "      github.ref_type == 'tag' ||\n");
    }
    append(text, "      github.ref == format('refs/heads/{0}', github.event.repository.default_branch)\n");
}

#define ON_DEFAULT "github.ref == format('refs/heads/{0}', github.event.repository.default_branch)"

static void append_start(growing_text *text, int *is_first, const char *condition, const char *value) {
    append(text, "%s(", *is_first ? "    if: >-\n      " : " ||\n      ");
    append(text, condition, value);
    append(text, ")");
    *is_first = 0;
}

/** What starts this job of a file whose other jobs may start on more. */
static void append_own_starts(growing_text *text, const naula_ci_job *job) {
    int is_first = 1;
    if (job->push_any) {
        append_start(text, &is_first, "github.event_name == 'push' && github.ref_type == 'branch'", NULL);
    }
    if (job->push_default) {
        append_start(text, &is_first, "github.event_name == 'push' && " ON_DEFAULT, NULL);
    }
    if (job->push_development) {
        append_start(text, &is_first, "github.event_name == 'push' && github.ref == 'refs/heads/development'", NULL);
    }
    if (job->tag) {
        append_start(text, &is_first, "github.event_name == 'push' && github.ref_type == 'tag'", NULL);
    }
    if (job->pull) {
        append_start(text, &is_first, "github.event_name == 'pull_request'", NULL);
    }
    if (job->schedule != NULL) {
        append_start(text, &is_first, "github.event_name == 'schedule' && github.event.schedule == '%s'", job->schedule);
    }
    if (job->manual) {
        append_start(text, &is_first, "github.event_name == 'workflow_dispatch'", NULL);
    }
    append(text, "\n");
}

/** A needed job that writes has done so only once its commit job ended. */
static void append_needs(growing_text *text, const naula_ci_graph *graph, const naula_ci_job *job) {
    for (size_t index = 0; index < job->need_count; index++) {
        append(text, "%s'%s%s'", index == 0 ? "    needs: [" : ", ", job->needs[index],
               find_job(graph, job->needs[index])->writes ? COMMIT_ENDING : "");
    }
    append(text, job->need_count > 0 ? "]\n" : "");
}

/** A scheduled run may name no repository in its event, and its ref is the default branch. */
static void append_checkout(growing_text *text, int is_default_branch, int has_history) {
    append(text, "    steps:\n      - uses: " CHECKOUT "\n        with:\n%s", has_history ? "          fetch-depth: 0\n" : "");
    if (is_default_branch) {
        append(text, "          ref: ${{ github.event.repository.default_branch || github.ref }}\n");
    }
    append(text, "          persist-credentials: false\n");
}

/**
 * naula and its sibling are asked for by number, which stays when they move, and naula's commit has to stand on its development
 * branch: GitHub serves the commit of a stranger's pull request from the same address. Only gh is given the job's token, in
 * the first step, which ends before anything is built or run.
 *
 * @implNote On Windows jq ends its lines with a carriage return, and only a folder named for the build type holds the program
 * where the generator builds several.
 */
static void append_naula(growing_text *text, const char *commit) {
    append(text, "      - name: Fetch naula\n        env:\n          TOKEN: ${{ github.token }}\n"
                 "          NAULA_COMMIT: '%s'\n", commit);
    append(text, "        run: |\n"
                 "          token=$TOKEN\n"
                 "          unset TOKEN\n"
                 "          ask() { GH_TOKEN=$token gh api \"repositories/$1\" --jq \"$2\"; }\n"
                 "          read_json() { jq \"$@\" | tr -d '\\r'; }\n"
                 "          fetch() {\n"
                 "            git init -q \"$1\"\n"
                 "            git -C \"$1\" fetch -q --depth 1 --end-of-options \"$2\" \"$3\"\n"
                 "            git -C \"$1\" checkout -q --detach FETCH_HEAD\n"
                 "            [ \"$(git -C \"$1\" rev-parse HEAD)\" = \"$3\" ]\n"
                 "          }\n"
                 "          naula=\"$RUNNER_TEMP/naula\"\n"
                 "          url=$(ask " NAULA_NUMBER " .clone_url)\n"
                 "          fetch \"$naula\" \"$url\" \"$NAULA_COMMIT\"\n"
                 "          missing=$(ask \"" NAULA_NUMBER "/compare/$NAULA_COMMIT...development\" .behind_by)\n"
                 "          [ \"$missing\" = 0 ] || { echo \"$NAULA_COMMIT is not on naula's development branch\"; exit 1; }\n"
                 "          pin=$(read_json -ce '.dependencies[] | select(.path == \"siblings/download\")' \"$naula/repo.json\")\n"
                 "          number=$(read_json -er 'first(.at[] | .number? // . | strings | select(startswith(\"github:\"))) | ltrimstr(\"github:\")' <<< \"$pin\")\n"
                 "          url=$(ask \"$number\" .clone_url)\n"
                 "          commit=$(read_json -er .commit <<< \"$pin\")\n"
                 "          fetch \"$naula/siblings/download\" \"$url\" \"$commit\"\n");
    append(text, "      - name: Build naula\n        run: |\n"
                 "          naula=\"${RUNNER_TEMP//\\\\//}/naula\"\n"
                 "          cmake -S \"$naula\" -B \"$naula/build\" -DCMAKE_BUILD_TYPE=Release -DNAULA_TESTS=OFF \\\n"
                 "            -DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE=\"$naula/build/bin\"\n"
                 "          cmake --build \"$naula/build\" --config Release -j \"$(getconf _NPROCESSORS_ONLN)\"\n");
}


static void append_machines(growing_text *text, const naula_ci_job *job) {
    if (job->system_count < 2) {
        append(text, "    runs-on: %s\n", runner_of(job->system_count == 0 ? "linux-x64" : job->systems[0]));
        return;
    }
    append(text, "    name: '%s (${{ matrix.system }})'\n    strategy:\n      fail-fast: false\n      matrix:\n        include:\n",
           job->name);
    for (size_t index = 0; index < job->system_count; index++) {
        append(text, "          - system: '%s'\n            runner: '%s'\n", job->systems[index],
               runner_of(job->systems[index]));
    }
    append(text, "    runs-on: ${{ matrix.runner }}\n");
}

/**
 * naula asks git for its login, and git gets it here from the step's environment alone: nothing of the repo runs in such a
 * step, and where the variable is gone, in every later one, git is answered with none.
 */
#define LOGIN                                                                                                           \
    "          answer='!f() { test \"$1\" != get || test -z \"$TOKEN\" || "                                                \
    "printf \"username=x-access-token\\npassword=%%s\\n\" \"$TOKEN\"; }; f'\n"                                            \
    "          git config --global \"credential.$GITHUB_SERVER_URL.helper\" \"$answer\"\n"

/**
 * Before anything the repo brings is run or believed: a command changed by hand in a made file stands in no review of
 * ci.json. Where a job uses a shared workflow this is also where its home is asked, so the job itself asks none.
 */
static void append_check(growing_text *text, const naula_ci_graph *graph) {
    int asks = 0;
    for (size_t index = 0; index < graph->job_count; index++) {
        asks = asks || graph->jobs[index].asks_a_home;
    }
    append(text, "      - name: Check the made files\n");
    if (asks) {
        append(text, "        env:\n          TOKEN: ${{ github.token }}\n        run: |\n" LOGIN
                     "          \"$RUNNER_TEMP/naula/build/bin/naula\" ci check\n");
    } else {
        append(text, "        run: '\"$RUNNER_TEMP/naula/build/bin/naula\" ci check'\n");
    }
}

static void append_fetch(growing_text *text, const char *job) {
    append(text, "      - name: Place the dependencies\n        env:\n          TOKEN: ${{ github.token }}\n"
                 "        run: |\n" LOGIN "          \"$RUNNER_TEMP/naula/build/bin/naula\" ci fetch %s\n", job);
}

static void append_change_check(growing_text *text) {
    append(text, "      - name: Check the change\n        env:\n"
                 "          TOKEN: ${{ github.token }}\n"
                 "          PLACE: github:${{ github.repository_id }}\n"
                 "          PUSHED_REF: ${{ github.ref }}\n"
                 "          PREVIOUS: ${{ github.event.pull_request.base.sha || github.event.before }}\n"
                 "        run: |\n"
                 LOGIN
                 "          previous=()\n"
                 "          [ -z \"$PREVIOUS\" ] || previous=(--previous \"$PREVIOUS\")\n"
                 "          \"$RUNNER_TEMP/naula/build/bin/naula\" check --home \"$PLACE\" --ref \"$PUSHED_REF\" \"${previous[@]}\"\n");
}

static void append_right_to_mark(growing_text *text, const naula_ci_job *job) {
    append(text, "%s", job->mark_count > 0 ? "      statuses: write\n" : "");
}

/** A naula that pushes, as the person who started the run. */
static void append_push(growing_text *text, const char *title, const char *action, const naula_ci_job *pushing,
                        const char *folder) {
    append(text, "      - name: %s\n        env:\n"
                 "          NAULA_CI_USER: x-access-token\n"
                 "          NAULA_CI_TOKEN: ${{ github.token }}\n"
                 "%s"
                 "          NAULA_CI_COMMITTER: github-actions[bot] <41898282+github-actions[bot]@users.noreply.github.com>\n"
                 "        run: |\n"
                 "          mail=\"$GITHUB_ACTOR_ID+$GITHUB_ACTOR@users.noreply.${GITHUB_SERVER_URL#https://}\"\n"
                 "          export NAULA_CI_AUTHOR=\"$GITHUB_ACTOR <$mail>\"\n"
                 "          \"$RUNNER_TEMP/naula/build/bin/naula\" ci %s %s --files \"$RUNNER_TEMP%s\"\n",
           title, pushing->mark_count > 0 ? "          NAULA_CI_PLACE: github:${{ github.repository_id }}\n" : "", action,
           pushing->name, folder);
}

static int is_asked_before(const naula_ci_job *const *parts, size_t part, const char *setting) {
    for (size_t index = 0; index < part; index++) {
        for (size_t other = 0; other < parts[index]->setting_count; other++) {
            if (strcmp(parts[index]->settings[other], setting) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

/** The job and, where it writes, those that run on what it wrote; the caller releases the list. */
static const naula_ci_job **parts_of(const naula_ci_graph *graph, const naula_ci_job *job, size_t *count) {
    *count = 1 + (job->writes ? job->mark_count : 0);
    const naula_ci_job **parts = naula_memory_allocate(*count * sizeof *parts);
    for (size_t index = 0; parts != NULL && index < *count; index++) {
        parts[index] = index == 0 ? job : find_job(graph, job->marks[index - 1]);
    }
    return parts;
}

/** The token of a job has the rights append_job gives it, which are to read where it does not promote. */
static void append_run_variables(growing_text *text, const naula_ci_graph *graph, const naula_ci_job *job) {
    size_t count = 0;
    const naula_ci_job **parts = parts_of(graph, job, &count);
    int has_login = 0;
    int has_any = 0;
    if (parts == NULL) {
        text->is_whole = 0;
        return;
    }
    for (size_t index = 0; index < count; index++) {
        has_login = has_login || parts[index]->reads_with_login;
        has_any = has_any || parts[index]->reads_with_login || parts[index]->setting_count > 0;
    }
    append(text, "%s%s", has_any ? "        env:\n" : "", has_login ? "          NAULA_CI_LOGIN: ${{ github.token }}\n" : "");
    for (size_t index = 0; index < count; index++) {
        for (size_t asked = 0; asked < parts[index]->setting_count; asked++) {
            const char *setting = parts[index]->settings[asked];
            if (!is_asked_before(parts, index, setting)) {
                append(text, "          NAULA_SETTING_%s: ${{ vars.%s }}\n", setting, setting);
            }
        }
    }
    naula_memory_release(parts);
}

static void append_job(growing_text *text, const job_group *group, const naula_ci_job *job) {
    append(text, "  '%s':\n", job->name);
    append_needs(text, group->graph, job);
    if (group->count == 1) {
        append_branch_condition(text, job);
    } else {
        append_own_starts(text, job);
    }
    append_machines(text, job);
    if (job->minutes > 0) {
        append(text, "    timeout-minutes: %d\n", job->minutes + MINUTES_AROUND_THE_COMMANDS);
    }
    append(text, "    permissions:\n      contents: %s\n", job->promotes ? "write" : "read");
    if (job->promotes) {
        append_right_to_mark(text, job);
    }
    append_checkout(text, job->writes, job->has_history);
    append_naula(text, group->graph->naula);
    append_check(text, group->graph);
    if (job->checks) {
        append_change_check(text);
        return;
    }
    if (job->promotes) {
        append_push(text, "Promote the commit", "promote", job, "");
        return;
    }
    if (job->fetches) {
        append_fetch(text, job->name);
    }
    append(text, "      - name: Run the job\n");
    if (job->minutes > 0) {
        append(text, "        timeout-minutes: %d\n", job->minutes);
    }
    append_run_variables(text, group->graph, job);
    append(text, "        run: '\"$RUNNER_TEMP/naula/build/bin/naula\" ci run %s%s%s'\n", job->name,
           job->fetches || job->asks_a_home ? " --offline" : "", job->writes ? " --files \"$RUNNER_TEMP/files\"" : "");
    if (job->writes) {
        append(text, "      - uses: " UPLOAD_ARTIFACT "\n        with:\n          name: '%s'\n"
                     "          path: ${{ runner.temp }}/files\n"
                     "          include-hidden-files: true\n"
                     "          if-no-files-found: error\n"
                     "          retention-days: 1\n", job->name);
    }
}

/** It builds naula again, since what the first job hands on is as little to be trusted as the programs it ran. */
static void append_commit_job(growing_text *text, const naula_ci_graph *graph, const naula_ci_job *job) {
    append(text, "  '%s" COMMIT_ENDING "':\n    needs: '%s'\n", job->name, job->name);
    append(text, "    runs-on: ubuntu-24.04\n    timeout-minutes: 15\n    permissions:\n      contents: write\n");
    append_right_to_mark(text, job);
    append_checkout(text, 1, 0);
    append_naula(text, graph->naula);
    append_check(text, graph);
    append(text, "      - uses: " DOWNLOAD_ARTIFACT "\n        with:\n          name: '%s'\n"
                 "          path: ${{ runner.temp }}/files\n", job->name);
    append_push(text, "Commit the files", "commit", job, "/files");
}

static naula_status write_file(const job_group *group, naula_ci_file *file) {
    growing_text path = {NULL, 0, 1};
    growing_text text = {NULL, 0, 1};
    const naula_ci_job starts = starts_of(group);
    append(&path, FOLDER "naula-%s.yml", starts.name);
    append(&text, "# Written by naula ci write from ci.json and the workflows beside it. Change those, not this file.\nname: '%s'\n", starts.name);
    append_triggers(&text, group);
    if (starts.writes) {
        append(&text, "concurrency:\n  group: naula-%s-${{ github.ref }}\n  cancel-in-progress: false\n", starts.name);
    }
    append(&text, "permissions: {}\ndefaults:\n  run:\n    shell: bash\njobs:\n");
    for (size_t index = group->own; index < group->graph->job_count; index++) {
        const naula_ci_job *job = &group->graph->jobs[index];
        if (is_member(group, index)) {
            append_job(&text, group, job);
        }
        if (is_member(group, index) && job->writes) {
            append_commit_job(&text, group->graph, job);
        }
    }
    file->path = path.bytes;
    file->bytes = text.bytes;
    file->length = text.length;
    return path.is_whole && text.is_whole ? NAULA_OK : NAULA_OUT_OF_MEMORY;
}

/** Gives the jobs of both files the earlier of their two first jobs. */
static void join_files(size_t *first, size_t count, size_t one, size_t other) {
    size_t kept = first[one] < first[other] ? first[one] : first[other];
    size_t left = first[one] < first[other] ? first[other] : first[one];
    for (size_t index = 0; kept != left && index < count; index++) {
        first[index] = first[index] == left ? kept : first[index];
    }
}

static void group_jobs(const naula_ci_graph *graph, size_t *first) {
    for (size_t index = 0; index < graph->job_count; index++) {
        first[index] = index;
    }
    for (size_t index = 0; index < graph->job_count; index++) {
        const naula_ci_job *job = &graph->jobs[index];
        for (size_t need = 0; need < job->need_count; need++) {
            join_files(first, graph->job_count, index, (size_t)(find_job(graph, job->needs[need]) - graph->jobs));
        }
    }
}

static naula_status write_files(const naula_ci_graph *graph, const size_t *first, naula_ci_file *files, size_t *count) {
    naula_status status = NAULA_OK;
    for (size_t own = 0; status == NAULA_OK && own < graph->job_count; own++) {
        job_group group = {graph, first, own, 0};
        for (size_t index = 0; index < graph->job_count; index++) {
            group.count += is_member(&group, index) ? 1 : 0;
        }
        if (group.count > 0) {
            status = write_file(&group, &files[(*count)++]);
        }
    }
    return status;
}

static naula_status check_graph(const naula_ci_graph *graph, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->job_count; index++) {
        status = check_texts(graph, &graph->jobs[index], refusal);
    }
    return status;
}

naula_status naula_github_ci_files(const naula_ci_graph *graph, naula_ci_file **out, size_t *count,
                                   naula_refusal *refusal) {
    *out = NULL;
    *count = 0;
    naula_status status = check_graph(graph, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t *first = naula_memory_allocate((graph->job_count + 1) * sizeof *first);
    naula_ci_file *files = naula_memory_allocate((graph->job_count + 1) * sizeof *files);
    size_t made = 0;
    if (first == NULL || files == NULL) {
        naula_memory_release(first);
        naula_memory_release(files);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(files, 0, (graph->job_count + 1) * sizeof *files);
    group_jobs(graph, first);
    status = write_files(graph, first, files, &made);
    naula_memory_release(first);
    if (status != NAULA_OK) {
        naula_ci_file_list_release(files, made);
        return status;
    }
    *out = files;
    *count = made;
    return NAULA_OK;
}
