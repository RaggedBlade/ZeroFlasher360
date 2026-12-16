/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include "furi_hal.h"
#include "stm32wbxx_ll_spi.h"
typedef enum {
    FuriHalSpiBusHandleEventInit, FuriHalSpiBusHandleEventDeinit,
    FuriHalSpiBusHandleEventActivate, FuriHalSpiBusHandleEventDeactivate,
} FuriHalSpiBusHandleEvent;
typedef struct FuriHalSpiBusHandle FuriHalSpiBusHandle;
typedef struct { SPI_TypeDef* spi; const FuriHalSpiBusHandle* current_handle; } FuriHalSpiBus;
struct FuriHalSpiBusHandle {
    FuriHalSpiBus* bus;
    void (*callback)(const FuriHalSpiBusHandle*, FuriHalSpiBusHandleEvent);
    const GpioPin *miso, *mosi, *sck, *cs;
};
extern FuriHalSpiBus furi_hal_spi_bus_r;
void furi_hal_spi_bus_handle_init(const FuriHalSpiBusHandle*);
void furi_hal_spi_bus_handle_deinit(const FuriHalSpiBusHandle*);
void furi_hal_spi_acquire(const FuriHalSpiBusHandle*);
void furi_hal_spi_release(const FuriHalSpiBusHandle*);
