#pragma once

#include "radar_commands.h"

class Stream;

void controlRadar(Stream &port, const RadarAction &action, char *result, size_t capacity);
