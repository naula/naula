#ifndef NAULA_TEST_TOOL_PINS_H
#define NAULA_TEST_TOOL_PINS_H

#include "ci_tool_pins.h"

/**
 * The pins a test adds before naula's own: each line of the file `NAULA_TEST_TOOL_PINS` names is `<tool> <version> <system>
 * <sha256> <folder> <url>`. The file is read each time they are counted.
 */
size_t cli_test_tool_pin_count(void);
const ci_tool_pin *cli_test_tool_pin_at(size_t index);

#endif
