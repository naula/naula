#ifndef NAULA_STATUS_PRINT_H
#define NAULA_STATUS_PRINT_H

#include "status_judge.h"

void status_print_text(const status_answer *answer, const char *root, int all);

/** One line of JSON holding every repo, folded or not. NAULA_OUT_OF_MEMORY prints nothing. */
naula_status status_print_json(const status_answer *answer, const char *root);

#endif
