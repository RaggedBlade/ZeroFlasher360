/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include "furi.h"
typedef struct { unsigned id; } GpioPin;
extern const GpioPin gpio_ext_pa7, gpio_ext_pa6;
extern const GpioPin gpio_ext_pc0, gpio_ext_pc1, gpio_ext_pc3, gpio_ext_pb2, gpio_ext_pa4, gpio_ext_pb3;
typedef enum { GpioModeAnalog, GpioModeOutputOpenDrain, GpioModeInput, GpioModeOutputPushPull, GpioModeAltFunctionPushPull } GpioMode;
typedef int GpioPull;
typedef int GpioSpeed;
enum { GpioPullNo, GpioPullUp, GpioSpeedLow, GpioPullDown, GpioSpeedVeryHigh, GpioAltFn5SPI1 };
void furi_hal_gpio_init_ex(const GpioPin*, GpioMode, int, int, int);
void furi_hal_gpio_write(const GpioPin*, bool);
bool furi_hal_gpio_read(const GpioPin*);
void furi_hal_gpio_init(const GpioPin*, GpioMode, int, int);
void furi_delay_us(uint32_t);
void furi_delay_ms(uint32_t);
uint32_t furi_get_tick(void);
uint32_t furi_ms_to_ticks(uint32_t);
struct usb_device_descriptor { uint16_t idVendor, idProduct; };
typedef struct { struct usb_device_descriptor* dev_descr; } FuriHalUsbInterface;
extern FuriHalUsbInterface usb_cdc_single;
FuriHalUsbInterface* furi_hal_usb_get_config(void);
bool furi_hal_usb_is_locked(void);
bool furi_hal_usb_set_config(FuriHalUsbInterface*, void*);
