#ifndef NAULA_RUN_GIT_WINDOWS_H
#define NAULA_RUN_GIT_WINDOWS_H

#include <wchar.h>

/**
 * The git a Git for Windows installation runs in the end, and the `PATH=` entry it is run with, each released with
 * naula_memory_release. The git.exe such an installation puts on PATH only starts this one, with the same two folders in
 * front of PATH, which costs a second program and a console for each call.
 */
typedef struct run_git {
    wchar_t *program;
    wchar_t *path_entry;
} run_git;

/** 1 with `git` filled where `application` belongs to such an installation; 0 with it empty otherwise. */
int run_find_git(const wchar_t *application, run_git *git, int *out_of_memory);

void run_git_release(run_git *git);

#endif
