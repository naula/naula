#ifndef NAULA_CI_TOOL_PINS_H
#define NAULA_CI_TOOL_PINS_H

#include <stddef.h>

/** The one archive naula takes for an exact version of a tool on a system. */
typedef struct ci_tool_pin {
    const char *tool;
    const char *version;
    const char *system;
    const char *sha256;
    /** The folder of the archive that holds the tool's programs. */
    const char *folder;
    const char *url;
} ci_tool_pin;

/** The pins one after the other, those of a tool and of each of its versions together; NULL behind the last. */
const ci_tool_pin *ci_tool_pin_at(size_t index);

const ci_tool_pin *ci_tool_pin_find(const char *tool, const char *version, const char *system);

#endif
