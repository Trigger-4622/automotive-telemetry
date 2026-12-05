/** @file esp_wifi.h — host mock. */
#pragma once
#include <cstdint>
#include "esp_err.h"
#ifndef WIFI_INTERFACE_T_DEFINED
#define WIFI_INTERFACE_T_DEFINED
typedef enum { WIFI_IF_STA = 0, WIFI_IF_AP = 1 } wifi_interface_t;
#endif
typedef enum { WIFI_SECOND_CHAN_NONE = 0 } wifi_second_chan_t;
typedef enum { WIFI_PHY_RATE_1M_L = 0x00, WIFI_PHY_RATE_6M = 0x0B } wifi_phy_rate_t;
esp_err_t esp_wifi_set_channel(uint8_t primary, wifi_second_chan_t second);
/** Max transmit power, quarter-dBm (sim::radioQdbm records it). */
esp_err_t esp_wifi_set_max_tx_power(int8_t power);
/** ESP-NOW PHY data rate (sim::espnowPhyRate records it). */
esp_err_t esp_wifi_config_espnow_rate(wifi_interface_t ifx, wifi_phy_rate_t rate);
