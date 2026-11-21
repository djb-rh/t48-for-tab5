#pragma once
#include <stdint.h>
#include "papp/papp.h"
static inline int64_t esp_timer_get_time(void) { return papp_time_us(); }
