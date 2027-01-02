#include "ci_tool_place.h"

#include <stdio.h>
#include <string.h>

#include "ci_command.h"
#include "ci_tool_pins.h"
#include "cli.h"
#include "disk.h"
#include "download/file.h"
#include "naula/memory.h"
#include "naula/run.h"

#define IDLE_MILLISECONDS 60000
#define LARGEST_ARCHIVE (1024ull * 1024 * 1024)
#define FETCH_ATTEMPTS 3
#define FETCH_PAUSE_MILLISECONDS 2000
#define MOVE_ATTEMPTS 50
#define MOVE_PAUSE_MILLISECONDS 100
#define LONGEST_TAR_WORDS 600

#if defined(_WIN32)
#define PATH_SEPARATOR ";"
#else
#define PATH_SEPARATOR ":"
#endif

typedef struct tool_home {
    const char *tool;
    const char *variable;
} tool_home;

/** The tools other programs find by a variable, which names the folder that holds the one of their programs. */
static const tool_home HOMES[] = {{"jdk", "JAVA_HOME"}};

/** Where one tool is put: below `root`, unpacked and checked in `work`, which is this process's own, and then moved to `name`. */
typedef struct placing {
    const ci_tool_pin *pin;
    const char *root;
    char *name;
    char *work;
} placing;

static naula_status refuse_unwritable(const char *what, const char *path, unsigned long error, naula_refusal *refusal) {
    char reason[300];
    disk_error_text(error, reason, sizeof reason);
    naula_refuse_on_one_line(refusal, "ci-tool-unwritable", "check that naula may write its cache folder, or name one in NAULA_CACHE",
                             "cannot %s %s: %s", what, path, reason);
    return NAULA_REFUSED;
}

static naula_status refuse_answer(const ci_tool_pin *pin, const download_answer *answer, naula_refusal *refusal) {
    if (answer->outcome == DOWNLOAD_OUT_OF_MEMORY) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (answer->outcome == DOWNLOAD_HASH_MISMATCH) {
        naula_refuse_on_one_line(refusal, "ci-tool-not-the-pinned", "do not use what is there; find out who changed it",
                                 "%s serves %s and naula pins %s", pin->url, answer->sha256, pin->sha256);
    } else if (answer->outcome == DOWNLOAD_STATUS) {
        naula_refuse_on_one_line(refusal, "ci-tool-unfetched", DOWNLOAD_PUBLISHED_FIX, "%s answered %ld", pin->url,
                                 answer->status);
    } else {
        naula_refuse_on_one_line(refusal, "ci-tool-unfetched", answer->fix == NULL ? DOWNLOAD_NETWORK_FIX : answer->fix,
                                 "%s was not fetched whole: %s", pin->url,
                                 answer->detail[0] == '\0' ? "the connection ended" : answer->detail);
    }
    return NAULA_REFUSED;
}

static int may_pass(const download_answer *answer) {
    return answer->outcome == DOWNLOAD_CUT_OFF || (answer->outcome == DOWNLOAD_STATUS && answer->status >= 500);
}

static naula_status fetch_archive(const ci_tool_pin *pin, const char *archive, naula_refusal *refusal) {
    download_request request;
    download_answer answer;
    memset(&request, 0, sizeof request);
    request.size = sizeof request;
    request.url = pin->url;
    request.idle_milliseconds = IDLE_MILLISECONDS;
    request.limited = 1;
    request.byte_limit = LARGEST_ARCHIVE;
    naula_status status = NAULA_REFUSED;
    int is_over = 0;
    for (int attempt = 1; !is_over; attempt++) {
        memset(&answer, 0, sizeof answer);
        answer.size = sizeof answer;
        download_fetch_into_file(&request, archive, pin->sha256, &answer);
        is_over = !may_pass(&answer) || attempt == FETCH_ATTEMPTS;
        status = answer.outcome == DOWNLOAD_RECEIVED ? NAULA_OK : refuse_answer(pin, &answer, refusal);
        download_answer_release(&answer);
        if (!is_over) {
            cli_pause_milliseconds(FETCH_PAUSE_MILLISECONDS);
        }
    }
    return status;
}

static naula_status refuse_archive(const ci_tool_pin *pin, const char *reason, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-tool-not-unpacked", "check that the disk has room and that the system's tar runs",
                             "the archive of %s %s: %.*s", pin->tool, pin->version, LONGEST_TAR_WORDS, reason);
    return NAULA_REFUSED;
}

/** @implNote With `-o` tar gives the files to the user it runs as, where root would get the ids the vendor packed them with. */
static naula_status unpack(const ci_tool_pin *pin, const char *archive, const char *folder, naula_refusal *refusal) {
    char *tar = cli_system_tar();
    const char *arguments[] = {tar, "-x", "-o", "-f", archive, "-C", folder, NULL};
    naula_run_result result;
    if (tar == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = naula_run(arguments, NULL, NULL, &result, refusal);
    if (status == NAULA_OK) {
        status = result.exit_code == 0 ? NAULA_OK : refuse_archive(pin, result.error, refusal);
        naula_run_result_release(&result);
    }
    naula_memory_release(tar);
    return status;
}

static naula_status check_programs(const ci_tool_pin *pin, const char *folder, naula_refusal *refusal) {
    char *programs = cli_join(folder, pin->folder);
    naula_status status = programs == NULL          ? NAULA_OUT_OF_MEMORY
                          : cli_is_folder(programs) ? NAULA_OK
                                                    : refuse_archive(pin, "it has no folder of its programs", refusal);
    naula_memory_release(programs);
    return status;
}

static naula_status fetch_and_unpack(const placing *tool, const char *folder, naula_refusal *refusal) {
    char *archive = cli_format("%s/%s/archive", tool->root, tool->work);
    naula_status status = archive == NULL ? NAULA_OUT_OF_MEMORY : fetch_archive(tool->pin, archive, refusal);
    if (status == NAULA_OK) {
        status = cli_make_folders(folder, refusal);
    }
    if (status == NAULA_OK) {
        status = unpack(tool->pin, archive, folder, refusal);
    }
    naula_memory_release(archive);
    return status == NAULA_OK ? check_programs(tool->pin, folder, refusal) : status;
}

/**
 * Gives the unpacked tool its name in one step, so a folder of that name is always whole. One another process put there
 * first is the same.
 *
 * @implNote On Windows a virus scanner still holds files just written, for as long as it reads them.
 */
static naula_status put_in_place(const placing *tool, const char *unpacked, const char *placed, naula_refusal *refusal) {
    unsigned long error = 0;
    for (int attempt = 1;; attempt++) {
        int held = 0;
        naula_status status = disk_move(tool->root, unpacked, tool->name, DISK_FOR_NAULA_FILE, &held, &error);
        if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (cli_is_folder(placed)) {
            return NAULA_OK;
        }
        if (!held || attempt == MOVE_ATTEMPTS) {
            return refuse_unwritable("make", placed, error, refusal);
        }
        cli_pause_milliseconds(MOVE_PAUSE_MILLISECONDS);
    }
}

static naula_status place_new(const placing *tool, const char *placed, naula_refusal *refusal) {
    char *unpacked = cli_join(tool->work, "unpacked");
    char *folder = unpacked == NULL ? NULL : cli_join(tool->root, unpacked);
    unsigned long error = 0;
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        cli_print_plain_format(stdout, "fetch: %s %s", tool->pin->tool, tool->pin->version);
        fputs("\n", stdout);
        fflush(stdout);
        disk_tree_remove(tool->root, tool->work, &reason, &error);
        status = fetch_and_unpack(tool, folder, refusal);
    }
    if (status == NAULA_OK) {
        status = put_in_place(tool, unpacked, placed, refusal);
    }
    disk_tree_remove(tool->root, tool->work, &reason, &error);
    naula_memory_release(folder);
    naula_memory_release(unpacked);
    return status;
}

static naula_status refuse_unfetched(const ci_tool_pin *pin, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-tool-not-fetched", "run naula ci fetch with the job first, or leave --offline out",
                             "%s %s is not in the cache, and --offline fetches nothing", pin->tool, pin->version);
    return NAULA_REFUSED;
}

/** Answers the whole path of the tool's own folder. */
static naula_status place(const ci_tool_pin *pin, const char *root, int offline, char **placed, naula_refusal *refusal) {
    placing tool = {pin, root, cli_format("%s-%.16s", pin->tool, pin->sha256), NULL};
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (tool.name != NULL) {
        tool.work = cli_format("%s.%lu", tool.name, disk_process_id());
        *placed = cli_join(root, tool.name);
    }
    if (tool.work != NULL && *placed != NULL) {
        status = cli_is_folder(*placed) ? NAULA_OK
                 : offline              ? refuse_unfetched(pin, refusal)
                                        : place_new(&tool, *placed, refusal);
    }
    naula_memory_release(tool.work);
    naula_memory_release(tool.name);
    return status;
}

static void use_system_separators(char *path) {
#if defined(_WIN32)
    for (; *path != '\0'; path++) {
        *path = *path == '/' ? '\\' : *path;
    }
#else
    (void)path;
#endif
}

static naula_status add_home(const ci_tool_pin *pin, const char *programs, ci_texts *variables) {
    for (size_t index = 0; index < sizeof HOMES / sizeof HOMES[0]; index++) {
        if (strcmp(HOMES[index].tool, pin->tool) == 0) {
            int length = (int)(strlen(programs) - strlen("/bin"));
            return ci_texts_append(variables, cli_format("%s=%.*s", HOMES[index].variable, length, programs));
        }
    }
    return NAULA_OK;
}

/** Appends the folder of the tool's programs to the folders in `search`. */
static naula_status add_tool(const ci_tool_pin *pin, const char *placed, char **search, ci_texts *variables) {
    char *programs = cli_join(placed, pin->folder);
    if (programs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    use_system_separators(programs);
    char *longer = cli_format("%s%s%s", *search, (*search)[0] == '\0' ? "" : PATH_SEPARATOR, programs);
    naula_memory_release(*search);
    *search = longer;
    naula_status status = longer == NULL ? NAULA_OUT_OF_MEMORY : add_home(pin, programs, variables);
    naula_memory_release(programs);
    return status;
}

static naula_status find_pin(const char *tool, const ci_tool_pin **pin, naula_refusal *refusal) {
    const char *version = strchr(tool, '=') + 1;
    char *name = cli_format("%.*s", (int)(version - 1 - tool), tool);
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *pin = ci_tool_pin_find(name, version, ci_system_here());
    if (*pin == NULL) {
        naula_refuse_on_one_line(refusal, "ci-tool-not-here", "run the job on one of its systems, or give it another version",
                                 "naula pins no %s %s for %s", name, version, ci_system_here());
    }
    naula_memory_release(name);
    return *pin == NULL ? NAULA_REFUSED : NAULA_OK;
}

static naula_status place_each(const ci_texts *tools, const char *root, int offline, char **search, ci_texts *variables,
                               naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < tools->count; index++) {
        const ci_tool_pin *pin = NULL;
        char *placed = NULL;
        status = find_pin(tools->items[index], &pin, refusal);
        if (status == NAULA_OK) {
            status = place(pin, root, offline, &placed, refusal);
        }
        if (status == NAULA_OK) {
            status = add_tool(pin, placed, search, variables);
        }
        naula_memory_release(placed);
    }
    return status;
}

static naula_status find_root(char **root, naula_refusal *refusal) {
    char *cache = cli_cache_directory();
    if (cache == NULL) {
        naula_refuse(refusal, "no-cache-folder", "set NAULA_CACHE to a folder naula may keep its cache in",
                     "no cache folder could be found for this user");
        return NAULA_REFUSED;
    }
    *root = cli_join(cache, "tools");
    naula_memory_release(cache);
    return *root == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders(*root, refusal);
}

/** An empty folder in PATH is the one a program runs in, so none is left at its end. */
static naula_status add_search(const char *search, ci_texts *variables) {
    char *inherited = cli_environment("PATH");
    int is_alone = inherited == NULL || inherited[0] == '\0';
    naula_status status = ci_texts_append(variables, is_alone ? cli_format("PATH=%s", search)
                                                              : cli_format("PATH=%s" PATH_SEPARATOR "%s", search, inherited));
    naula_memory_release(inherited);
    return status;
}

naula_status ci_tools_place(const ci_texts *tools, int offline, ci_texts *variables, naula_refusal *refusal) {
    if (tools->count == 0) {
        return NAULA_OK;
    }
    char *root = NULL;
    char *search = naula_memory_duplicate_text("");
    naula_status status = search == NULL ? NAULA_OUT_OF_MEMORY : find_root(&root, refusal);
    if (status == NAULA_OK) {
        status = place_each(tools, root, offline, &search, variables, refusal);
    }
    if (status == NAULA_OK) {
        status = add_search(search, variables);
    }
    naula_memory_release(search);
    naula_memory_release(root);
    return status;
}
