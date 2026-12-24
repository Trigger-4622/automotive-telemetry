/**
 * @file HealthViews.h
 * @brief The five pages about the car's health: the engine map, the battery,
 *        one tank of fuel against the next, the self-tests an inspection asks
 *        for, and which of the car's computers has gone silent.
 *
 * What they show is worked out and remembered in CarBook.h, or comes straight
 * from the store. Shared by both displays (identical, scripts/check_sync.py):
 * each page lays itself out for the round glass or for the wide panel.
 *
 * A page is one LVGL object that draws itself: some fifty texts and boxes that
 * would each be an object of their own cost the round board's LVGL heap as
 * much as any other page's. It is described once, in paint(), as parts with a
 * box each. The same description draws the parts an area asks for and, a few
 * times a second, tells which of them would look different now: only those are
 * drawn again.
 */
#pragma once

#include <lvgl.h>
#include <stdint.h>

enum class HealthPage : uint8_t { Map, Battery, Fuel, Tests, Computers };

/** What the engine map shows in its cells. */
enum class MapLayer : uint8_t { Fuel, Knock, Misfires };

struct HealthFace;

/** @brief One of the pages. */
struct HealthView {
    HealthPage  page = HealthPage::Map;
    lv_obj_t   *obj  = nullptr;
    HealthFace *face = nullptr;     /**< What it shows, on the C++ heap, for good. */
    uint32_t    lastMs = 0;         /**< Last looked at.                          */
};

/** @brief Build @p page in @p parent (w x h px). @param layer The engine map's first. */
void healthBuild(HealthView &v, HealthPage page, lv_obj_t *parent, int w, int h, const char *title,
                 MapLayer layer = MapLayer::Fuel);

/**
 * @brief Show what there is now. Every tick while its screen is up.
 * @param miles, fahrenheit The units chosen in the studio.
 */
void healthUpdate(HealthView &v, uint32_t now, bool miles = false, bool fahrenheit = false);

/** @brief The page was tapped. @return true when that meant something to it. */
bool healthTap(HealthView &v);

/** @brief For the harness (null on the display): called with every text a page
 *         holds as it is looked at, its width and the room it has. */
extern void (*healthSays)(const char *text, int width, int room);
