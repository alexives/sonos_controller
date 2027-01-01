#pragma once
#include "chip.h"
inline void esp_restart() { chip::restarts++; }
inline int esp_reset_reason() { return chip::reset_reason; }
