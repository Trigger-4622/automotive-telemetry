#pragma once
/**
 * @file Entities.h
 * @brief The words of the conversation with Home Assistant: an entity's
 *        announcement (MQTT discovery), its state as text, events and
 *        attributes. Plain C++, tested on a PC and against a real Home
 *        Assistant (nodes/test_ha).
 *
 * Topics: homeassistant/<component>/<node>/<object>/config once, and
 * cartelem/<node>/<object> for the states. cartelem/<node>/link is one JSON
 * for all of them: {"node":"online","live":"online","car":"home"} - live is
 * offline while the car is off, which greys out everything that only means
 * something with it on.
 */
#include "Catalogue.h"
#include "LogBook.h"
#include "Own.h"

/** The names that go into the announcements. */
struct Names {
    const char *node = "car";        ///< In topics and entity ids.
    const char *device = "Car";      ///< As Home Assistant shows it.
    const char *currency = "";       ///< "EUR"; "" with no fuel price set.
    const char *version = "0";
    const char *page = "";           ///< The node's own page, "http://192.168.1.20", "" = not known.
    /** A custom value's name (0x30xx), nullptr = none given. */
    const char *(*extraName)(uint16_t id) = nullptr;
};

/** What the node knows of itself. */
struct NodeFigures {
    bool     sameChannel = false;    ///< The home network is on the car's channel: live.
    int      carSignal = 0, wifi = 0;       ///< dBm, 0 = not known.
    float    frames = 0, lost = 0;          ///< A second; percent.
    int      values = 0, heapKb = 0;
    int64_t  startedAt = 0, now = 0;        ///< Unix time, 0 = not known.
    char     ip[16] = "";
    float    price = 0, tankLitres = 0;
    int      paceS = 2;
};

/** The row of a value of the car's: the catalogue's, or one made up for an id
 *  it does not have (its texts are in @p made, which must outlive the row). */
struct MadeRow { Row row; char object[16]; char name[32]; };
const Row &rowOf(uint16_t id, const Names &n, MadeRow &made);
/** SSM2's odometer is OBD-II's under another number: one entity for both. */
uint16_t sameValueAs(uint16_t id);

/** Its announcement. @return false when it does not fit. */
bool entityConfig(const Row &r, const Names &n, char *topic, size_t tcap, char *json, size_t jcap);
/** A number, a switch... of the car's as text. @return false: nothing to say ("None" is unknown). */
bool valueText(const Row &r, float v, char *out, size_t cap);
/** One of the node's own as text. @return false when it is not known. */
bool ownText(const Row &r, const LogBook &book, const NodeFigures &f, const Names &n, uint32_t nowMs, char *out, size_t cap);
/** Whether an own row means anything with these settings (money needs a price). */
bool ownWanted(const Row &r, const NodeFigures &f);

/** {"node":...,"live":...,"car":...}; @p node false: what the broker says when
 *  the node is lost (its last will) - where the car is, nobody knows then. */
void linkText(bool node, bool live, bool home, char *out, size_t cap);
/** The event as Home Assistant's event entity takes it. */
bool eventText(const BookEvent &e, char *out, size_t cap);
/** "P0304, P1718" or "None" of them. */
void codesText(const BookState &s, char *out, size_t cap);
/** {"codes":[{"code":"P0304","name":"...","computer":"engine","kind":"stored"}]} */
bool codesAttributes(const BookState &s, char *out, size_t cap);
/** "7 of 8 done, open: Catalyst" (SelfTests.h). */
void testsText(uint32_t tests, char *out, size_t cap);
/** One of the last drives as JSON, for {"drives":[...]}. */
bool driveJson(const Drive &d, char *out, size_t cap);

/** What Home Assistant asked for: cartelem/<node>/set/<object>. @return the
 *  row's id (OWN_SET_..., OWN_DO_...), 0 when it is nothing of ours or no
 *  value the setting can take. */
uint16_t commandOf(const char *node, const char *topic, const char *text, float &value);
