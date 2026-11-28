#pragma once

/**************************************************************************************************
 * BSP configuration
 **************************************************************************************************/

/* This BSP ships with the LVGL display/touch glue. Define
 * BSP_CONFIG_NO_GRAPHIC_LIB=1 from the compiler to exclude the LVGL-facing
 * helpers and build the display/touch drivers only. */
#if !defined(BSP_CONFIG_NO_GRAPHIC_LIB) // Check if the symbol is not coming from compiler definitions (-D...)
#define BSP_CONFIG_NO_GRAPHIC_LIB (0)
#endif
