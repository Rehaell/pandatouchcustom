#pragma once

#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/ledc.h"

/**
 * BIGTREETECH Panda Touch (ESP32-S3R8) Hardware Pinout & Configuration
 *
 * MCU:     ESP32-S3R8 (Dual-core Xtensa LX7 @ 240 MHz)
 * Flash:   16 MB DIO @ 80 MHz
 * PSRAM:   8 MB Octal @ 80 MHz
 * Display: 5.0" 800x480 IPS TFT, 16-bit Parallel RGB565 (DE mode)
 * Touch:   Goodix GT911 Capacitive Touch (I2C0)
 * Expand:  Rear 4-pin I2C header (I2C1) for Panda Sense (AHT30 @ 0x38)
 * USB-C:   CH340K USB-to-UART bridge (UART0) for flashing, serial log & power
 * USB-A:   Native ESP32-S3 USB OTG Host (GPIO19 D-, GPIO20 D+)
 */

/* ---------------- Firmware Metadata ---------------- */
#define PANDA_FW_NAME              "PandaTouch Custom"
#define PANDA_FW_VERSION           "0.10.10"

/* ---------------- Display (800x480 16-bit RGB565 DE Mode) ---------------- */
#define PANDA_LCD_H_RES            800
#define PANDA_LCD_V_RES            480
#define PANDA_LCD_PCLK_HZ          (14800000)

/* Porch timings for 5" 800x480 IPS in DE mode */
#define PANDA_LCD_HSYNC_PULSE      1
#define PANDA_LCD_HSYNC_BACK_PORCH 16
#define PANDA_LCD_HSYNC_FRONT_PORCH 16
#define PANDA_LCD_VSYNC_PULSE      1
#define PANDA_LCD_VSYNC_BACK_PORCH 16
#define PANDA_LCD_VSYNC_FRONT_PORCH 16

/* Control pins */
#define PANDA_LCD_PIN_PCLK         GPIO_NUM_5
#define PANDA_LCD_PIN_DE           GPIO_NUM_38
#define PANDA_LCD_PIN_HSYNC        GPIO_NUM_NC   /* Unused in DE mode */
#define PANDA_LCD_PIN_VSYNC        GPIO_NUM_NC   /* Unused in DE mode */
#define PANDA_LCD_PIN_RST          GPIO_NUM_46

/* 16-bit Parallel RGB Data Pins */
/* Red: R0..R4 */
#define PANDA_LCD_PIN_R0           GPIO_NUM_6
#define PANDA_LCD_PIN_R1           GPIO_NUM_7
#define PANDA_LCD_PIN_R2           GPIO_NUM_8
#define PANDA_LCD_PIN_R3           GPIO_NUM_9
#define PANDA_LCD_PIN_R4           GPIO_NUM_10
/* Green: G0..G5 */
#define PANDA_LCD_PIN_G0           GPIO_NUM_11
#define PANDA_LCD_PIN_G1           GPIO_NUM_12
#define PANDA_LCD_PIN_G2           GPIO_NUM_13
#define PANDA_LCD_PIN_G3           GPIO_NUM_14
#define PANDA_LCD_PIN_G4           GPIO_NUM_15
#define PANDA_LCD_PIN_G5           GPIO_NUM_16
/* Blue: B0..B4 */
#define PANDA_LCD_PIN_B0           GPIO_NUM_17
#define PANDA_LCD_PIN_B1           GPIO_NUM_18
#define PANDA_LCD_PIN_B2           GPIO_NUM_48
#define PANDA_LCD_PIN_B3           GPIO_NUM_47
#define PANDA_LCD_PIN_B4           GPIO_NUM_39

/* Bounce buffer height in lines (allocated in internal SRAM for tear-free DMA) */
#define PANDA_LCD_BOUNCE_LINES     10

/* ---------------- Backlight PWM (LEDC) ---------------- */
#define PANDA_BL_PIN               GPIO_NUM_21
#define PANDA_BL_LEDC_TIMER        LEDC_TIMER_0
#define PANDA_BL_LEDC_MODE         LEDC_LOW_SPEED_MODE
#define PANDA_BL_LEDC_CHANNEL      LEDC_CHANNEL_0
#define PANDA_BL_LEDC_FREQ_HZ      25000
#define PANDA_BL_LEDC_RES          LEDC_TIMER_10_BIT
#define PANDA_BL_DEFAULT_PCT       80

/* ---------------- Touch Controller (GT911 on I2C0) ---------------- */
#define PANDA_TOUCH_I2C_PORT       I2C_NUM_0
#define PANDA_TOUCH_I2C_SCL        GPIO_NUM_1
#define PANDA_TOUCH_I2C_SDA        GPIO_NUM_2
#define PANDA_TOUCH_I2C_FREQ_HZ    400000
#define PANDA_TOUCH_PIN_INT        GPIO_NUM_40
#define PANDA_TOUCH_PIN_RST        GPIO_NUM_41
#define PANDA_TOUCH_ADDR_PRIMARY   0x5D
#define PANDA_TOUCH_ADDR_SECONDARY 0x14

/* ---------------- Expansion I2C Bus (Panda Sense / AHT30 on I2C1) ---------------- */
#define PANDA_EXP_I2C_PORT         I2C_NUM_1
#define PANDA_EXP_I2C_SCL          GPIO_NUM_3
#define PANDA_EXP_I2C_SDA          GPIO_NUM_4
#define PANDA_EXP_I2C_FREQ_HZ      100000
#define PANDA_AHT30_I2C_ADDR       0x38

/* ---------------- Native USB OTG Host (USB-A Port) ---------------- */
#define PANDA_USB_DN_PIN           GPIO_NUM_19
#define PANDA_USB_DP_PIN           GPIO_NUM_20

/* ---------------- LVGL Task Configuration ---------------- */
#define PANDA_LVGL_TICK_MS         2
#define PANDA_LVGL_TASK_STACK      8192
#define PANDA_LVGL_TASK_PRIO       5
#define PANDA_LVGL_TASK_CORE       1
