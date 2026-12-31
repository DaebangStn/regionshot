/* The pill that floats under the image: colour, fill and size of the tool in hand, or of the selected item. */
#pragma once
#include "editor.h"

GtkWidget *options_new(void);
void options_refresh(void);
gboolean options_toggle_fill(void); /* FALSE: what is in hand has no inside */
void options_css(GString *css);     /* adds the rules for its colours */
