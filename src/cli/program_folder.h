#ifndef NAULA_PROGRAM_FOLDER_H
#define NAULA_PROGRAM_FOLDER_H

#include "naula/status.h"

/**
 * The real folder of the program that runs, every link on the way to it followed, so what is installed beside the program
 * is found however it was started. Refused `program-folder-unknown` where the system does not say. Release with
 * naula_memory_release.
 */
naula_status cli_program_folder(char **folder, naula_refusal *refusal);

#endif
