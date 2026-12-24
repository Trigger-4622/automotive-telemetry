#pragma once
/** @file tests.h  What tests.cpp and ha_tests.cpp share. */
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "MasterPacket.h"

void check(bool ok, const std::string &what, const std::string &detail = "");
/** A frame as the master sends it: these metrics, VALID unless said. */
std::vector<uint8_t> frame(uint32_t seq, const std::vector<std::pair<uint16_t, float>> &m, uint8_t flags = METRIC_FLAG_VALID);
