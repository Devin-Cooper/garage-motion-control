// The firmware is built as a primary (light controller) or a secondary (remote radar) by
// build.sh. Everything role-specific lives in role_primary.cpp and role_secondary.cpp.
#include "role.h"

void setup() { roleSetup(); }

void loop() { roleLoop(); }
