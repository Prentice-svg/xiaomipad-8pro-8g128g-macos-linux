#pragma once
#include <stdint.h>
int piano_vhid_init(void);
int piano_vhid_connected(void);
int piano_vhid_key_tap(uint8_t mods, uint8_t usage);
int piano_vhid_set_modifiers(uint8_t mods);
int piano_vhid_set_fn(uint8_t down);
int piano_vhid_consumer_tap(uint16_t usage);
int piano_vhid_clear_all(void);
