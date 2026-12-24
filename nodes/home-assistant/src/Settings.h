#pragma once
/**
 * @file Settings.h
 * @brief The node's settings: set on its page, kept as "key=value" lines.
 *        Plain C++.
 */
#include <stddef.h>
#include <stdint.h>

struct ExtraName { uint16_t id = 0; char name[26] = ""; };

struct Settings {
    static constexpr size_t EXTRAS = 32;
    char     wifi[33] = "", wifiPass[65] = "";
    char     broker[64] = "homeassistant.local";
    uint16_t port = 1883;
    char     user[33] = "", pass[65] = "";
    char     device[33] = "Car";          ///< As Home Assistant shows it.
    char     node[17] = "car";            ///< In topics and entity ids: a-z, 0-9, _.
    uint8_t  drives = 1;                  ///< Fetch the drives the master has recorded (Fetcher.h).
    uint8_t  channel = 0;                 ///< The car's radio channel, 0 = find it.
    char     master[18] = "";             ///< Only this master's messages, "" = any.
    float    price = 0;                   ///< Fuel, a litre.
    char     currency[4] = "";
    float    tankLitres = 65;
    uint8_t  paceS = 2;                   ///< Fast values every so many seconds.
    char     pagePass[33] = "";           ///< For the page on the home network, "" = none.
    ExtraName extra[EXTRAS];              ///< Names of the car's own custom values.

    bool ready() const { return wifi[0] && broker[0]; }
    const char *extraName(uint16_t id) const;
    /** Name @p id (an empty name forgets it). @return false when there is no room. */
    bool setExtra(uint16_t id, const char *name);

    /** One setting by its key, from the page or the file. @return false when
     *  there is no such key or the value is none it can take (nothing changes). */
    bool set(const char *key, const char *value);
    /** A setting as text. @return false for a key there is none of. */
    bool get(size_t index, const char *&key, char *value, size_t cap) const;
    /** All of it as lines. @return the length, 0 when it did not fit. */
    size_t save(char *out, size_t cap) const;
    void load(const char *text);
};
