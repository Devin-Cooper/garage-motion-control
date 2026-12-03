#pragma once

#include <stdint.h>

struct RelayCommand {
  char id[33];
  char action[80];
};

void startRelay();
void pollProvisioning();
void recordForRelay(const char *csv);
bool nextRelayCommand(RelayCommand &command);
void finishRelayCommand(const RelayCommand &command, const char *message);
const char *relayStatus();
