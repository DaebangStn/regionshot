#include "folder.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The line XDG_PICTURES_DIR="$HOME/..." or "/..." of user-dirs.dirs, as xdg-user-dirs writes it. */
static bool parse_line(const char *line, const char *home, char *out, size_t room) {
    char value[PATH_MAX];
    if (sscanf(line, " XDG_PICTURES_DIR = \"%4095[^\"\n]\"", value) != 1) return false;
    if (value[0] == '/') return (size_t)snprintf(out, room, "%s", value) < room;
    if (strncmp(value, "$HOME/", 6)) return false;
    return (size_t)snprintf(out, room, "%s/%s", home, value + 6) < room;
}

static bool pictures_folder(const char *home, char *out, size_t room) {
    const char *config = getenv("XDG_CONFIG_HOME");
    char path[PATH_MAX], line[PATH_MAX + 64];
    int n = config && *config ? snprintf(path, sizeof path, "%s/user-dirs.dirs", config)
                              : snprintf(path, sizeof path, "%s/.config/user-dirs.dirs", home);
    FILE *f = n < (int)sizeof path ? fopen(path, "re") : NULL;
    bool found = false;
    if (!f) return false;
    while (!found && fgets(line, sizeof line, f)) found = parse_line(line, home, out, room);
    fclose(f);
    return found;
}

bool captures_folder(char *out, size_t room) {
    const char *wanted = getenv("REGIONSHOT_DIR"), *home = getenv("HOME");
    if (!home) home = "";
    if (wanted && *wanted) {
        if ((size_t)snprintf(out, room, "%s", wanted) >= room) return false;
    } else if (!pictures_folder(home, out, room) && (size_t)snprintf(out, room, "%s/Pictures", home) >= room) return false;
    for (size_t n = strlen(out); n > 1 && out[n - 1] == '/'; n--) out[n - 1] = 0;
    return true;
}
