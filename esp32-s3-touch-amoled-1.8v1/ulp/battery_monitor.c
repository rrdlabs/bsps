#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "ulp_riscv_gpio.h"
#include "ulp_riscv_utils.h"

#define PMU_SDA_GPIO GPIO_NUM_15
#define PMU_SCL_GPIO GPIO_NUM_14
#define PMU_I2C_ADDRESS 0x34
#define PMU_BATTERY_PERCENT_REGISTER 0xA4
#define I2C_HALF_PERIOD_CYCLES 300
#define I2C_SCL_WAIT_ITERATIONS 2000

volatile uint32_t battery_percent;
volatile uint32_t battery_valid;
volatile uint32_t battery_read_error;
volatile uint32_t low_battery_wake;
volatile uint32_t low_battery_threshold;

static void release_line(gpio_num_t gpio)
{
    ulp_riscv_gpio_output_level(gpio, 1);
}

static void pull_low(gpio_num_t gpio)
{
    ulp_riscv_gpio_output_level(gpio, 0);
}

static bool wait_for_scl_high(void)
{
    release_line(PMU_SCL_GPIO);
    for (uint32_t i = 0; i < I2C_SCL_WAIT_ITERATIONS; ++i) {
        if (ulp_riscv_gpio_get_level(PMU_SCL_GPIO) != 0) {
            return true;
        }
        ulp_riscv_delay_cycles(20);
    }
    return false;
}

static bool i2c_start(void)
{
    release_line(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    if (!wait_for_scl_high()) {
        return false;
    }
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    pull_low(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    pull_low(PMU_SCL_GPIO);
    return true;
}

static bool i2c_repeated_start(void)
{
    release_line(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    if (!wait_for_scl_high()) {
        return false;
    }
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    pull_low(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    pull_low(PMU_SCL_GPIO);
    return true;
}

static void i2c_stop(void)
{
    pull_low(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    (void)wait_for_scl_high();
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    release_line(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
}

static bool i2c_write_byte(uint8_t value)
{
    for (uint8_t bit = 0; bit < 8; ++bit) {
        if ((value & 0x80) != 0) {
            release_line(PMU_SDA_GPIO);
        } else {
            pull_low(PMU_SDA_GPIO);
        }
        ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
        if (!wait_for_scl_high()) {
            return false;
        }
        ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
        pull_low(PMU_SCL_GPIO);
        value <<= 1;
    }

    release_line(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    if (!wait_for_scl_high()) {
        return false;
    }
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    bool acknowledged = ulp_riscv_gpio_get_level(PMU_SDA_GPIO) == 0;
    pull_low(PMU_SCL_GPIO);
    return acknowledged;
}

static bool i2c_read_byte(uint8_t *value)
{
    *value = 0;
    release_line(PMU_SDA_GPIO);

    for (uint8_t bit = 0; bit < 8; ++bit) {
        *value <<= 1;
        ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
        if (!wait_for_scl_high()) {
            return false;
        }
        ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
        *value |= ulp_riscv_gpio_get_level(PMU_SDA_GPIO);
        pull_low(PMU_SCL_GPIO);
    }

    release_line(PMU_SDA_GPIO);
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    if (!wait_for_scl_high()) {
        return false;
    }
    ulp_riscv_delay_cycles(I2C_HALF_PERIOD_CYCLES);
    pull_low(PMU_SCL_GPIO);
    release_line(PMU_SDA_GPIO);
    return true;
}

static void configure_i2c_gpio(void)
{
    const gpio_num_t pins[] = {PMU_SDA_GPIO, PMU_SCL_GPIO};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        ulp_riscv_gpio_init(pins[i]);
        ulp_riscv_gpio_input_enable(pins[i]);
        ulp_riscv_gpio_output_enable(pins[i]);
        ulp_riscv_gpio_set_output_mode(pins[i], RTCIO_MODE_OUTPUT_OD);
        ulp_riscv_gpio_pullup(pins[i]);
        ulp_riscv_gpio_pulldown_disable(pins[i]);
        release_line(pins[i]);
    }
}

static bool read_battery_percentage(uint8_t *percentage)
{
    if (!i2c_start()) {
        return false;
    }
    if (!i2c_write_byte((PMU_I2C_ADDRESS << 1) | 0)) {
        i2c_stop();
        return false;
    }
    if (!i2c_write_byte(PMU_BATTERY_PERCENT_REGISTER)) {
        i2c_stop();
        return false;
    }
    if (!i2c_repeated_start()) {
        i2c_stop();
        return false;
    }
    if (!i2c_write_byte((PMU_I2C_ADDRESS << 1) | 1)) {
        i2c_stop();
        return false;
    }

    if (!i2c_read_byte(percentage)) {
        i2c_stop();
        return false;
    }
    i2c_stop();
    *percentage &= 0x7F;
    return *percentage <= 100;
}

int main(void)
{
    configure_i2c_gpio();

    uint8_t percentage = 0;
    if (read_battery_percentage(&percentage)) {
        battery_percent = percentage;
        battery_valid = 1;
        battery_read_error = 0;
        if (percentage <= low_battery_threshold) {
            low_battery_wake = 1;
            ulp_riscv_wakeup_main_processor();
        }
    } else {
        battery_read_error = 1;
    }

    return 0;
}
