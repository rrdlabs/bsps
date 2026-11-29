#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "bsp/bootloader.h"
#include "hal/gpio_ll.h"
#include "hal/spi_ll.h"
#include "soc/gpio_sig_map.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"
#include "soc/system_struct.h"

#define I2C_SDA_GPIO 15
#define I2C_SCL_GPIO 14
#define I2C_DELAY_US 3

#define LCD_CS_GPIO 12
#define LCD_CLK_GPIO 11
#define LCD_D0_GPIO 4
#define LCD_D1_GPIO 5
#define LCD_D2_GPIO 6
#define LCD_D3_GPIO 7
#define LCD_WIDTH 368
#define LCD_HEIGHT 448

#define TCA9554_ADDR 0x20
#define AXP2101_ADDR 0x34
#define TCA9554_OUTPUT_REG 0x01
#define TCA9554_CONFIG_REG 0x03
#define AXP2101_LDO_ENABLE_REG 0x90

static spi_dev_t *s_spi;
static uint8_t s_pixel_chunk[64];
static bool s_spi_failed;

static void gpio_output(uint32_t pin, uint32_t level)
{
    esp_rom_gpio_pad_select_gpio(pin);
    gpio_ll_input_enable(&GPIO, pin);
    gpio_ll_set_level(&GPIO, pin, level);
    gpio_ll_output_enable(&GPIO, pin);
}

static void gpio_input(uint32_t pin)
{
    esp_rom_gpio_pad_select_gpio(pin);
    gpio_ll_input_enable(&GPIO, pin);
    gpio_ll_output_disable(&GPIO, pin);
    gpio_ll_pullup_en(&GPIO, pin);
}

static void i2c_release_sda(void)
{
    gpio_ll_set_level(&GPIO, I2C_SDA_GPIO, 1);
}

static void i2c_start(void)
{
    i2c_release_sda();
    gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 1);
    esp_rom_delay_us(I2C_DELAY_US);
    gpio_ll_set_level(&GPIO, I2C_SDA_GPIO, 0);
    esp_rom_delay_us(I2C_DELAY_US);
    gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 0);
}

static void i2c_stop(void)
{
    gpio_ll_set_level(&GPIO, I2C_SDA_GPIO, 0);
    gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 1);
    esp_rom_delay_us(I2C_DELAY_US);
    i2c_release_sda();
    esp_rom_delay_us(I2C_DELAY_US);
}

static bool i2c_write_byte(uint8_t value)
{
    for (unsigned bit = 0; bit < 8; bit++) {
        gpio_ll_set_level(&GPIO, I2C_SDA_GPIO, (value & 0x80) != 0);
        gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 1);
        esp_rom_delay_us(I2C_DELAY_US);
        gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 0);
        esp_rom_delay_us(I2C_DELAY_US);
        value <<= 1;
    }

    i2c_release_sda();
    gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 1);
    esp_rom_delay_us(I2C_DELAY_US);
    bool acknowledged = gpio_ll_get_level(&GPIO, I2C_SDA_GPIO) == 0;
    gpio_ll_set_level(&GPIO, I2C_SCL_GPIO, 0);
    esp_rom_delay_us(I2C_DELAY_US);
    return acknowledged;
}

static bool i2c_write_register(uint8_t address, uint8_t reg, uint8_t value)
{
    i2c_start();
    bool ok = i2c_write_byte((uint8_t)(address << 1)) &&
              i2c_write_byte(reg) &&
              i2c_write_byte(value);
    i2c_stop();
    return ok;
}

static bool tca9554_set_outputs(uint8_t value)
{
    return i2c_write_register(TCA9554_ADDR, TCA9554_OUTPUT_REG, value);
}

static bool spi_wait(void)
{
    for (uint32_t timeout = 0; timeout < 1000000; timeout++) {
        if (spi_ll_get_running_cmd(s_spi) == 0) {
            return true;
        }
    }
    s_spi_failed = true;
    esp_rom_printf("BSP splash: SPI transfer timed out\n");
    return false;
}

static void spi_transfer(const uint8_t *data, size_t length, bool quad)
{
    if (s_spi_failed || length == 0 || length > sizeof(s_pixel_chunk)) {
        return;
    }
    memmove(s_pixel_chunk, data, length);
    size_t padded_length = (length + 3U) & ~3U;
    if (padded_length > length) {
        memset(&s_pixel_chunk[length], 0, padded_length - length);
    }
    spi_ll_master_set_line_mode(s_spi, (spi_line_mode_t) {
        .cmd_lines = 1,
        .addr_lines = 1,
        .data_lines = quad ? 4 : 1,
    });
    s_spi->user.usr_command = 0;
    s_spi->user.usr_addr = 0;
    s_spi->user.usr_dummy = 0;
    spi_ll_enable_miso(s_spi, false);
    spi_ll_enable_mosi(s_spi, true);
    spi_ll_master_set_mode(s_spi, 0);
    spi_ll_set_mosi_bitlen(s_spi, length * 8);
    spi_ll_write_buffer(s_spi, s_pixel_chunk, length * 8);
    spi_ll_user_start(s_spi);
    (void)spi_wait();
}

static void lcd_write_command(uint8_t opcode, uint8_t command,
                              const uint8_t *parameters, size_t parameter_count)
{
    const uint8_t header[] = {opcode, 0x00, command, 0x00};
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 0);
    spi_transfer(header, sizeof(header), false);
    if (parameter_count != 0) {
        spi_transfer(parameters, parameter_count, false);
    }
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 1);
}

static void lcd_command(uint8_t command, const uint8_t *parameters, size_t count)
{
    lcd_write_command(0x02, command, parameters, count);
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    const uint8_t columns[] = {
        (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1,
    };
    const uint8_t rows[] = {
        (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1,
    };
    lcd_command(0x2A, columns, sizeof(columns));
    lcd_command(0x2B, rows, sizeof(rows));
}

static void lcd_fill_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
                            uint16_t color)
{
    lcd_set_window(x0, y0, x1, y1);
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 0);
    const uint8_t ram_write[] = {0x32, 0x00, 0x2C, 0x00};
    spi_transfer(ram_write, sizeof(ram_write), false);

    uint32_t remaining = ((uint32_t)x1 - x0 + 1) * ((uint32_t)y1 - y0 + 1);
    for (size_t i = 0; i < sizeof(s_pixel_chunk); i += 2) {
        s_pixel_chunk[i] = (uint8_t)(color >> 8);
        s_pixel_chunk[i + 1] = (uint8_t)color;
    }
    while (remaining != 0) {
        uint32_t pixels = remaining > sizeof(s_pixel_chunk) / 2
                              ? sizeof(s_pixel_chunk) / 2
                              : remaining;
        spi_transfer(s_pixel_chunk, pixels * 2, true);
        remaining -= pixels;
    }
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 1);
}

static const uint8_t s_font[26][7] = {
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* A */
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
    {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}, /* D */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, /* G */
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* I */
    {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}, /* J */
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
    {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, /* N */
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, /* W */
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, /* Y */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, /* Z */
};

static uint8_t font_row(char character, unsigned row)
{
    if (character >= 'a' && character <= 'z') {
        character = (char)(character - 'a' + 'A');
    }
    if (character >= 'A' && character <= 'Z') {
        return s_font[(unsigned)(character - 'A')][row];
    }
    if (character == '-') {
        return row == 3 ? 0x0E : 0;
    }
    if (character == '.') {
        return row == 6 ? 0x04 : 0;
    }
    return 0;
}

static void lcd_draw_text(const char *text, uint16_t x, uint16_t y,
                          uint8_t scale, uint16_t color)
{
    size_t text_length = strlen(text);
    size_t columns = text_length == 0 ? 0 : text_length * 6 - 1;
    for (unsigned row = 0; row < 7; row++) {
        size_t run_start = columns;
        for (size_t column = 0; column <= columns; column++) {
            bool lit = false;
            if (column < columns) {
                size_t character_index = column / 6;
                unsigned glyph_column = (unsigned)(column % 6);
                if (glyph_column < 5) {
                    uint8_t bits = font_row(text[character_index], row);
                    lit = (bits & (1U << (4 - glyph_column))) != 0;
                }
            }
            if (lit && run_start == columns) {
                run_start = column;
            } else if (!lit && run_start != columns) {
                uint16_t x0 = (uint16_t)(x + run_start * scale);
                uint16_t x1 = (uint16_t)(x + column * scale - 1);
                uint16_t y0 = (uint16_t)(y + row * scale);
                uint16_t y1 = (uint16_t)(y0 + scale - 1);
                lcd_fill_window(x0, y0, x1, y1, color);
                run_start = columns;
            }
        }
    }
}

static void lcd_init(void)
{
    s_spi = SPI_LL_GET_HW(SPI2_HOST);
    SYSTEM.perip_clk_en0.spi2_clk_en = 1;
    SYSTEM.perip_rst_en0.spi2_rst = 1;
    SYSTEM.perip_rst_en0.spi2_rst = 0;
    spi_ll_enable_clock(SPI2_HOST, true);
    spi_ll_master_init(s_spi);
    spi_ll_master_set_clock(s_spi, 80000000, 40000000, 128);
    spi_ll_master_set_mode(s_spi, 0);

    esp_rom_gpio_connect_out_signal(LCD_CLK_GPIO, FSPICLK_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(LCD_D0_GPIO, FSPID_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(LCD_D1_GPIO, FSPIQ_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(LCD_D2_GPIO, FSPIWP_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(LCD_D3_GPIO, FSPIHD_OUT_IDX, false, false);
    gpio_output(LCD_CS_GPIO, 1);

    const uint8_t madctl[] = {0x00};
    const uint8_t pixel_format[] = {0x55};
    const uint8_t tear_line[] = {0x01, 0xD1};
    const uint8_t tear_effect[] = {0x00};
    const uint8_t brightness_control[] = {0x20};
    const uint8_t brightness_off[] = {0x00};
    const uint8_t brightness_full[] = {0xFF};
    lcd_command(0x36, madctl, sizeof(madctl));
    lcd_command(0x3A, pixel_format, sizeof(pixel_format));
    lcd_command(0x11, NULL, 0);
    esp_rom_delay_us(120000);
    lcd_command(0x44, tear_line, sizeof(tear_line));
    lcd_command(0x35, tear_effect, sizeof(tear_effect));
    lcd_command(0x53, brightness_control, sizeof(brightness_control));
    lcd_command(0x51, brightness_off, sizeof(brightness_off));
    lcd_fill_window(0, 0, LCD_WIDTH - 1, LCD_HEIGHT - 1, 0x0000);
    lcd_command(0x29, NULL, 0);
    esp_rom_delay_us(10000);
    lcd_command(0x51, brightness_full, sizeof(brightness_full));
}

void bootloader_hooks_include(void)
{
}

void bootloader_after_init(void)
{
    gpio_output(I2C_SDA_GPIO, 1);
    gpio_output(I2C_SCL_GPIO, 1);
    gpio_ll_input_enable(&GPIO, I2C_SDA_GPIO);
    gpio_ll_input_enable(&GPIO, I2C_SCL_GPIO);
    gpio_ll_od_enable(&GPIO, I2C_SDA_GPIO);
    gpio_ll_od_enable(&GPIO, I2C_SCL_GPIO);

    const uint8_t rails[][2] = {
        {0x92, 0x1C},
        {0x93, 0x1C},
        {0x95, 0x0D},
        {0x97, 0x17},
    };
    for (size_t i = 0; i < sizeof(rails) / sizeof(rails[0]); i++) {
        if (!i2c_write_register(AXP2101_ADDR, rails[i][0], rails[i][1])) {
            esp_rom_printf("BSP splash: AXP2101 rail setup failed\n");
            return;
        }
    }
    if (!i2c_write_register(AXP2101_ADDR, AXP2101_LDO_ENABLE_REG, 0x2B) ||
        !tca9554_set_outputs(0x07) ||
        !i2c_write_register(TCA9554_ADDR, TCA9554_CONFIG_REG, 0xF8)) {
        esp_rom_printf("BSP splash: PMU or IO-expander setup failed\n");
        return;
    }

    if (!tca9554_set_outputs(0x06)) {
        esp_rom_printf("BSP splash: LCD reset assertion failed\n");
        return;
    }
    esp_rom_delay_us(20000);
    if (!tca9554_set_outputs(0x07)) {
        esp_rom_printf("BSP splash: LCD reset release failed\n");
        return;
    }
    esp_rom_delay_us(120000);

    lcd_init();
    if (s_spi_failed) {
        return;
    }
    static const char title[] = "Soul-Byte";
    static const uint16_t colors[] = {
        0x07FF, 0xF81F, 0xFFE0, 0x07E0, 0xF800, 0xFFFF,
    };
    const uint16_t title_x = (LCD_WIDTH - (sizeof(title) - 1) * 6 * 3 + 3) / 2;
    for (unsigned frame = 0; frame < 30; frame++) {
        lcd_draw_text(title, title_x, 48, 3, colors[frame % 6]);
        if (s_spi_failed) {
            return;
        }
        esp_rom_delay_us(100000);
    }

    static const char boot_message[] = "Bootloader ..";
    const uint8_t message_scale = 2;
    const uint16_t message_x =
        (LCD_WIDTH - ((sizeof(boot_message) - 1) * 6 - 1) * message_scale) / 2;
    lcd_draw_text(boot_message, message_x, 210, message_scale, 0x8410);
    if (s_spi_failed) {
        return;
    }
    esp_rom_delay_us(250000);
    lcd_draw_text("OK", message_x + (sizeof(boot_message) - 1) * 6 * message_scale,
                  210, message_scale, 0x07E0);
    if (s_spi_failed) {
        return;
    }

    gpio_input(0);
    bool download_requested =
        REG_READ(RTC_CNTL_STORE0_REG) == BSP_BOOTLOADER_DOWNLOAD_REQUEST_MAGIC;
    if (gpio_ll_get_level(&GPIO, 0) == 0 || download_requested) {
        lcd_draw_text("Download Mode", (LCD_WIDTH - (13 * 6 - 1) * 2) / 2,
                      260, 2, 0xFFE0);
        esp_rom_delay_us(250000);
        REG_WRITE(RTC_CNTL_STORE0_REG, 0);
        REG_SET_BIT(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
        esp_rom_software_reset_system();
    }
}
