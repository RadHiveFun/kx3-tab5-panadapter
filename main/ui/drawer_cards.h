/* The settings drawer's card look (operator, 2026-12-26: "keep as close as
 * possible to the render proposal"). The section builders in ui.c stay as they
 * are; these functions restyle what they built. */
#pragma once
#include <stdbool.h>
#include "lvgl.h"

#define DRAWER_CARD_W 363

/* Turn a section container into a card. `title` adds a gold heading (NULL: the
 * section's own first label is the heading). `open` turns a lone button into
 * heading + green "Open". `icon` (NULL: none) stands left of the heading and is
 * for a card without a toggle beside its heading. `star_cb` gets `id` as user data. */
void drawer_card_apply(lv_obj_t *sec, const char *title, bool open,
                       const lv_image_dsc_t *icon, lv_event_cb_t star_cb, int id);
void drawer_card_set_star(lv_obj_t *sec, bool on);
/* The Favourites page draws no star: every card there is one. */
void drawer_card_show_star(lv_obj_t *sec, bool show);
/* A card for something the attached radio cannot do: a veil over the card dims
 * it and takes every press, so the controls below keep their own states and
 * come back untouched when the radio changes. Taps go to `tap_cb` with `id` as
 * user data. Call set_off after the card's height is known. */
lv_obj_t *drawer_card_add_veil(lv_obj_t *sec, lv_event_cb_t tap_cb, int id);
void drawer_card_set_off(lv_obj_t *sec, bool off);
/* Pills follow their hidden dropdown: selection, visibility, option list. */
void drawer_card_sync(lv_obj_t *sec);
