/* The captures' files: ~/Pictures/YYYYMMDD-HHMMSS.png, or in $REGIONSHOT_DIR. */
#pragma once
#include "base.h"

/* Both: false: it cannot, errno says why. */
bool file_name(char *path, size_t room);   /* a name that is still free */
bool file_save(const char *path, Buf data); /* the file appears when it is complete, or not at all */
