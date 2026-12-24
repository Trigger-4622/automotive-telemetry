/**
 * @file air_home.h
 * @brief The Home Assistant node (nodes/home-assistant), whole, beside the
 *        simulated master: its own HomeNode.cpp, compiled in air_home.cpp with
 *        the node's headers. Scenarios see only this.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace airhome {
/** A new node. @p epoch: the time of day at millisecond 0 of @p ms below; @p send takes what it sends. */
void begin(int64_t epoch, void (*send)(const uint8_t *data, size_t n));
/** A message on the air, from the master. */
void heard(const uint8_t *data, size_t n, uint32_t ms);
/** Its loop; as often as busy() wants. */
void step(uint32_t ms);
bool busy();

struct OneDrive { double km, litres, minutes, topKmh; int64_t started, ended; uint32_t file; };
std::vector<OneDrive> drives();          ///< Newest first.
bool allowed();                          ///< The master has answered it.
int  values();                           ///< Different values heard.
std::string says();                      ///< Its page's line on the drives.
size_t track();                          ///< Points of the last drive's line.
/** What it has told Home Assistant: the last message by topic. */
const std::map<std::string, std::string> &told();
}
