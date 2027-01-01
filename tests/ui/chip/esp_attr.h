// A variable that keeps its data when the chip restarts: chip::lose_power()
// takes it away.
#pragma once
#define __NOINIT_ATTR __attribute__((section("keeps_data")))
