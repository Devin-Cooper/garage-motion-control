#pragma once
// The saved-settings page in this board's own flash. The only code that touches flash.

#include <stdint.h>

#include "settings_record.h"

// One page at 0xED000, the first page of the core's user-data region, which this firmware does
// not otherwise use. The core's file system and flash cache are deliberately not used.
constexpr uint32_t SettingsPageAddress = 0xED000, SettingsPageBytes = 4096;

// Reads the record straight from the memory-mapped page and decodes it. Never writes anything.
// `out` is untouched unless the result is Ok.
SettingsRecord::Load settingsLoad(uint8_t role, SettingsRecord::Values &out);

// Erases the page, writes the record and compares the flash contents with it. True only if the
// erase and the write both report success and the flash holds exactly the encoded record.
// Stalls the whole chip, interrupts included, for one page erase and a 10-word write (up to
// about 0.1 s). Only an explicit `detect save` may call it.
bool settingsSave(uint8_t role, const SettingsRecord::Values &in);
