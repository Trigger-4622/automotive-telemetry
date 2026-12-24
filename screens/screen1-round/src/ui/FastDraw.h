/**
 * @file FastDraw.h
 * @brief Leaves out of a frame what cannot show in it.
 *
 * LVGL redraws an area by drawing everything whose rectangle touches it. A
 * dial's ring, an arc and a meter's ticks have the whole dial as theirs: with
 * every digit that changed in the middle they were worked out line by line,
 * mask by mask, and came to nothing - nine tenths of what the race display's
 * rev counter cost. Asked first whether any of it lies in the area, the same
 * picture comes out, pixel for pixel, for a fraction of the time.
 */
#pragma once

#include <lvgl.h>

/** @brief Between lv_disp_drv_init() and lv_disp_drv_register(). */
void fastDrawInstall(lv_disp_drv_t *drv);

/** @brief An lv_meter's ticks, numbers and arcs outside the area being drawn
 *         are left out. Add any label callback after it. */
void fastDrawMeter(lv_obj_t *meter);

/** @brief lv_label_set_text() that has only the letters drawn which are not
 *         the ones there already: of a speed gone from 118 to 119, one. */
void fastDrawText(lv_obj_t *label, const char *txt);

/** @brief Nothing on these displays scrolls, and LVGL looked for a scrollbar
 *         on every label it drew: @p o and all under it are told so. */
void fastDrawStill(lv_obj_t *o);

/** @brief What lv_meter makes of @p value: its needles stand on whole degrees,
 *         and between two of them setting it again redraws the same picture. */
int fastDrawNeedleDeg(const lv_meter_indicator_t *needle, int32_t value);

/** @brief Whether @p value moves an arc's end, which stands on whole degrees,
 *         or a bar's (without padding), on whole pixels. Set in between, the
 *         same picture was drawn again. */
bool fastDrawArcMoves(const lv_obj_t *arc, int32_t value);
bool fastDrawBarMoves(const lv_obj_t *bar, int32_t value);
