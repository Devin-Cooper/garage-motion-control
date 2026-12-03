#include <Arduino.h>
#include <string.h>
#include <nrf_soc.h>

#include "settings_store.h"

static_assert(SettingsRecord::Bytes % 4 == 0, "the record is written as whole words");
static_assert(SettingsPageAddress % SettingsPageBytes == 0, "the record starts a flash page");

SettingsRecord::Load settingsLoad(uint8_t role, SettingsRecord::Values &out) {
  uint8_t record[SettingsRecord::Bytes];
  memcpy(record, reinterpret_cast<const void *>(SettingsPageAddress), sizeof(record));
  return SettingsRecord::decode(record, role, out);
}

bool settingsSave(uint8_t role, const SettingsRecord::Values &in) {
  // sd_flash_write needs a word-aligned source in RAM.
  static uint32_t words[SettingsRecord::Bytes / 4];
  uint8_t *record = reinterpret_cast<uint8_t *>(words);
  SettingsRecord::encode(role, in, record);
  // With the SoftDevice disabled each call completes before it returns, with interrupts blocked,
  // and reports the result directly (no completion event).
  const uint32_t erased = sd_flash_page_erase(SettingsPageAddress / SettingsPageBytes);
  if (erased != NRF_SUCCESS) return false;
  const uint32_t written = sd_flash_write(reinterpret_cast<uint32_t *>(SettingsPageAddress), words,
                                          SettingsRecord::Bytes / 4);
  if (written != NRF_SUCCESS) return false;
  return memcmp(reinterpret_cast<const void *>(SettingsPageAddress), record, SettingsRecord::Bytes) == 0;
}
