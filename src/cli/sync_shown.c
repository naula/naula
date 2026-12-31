#include "sync_shown.h"

#include <stdio.h>
#include <string.h>

#include "naula/memory.h"

static const char *words_of(const naula_layout_step *step) {
    switch (step->kind) {
    case NAULA_MAKE_FOLDER:
        return "folder";
    case NAULA_WRITE_FILE:
        return "file";
    case NAULA_MAKE_LINK:
        return "link";
    case NAULA_MOVE_CHECKOUT:
        return "move";
    case NAULA_REMOVE_LINK:
        return "unlink";
    case NAULA_REMOVE_FILE:
        return "remove";
    case NAULA_REMOVE_FOLDER:
        return "remove the empty folder";
    default:
        return NULL;
    }
}

char *sync_step_text(const naula_layout_step *step) {
    const char *words = words_of(step);
    int leads_on = step->kind == NAULA_MAKE_LINK || step->kind == NAULA_MOVE_CHECKOUT;
    return words == NULL ? NULL
                         : cli_format("%s %s%s%s", words, step->path, leads_on ? " -> " : "",
                                      leads_on ? step->target : "");
}

static int holds(const cli_paths *lines, const char *line) {
    for (size_t index = 0; index < lines->count; index++) {
        if (strcmp(lines->items[index], line) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status refuse_change(naula_refusal *refusal) {
    naula_refuse(refusal, "changed-since-shown", "run it again, and it shows what it would do now",
                 "a host or the disk changed after the run said what it would do; nothing it did not say was done");
    return NAULA_REFUSED;
}

/** Says each of `lines` that `others` lacks after `words`, and how many there were. */
static size_t say_missing(const char *words, const cli_paths *lines, const cli_paths *others) {
    size_t count = 0;
    for (size_t index = 0; index < lines->count; index++) {
        if (!holds(others, lines->items[index])) {
            cli_print_plain_lines_format(stdout, "%s: %s\n", words, lines->items[index]);
            count++;
        }
    }
    return count;
}

naula_status sync_shown_hear_write(cli_context *context, const char *line, naula_refusal *refusal) {
    if (context->shown_writes == NULL) {
        return NAULA_OK;
    }
    if (context->arguments->dry_run) {
        return cli_paths_add(context->shown_writes, line);
    }
    if (holds(context->shown_writes, line)) {
        return NAULA_OK;
    }
    cli_print_plain_lines_format(stdout, "new since it was shown: %s\n", line);
    return refuse_change(refusal);
}

naula_status sync_shown_refuse_new(const cli_paths *shown, const cli_paths *now, naula_refusal *refusal) {
    return say_missing("new since it was shown", now, shown) == 0 ? NAULA_OK : refuse_change(refusal);
}

naula_status sync_shown_compare(const cli_paths *shown, const cli_paths *now, naula_refusal *refusal) {
    size_t differences = say_missing("new since it was shown", now, shown);
    differences += say_missing("shown before and gone now", shown, now);
    return differences == 0 ? NAULA_OK : refuse_change(refusal);
}
