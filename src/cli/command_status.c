#include <string.h>

#include "cli.h"
#include "disk.h"
#include "layout_apply_internal.h"
#include "naula/memory.h"
#include "status_internal.h"
#include "status_print.h"
#include "sync_internal.h"

/** The real folder `path` names, every link on the way followed, so what lies beneath it is told by its path alone. */
static naula_status open_folder(const char *path, char **folder, naula_refusal *refusal) {
    unsigned long error = 0;
    char *absolute = cli_absolute_path(path);
    naula_status status = absolute == NULL ? NAULA_OUT_OF_MEMORY : disk_real_folder(absolute, folder, &error);
    if (status == NAULA_NOT_FOUND || status == NAULA_REFUSED) {
        naula_refuse(refusal, "no-such-folder", "name a folder that exists", "%s is not a folder naula can read",
                     absolute);
        status = NAULA_REFUSED;
    }
    naula_memory_release(absolute);
#if defined(_WIN32)
    for (char *cursor = status == NAULA_OK ? *folder : NULL; cursor != NULL && *cursor != '\0'; cursor++) {
        *cursor = *cursor == '\\' ? '/' : *cursor;
    }
#endif
    return status;
}

naula_status status_open_root(const cli_arguments *arguments, char **root, naula_refusal *refusal) {
    if (arguments->root != NULL) {
        return open_folder(arguments->root, root, refusal);
    }
    char *here = cli_absolute_path(".");
    char *above = NULL;
    naula_status status = here == NULL ? NAULA_OUT_OF_MEMORY : sync_find_root_file_above(here, &above);
    if (status == NAULA_OK || status == NAULA_NOT_FOUND) {
        status = open_folder(above == NULL ? here : above, root, refusal);
    }
    naula_memory_release(above);
    naula_memory_release(here);
    return status;
}

static naula_status find_below(const cli_arguments *arguments, const char *root, char **below, naula_refusal *refusal) {
    if (arguments->positional_count == 0) {
        *below = naula_memory_duplicate_text(root);
        return *below == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_status status = open_folder(arguments->positional[0], below, refusal);
    if (status == NAULA_OK && !apply_same_path(root, *below) && apply_below(root, *below) == NULL) {
        naula_refuse(refusal, "folder-outside-root", "name a folder beneath it, or pass --root",
                     "%s does not lie beneath the root %s", *below, root);
        status = NAULA_REFUSED;
    }
    return status;
}

int cli_command_status(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("status", count, values, CLI_ALLOW_ROOT | CLI_ALLOW_ALL | CLI_ALLOW_JSON, 0, 1,
                             &arguments)) {
        return CLI_USAGE;
    }
    naula_refusal refusal = cli_fresh_refusal();
    char *root = NULL;
    char *below = NULL;
    status_scan scan;
    status_answer answer;
    memset(&scan, 0, sizeof scan);
    memset(&answer, 0, sizeof answer);
    naula_status status = status_open_root(&arguments, &root, &refusal);
    if (status == NAULA_OK) {
        status = find_below(&arguments, root, &below, &refusal);
    }
    if (status == NAULA_OK) {
        status = status_scan_root(root, below, arguments.all, &scan, &refusal);
    }
    if (status == NAULA_OK) {
        status = status_judge(&scan, arguments.all, &answer);
    }
    if (status == NAULA_OK && arguments.json) {
        status = status_print_json(&answer, root);
    } else if (status == NAULA_OK) {
        status_print_text(&answer, below, arguments.all);
    }
    status_answer_release(&answer);
    status_scan_release(&scan);
    naula_memory_release(below);
    naula_memory_release(root);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
