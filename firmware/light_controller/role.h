// Each build is exactly one role, chosen by build.sh. A role file supplies roleSetup and roleLoop.
#pragma once

#if defined(GARAGE_ROLE_PRIMARY) && defined(GARAGE_ROLE_SECONDARY)
#error Define only one of GARAGE_ROLE_PRIMARY and GARAGE_ROLE_SECONDARY.
#endif
#if !defined(GARAGE_ROLE_PRIMARY) && !defined(GARAGE_ROLE_SECONDARY)
#error Use build.sh primary or build.sh secondary
#endif

void roleSetup();
void roleLoop();
