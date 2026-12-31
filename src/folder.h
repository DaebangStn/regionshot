/* Where the captures are kept. */
#pragma once
#include "base.h"

/* $REGIONSHOT_DIR, else the desktop's folder for pictures, else ~/Pictures; without a slash at its end.
 * false: longer than `room`. */
bool captures_folder(char *out, size_t room);
