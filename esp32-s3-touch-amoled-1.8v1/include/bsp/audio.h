#pragma once

/* Compatibility alias: this board declares its ES8311 codec API in the board
 * header (bsp/esp32_s3_touch_amoled_1_8.h) rather than in a dedicated audio.h.
 * The alias keeps `#include "bsp/audio.h"` working for portable applications. */
#include "bsp/esp32_s3_touch_amoled_1_8.h"
