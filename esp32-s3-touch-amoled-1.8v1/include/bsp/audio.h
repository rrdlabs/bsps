#pragma once

/* Compatibility alias: this board declares its ES8311 codec API in the board
 * header (bsp/esp32_s3_touch_amoled_1_8.h) rather than in a dedicated audio.h.
 * The alias keeps `#include "bsp/audio.h"` working for portable applications. */
#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Temporarily mute/unmute the initialized speaker for BSP power modes
 *
 * When saving power, the current mute state and GPIO46 speaker-amplifier
 * state are preserved and restored when power saving is disabled. Use
 * bsp_audio_standby() to close codec streams and enter ES8311 standby.
 *
 * @param enable true to mute, false to restore the previous mute state
 * @return ESP_OK on success, otherwise a codec error
 */
esp_err_t bsp_audio_power_save(bool enable);

/**
 * @brief Close initialized audio streams and put the ES8311 into standby
 *
 * This closes the BSP-owned speaker and microphone codec handles (which may
 * be reopened later) and drives the GPIO46 amplifier shutdown low. Call from
 * application task context after stopping any app audio work.
 *
 * @return ESP_OK on success, otherwise a codec or GPIO error
 */
esp_err_t bsp_audio_standby(void);

/**
 * @brief Set speaker output volume from 0 to 100 percent.
 *
 * Initializes the BSP speaker codec on first use. Updates an already-open
 * stream in place, or briefly opens/closes the codec when it is idle.
 */
esp_err_t bsp_audio_set_volume(int volume_percent);

/**
 * @brief Play a short mono sine-wave UI cue through the BSP speaker.
 *
 * The helper opens and closes its own stream; it returns ESP_ERR_INVALID_STATE
 * if an existing stream prevents exclusive access. Frequency is 50–10000 Hz
 * and duration is 1–3000 ms.
 */
esp_err_t bsp_audio_play_tone(uint32_t frequency_hz, uint32_t duration_ms);

#ifdef __cplusplus
}
#endif
