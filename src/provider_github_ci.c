#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "provider_github_internal.h"

#define FOLDER ".github/workflows/"
#define JOB_NAME_LIMIT 64
#define COMMIT_ENDING "-commit"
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
    return NAULA_OK;
}

static int is_commit_job_of(const char *name, const naula_ci_job *job) {
    size_t length = strlen(job->name);
    return job->writes && strncmp(name, job->name, length) == 0 && strcmp(name + length, COMMIT_ENDING) == 0;
}

static naula_status check_job(const naula_ci_graph *graph, const naula_ci_job *job, naula_refusal *refusal) {
    naula_status status = check_texts(graph, job, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t index = 0; index < graph->job_count; index++) {
        if (is_commit_job_of(graph->jobs[index].name, job)) {
            naula_refuse(refusal, "ci-job-name-taken", "give one of the two another name",
                         "the job that commits what %s writes is named %s, as another job of ci.json is", job->name,
                         graph->jobs[index].name);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static void append_push(growing_text *text, const naula_ci_job *job) {
    if (!job->push_default && !job->push_development && !job->tag) {
        return;
    }
    append(text, "  push:\n");
    if (job->push_default) {
        append(text, "    branches: ['**']\n");
    } else if (job->push_development) {
        append(text, "    branches: [development]\n");
    }
    if (job->tag) {
        append(text, "    tags: ['**']\n");
    }
}

static void append_triggers(growing_text *text, const naula_ci_job *job) {
    append(text, "on:\n");
    append_push(text, job);
    if (job->pull) {
        append(text, "  pull_request:\n");
    }
    if (job->schedule != NULL) {
        append(text, "  schedule:\n    - cron: '%s'\n", job->schedule);
    }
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

/** A scheduled run may name no repository in its event, and its ref is the default branch. */
static void append_checkout(growing_text *text, int is_default_branch) {
    append(text, "    steps:\n      - uses: " CHECKOUT "\n        with:\n");
    if (is_default_branch) {
        append(text, "          ref: ${{ github.event.repository.default_branch || github.ref }}\n");
    }
    append(text, "          persist-credentials: false\n");
}

/**
 * naula and download are asked for by their numbers, which stay when a repo moves, and held to their commits. Only the first
 * step is given the job's token, to ask, and it ends before anything is built or run.
 */
static void append_naula(growing_text *text, const char *commit) {
    append(text, "      - name: Fetch naula\n        env:\n          GH_TOKEN: ${{ github.token }}\n"
                 "          NAULA_COMMIT: '%s'\n", commit);
    append(text, "        run: |\n"
                 "          fetch() {\n"
                 "            url=$(gh api \"repositories/$2\" --jq .clone_url)\n"
                 "            git init -q \"$1\"\n"
                 "            git -C \"$1\" fetch -q --depth 1 --end-of-options \"$url\" \"$3\"\n"
                 "            git -C \"$1\" checkout -q --detach FETCH_HEAD\n"
                 "            [ \"$(git -C \"$1\" rev-parse HEAD)\" = \"$3\" ]\n"
                 "          }\n"
                 "          naula=\"$RUNNER_TEMP/naula\"\n"
                 "          fetch \"$naula\" " NAULA_NUMBER " \"$NAULA_COMMIT\"\n"
                 "          pin=$(jq -ce '.dependencies[] | select(.path == \"siblings/download\")' \"$naula/repo.json\")\n"
                 "          number=$(jq -er '.at[] | select(startswith(\"github:\")) | ltrimstr(\"github:\")' <<< \"$pin\")\n"
                 "          fetch \"$naula/siblings/download\" \"$number\" \"$(jq -er .commit <<< \"$pin\")\"\n");
    append(text, "      - name: Build naula\n        run: |\n"
                 "          cmake -S \"$RUNNER_TEMP/naula\" -B \"$RUNNER_TEMP/naula/build\" -DCMAKE_BUILD_TYPE=Release -DNAULA_TESTS=OFF\n"
                 "          cmake --build \"$RUNNER_TEMP/naula/build\" -j \"$(nproc)\"\n");
}

static void append_job(growing_text *text, const naula_ci_graph *graph, const naula_ci_job *job) {
    append(text, "  '%s':\n", job->name);
    append_branch_condition(text, job);
    append(text, "    runs-on: ubuntu-24.04\n    permissions:\n      contents: read\n");
    append_checkout(text, job->writes);
    append_naula(text, graph->naula);
    append(text, "      - name: Run the job\n        run: '\"$RUNNER_TEMP/naula/build/bin/naula\" ci run %s%s'\n", job->name,
           job->writes ? " --files \"$RUNNER_TEMP/files\"" : "");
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
    append_checkout(text, 1);
    append_naula(text, graph->naula);
    append(text, "      - uses: " DOWNLOAD_ARTIFACT "\n        with:\n          name: '%s'\n"
                 "          path: ${{ runner.temp }}/files\n", job->name);
    append(text, "      - name: Commit the files\n        env:\n"
                 "          NAULA_CI_USER: x-access-token\n"
                 "          NAULA_CI_TOKEN: ${{ github.token }}\n"
                 "          NAULA_CI_COMMITTER: github-actions[bot] <41898282+github-actions[bot]@users.noreply.github.com>\n"
                 "        run: |\n"
                 "          mail=\"$GITHUB_ACTOR_ID+$GITHUB_ACTOR@users.noreply.${GITHUB_SERVER_URL#https://}\"\n"
                 "          export NAULA_CI_AUTHOR=\"$GITHUB_ACTOR <$mail>\"\n"
                 "          \"$RUNNER_TEMP/naula/build/bin/naula\" ci commit %s --files \"$RUNNER_TEMP/files\"\n", job->name);
}

static naula_status write_file(const naula_ci_graph *graph, const naula_ci_job *job, naula_ci_file *file) {
    growing_text path = {NULL, 0, 1};
    growing_text text = {NULL, 0, 1};
    append(&path, FOLDER "naula-%s.yml", job->name);
    append(&text, "# Written by naula ci write from ci.json. Change that file, not this one.\nname: '%s'\n", job->name);
    append_triggers(&text, job);
    append(&text, "permissions: {}\ndefaults:\n  run:\n    shell: bash\njobs:\n");
    append_job(&text, graph, job);
    if (job->writes) {
        append_commit_job(&text, graph, job);
    }
    file->path = path.bytes;
    file->bytes = text.bytes;
    file->length = text.length;
    return path.is_whole && text.is_whole ? NAULA_OK : NAULA_OUT_OF_MEMORY;
}

naula_status naula_github_ci_files(const naula_ci_graph *graph, naula_ci_file **out, size_t *count,
                                   naula_refusal *refusal) {
    *out = NULL;
    *count = 0;
    naula_ci_file *files = naula_memory_allocate((graph->job_count + 1) * sizeof *files);
    if (files == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(files, 0, (graph->job_count + 1) * sizeof *files);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < graph->job_count; index++) {
        status = check_job(graph, &graph->jobs[index], refusal);
        if (status == NAULA_OK) {
            status = write_file(graph, &graph->jobs[index], &files[index]);
        }
    }
    if (status != NAULA_OK) {
        naula_ci_file_list_release(files, graph->job_count);
        return status;
    }
    *out = files;
    *count = graph->job_count;
    return NAULA_OK;
}
