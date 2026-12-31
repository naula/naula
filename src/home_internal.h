#ifndef NAULA_HOME_INTERNAL_H
#define NAULA_HOME_INTERNAL_H

#define NAULA_HOME_ADDRESS_FAULT \
    "is not a plain https or ssh git address, with a host, a path in its one plain spelling, and no login, query or "   \
    "control character"

#define NAULA_HOME_PLACE_FIX \
    "write the place as <provider>:<number>, <provider>@<host>:<number>, web:<domain> or an https url"

/** The checks naula_home_from_json and naula_place_parse apply, each to one whole text. */

int naula_home_is_provider(const char *text);
int naula_home_is_account(const char *text);
int naula_home_is_domain(const char *text);
int naula_home_is_host(const char *text);
int naula_home_is_git_url(const char *text);
int naula_home_is_numbered_place(const char *text);

/** Whether naula_home_from_json reads a member of this name. */
int naula_home_names_member(const char *name);

#endif
