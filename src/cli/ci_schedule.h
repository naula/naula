#ifndef NAULA_CI_SCHEDULE_H
#define NAULA_CI_SCHEDULE_H

/**
 * Whether `text` is five cron fields one space apart: minute, hour, day of the month, month and day of the week, 0 being
 * Sunday. A field is `*`, numbers and ranges joined by commas, a star or a range with `/<step>` behind it. Names of days
 * and months and `@daily` are refused, since not every host reads them.
 */
int ci_schedule_is_valid(const char *text);

#endif
