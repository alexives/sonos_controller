#pragma once
#include "chip.h"
inline void esp_restart() { chip::restarts++; }
