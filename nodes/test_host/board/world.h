/** @file world.h  The radio side of the stand-in board, for board_tests.cpp. */
#pragma once
#include <cstdint>
#include <functional>

namespace board {
/** A message arrives by ESP-NOW, sent on @p onChannel: heard if the radio is there. */
void toNode(const uint8_t mac[6], const uint8_t *data, size_t n, int onChannel, int rssi);
/** What the node sends. */
extern std::function<void(const uint8_t *mac, const uint8_t *data, size_t n)> toMaster;
extern size_t dropped;
}
