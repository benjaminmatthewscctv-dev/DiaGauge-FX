// Colour themes for the DiaGauge FX UI.
#include "theme.h"
#include "gfx.h"
#include "storage.h"
#include <string.h>
#include <stdlib.h>

#define T(r, g, b) RGB(r, g, b)
static const uint32_t THEMES[THEME_COUNT - 1][TC_COUNT] = {
  //  bg              panel           head            line            text              dim              accent           warn             bad              info             white
  { T(4,8,6),        T(10,18,13),    T(14,30,20),    T(28,70,42),    T(170,230,180),   T(80,130,95),    T(57,255,120),   T(255,190,60),   T(255,80,80),    T(80,220,220),   T(220,255,225) },   // deck: phosphor green on black
  { T(16,20,24),     T(28,34,40),    T(36,44,52),    T(60,70,80),    T(200,208,216),   T(110,120,130),  T(80,190,110),   T(255,200,80),   T(255,100,90),   T(120,180,255),  T(245,248,250) },   // slate
  { T(20,14,8),      T(34,24,14),    T(54,38,18),    T(96,68,32),    T(240,214,170),   T(150,120,80),   T(255,170,40),   T(255,225,100),  T(255,90,70),    T(255,140,60),   T(255,245,225) },   // amber
  { T(6,6,12),       T(14,12,26),    T(28,22,52),    T(76,54,130),   T(222,222,255),   T(126,116,176),  T(0,255,200),    T(255,230,0),    T(255,60,120),   T(200,90,255),   T(255,255,255) },   // neon
  { T(8,18,12),      T(16,30,20),    T(24,48,30),    T(52,94,62),    T(202,226,206),   T(104,144,112),  T(120,230,100),  T(240,200,80),   T(250,110,90),   T(90,200,190),   T(235,255,240) },   // forest
  { T(6,14,26),      T(12,26,44),    T(18,42,68),    T(42,84,124),   T(202,222,240),   T(104,144,172),  T(60,200,255),   T(255,200,90),   T(255,110,110),  T(140,170,255),  T(240,248,255) },   // ocean
  { T(244,240,230),  T(252,250,244), T(226,220,204), T(188,180,164), T(40,36,30),      T(122,114,100),  T(40,140,80),    T(200,120,0),    T(200,50,40),    T(30,90,180),    T(20,20,20)    },   // paper
};
static const char *NAMES[THEME_COUNT] = { "deck", "slate", "amber", "neon", "forest", "ocean", "paper", "custom" };
static const char *SLOTS[TC_COUNT] = { "bg", "panel", "head", "line", "text", "dim", "accent", "warn", "bad", "info", "white" };

const char *theme_name(int idx) { return (idx >= 0 && idx < THEME_COUNT) ? NAMES[idx] : "?"; }
const char *theme_slot_name(int slot) { return (slot >= 0 && slot < TC_COUNT) ? SLOTS[slot] : "?"; }
int theme_find(const char *name) {
  if (!name || !*name) return -1;
  if (*name >= '0' && *name <= '9') { int i = atoi(name); return (i >= 0 && i < THEME_COUNT) ? i : -1; }
  for (int i = 0; i < THEME_COUNT; i++) if (strncmp(name, NAMES[i], strlen(NAMES[i])) == 0) return i;
  return -1;
}
int theme_slot_find(const char *name) {
  if (!name || !*name) return -1;
  if (*name >= '0' && *name <= '9') { int i = atoi(name); return (i >= 0 && i < TC_COUNT) ? i : -1; }
  for (int i = 0; i < TC_COUNT; i++) if (strncmp(name, SLOTS[i], strlen(SLOTS[i])) == 0) return i;
  return -1;
}
const uint32_t *theme_colors(int idx) {
  if (idx == THEME_CUSTOM) return settings.custom;
  if (idx < 0 || idx >= THEME_CUSTOM) idx = THEME_DECK;
  return THEMES[idx];
}
void theme_apply(int idx) { gfx_set_palette(theme_colors(idx)); }
