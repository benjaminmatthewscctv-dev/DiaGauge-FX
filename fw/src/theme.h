// Colour themes for the DiaGauge FX UI. The live palette lives in gfx.c (theme_c[]); the C_* macros in gfx.h read it, so
// every page follows a theme change. Theme THEME_CUSTOM takes its colours from settings.custom[].
#pragma once
#include "board.h"

enum { THEME_DECK = 0, THEME_SLATE, THEME_AMBER, THEME_NEON, THEME_FOREST, THEME_OCEAN, THEME_PAPER, THEME_CUSTOM, THEME_COUNT };
enum { TC_BG = 0, TC_PANEL, TC_HEAD, TC_LINE, TC_TEXT, TC_DIM, TC_ACCENT, TC_WARN, TC_BAD, TC_INFO, TC_WHITE, TC_COUNT };

const char *theme_name(int idx);
const char *theme_slot_name(int slot);          // "bg", "panel", ...
int  theme_find(const char *name);              // -1 if unknown (accepts a number too)
int  theme_slot_find(const char *name);
void theme_apply(int idx);                      // copies the theme into the live palette (custom: from settings)
const uint32_t *theme_colors(int idx);          // built-in table row (custom: settings.custom)
