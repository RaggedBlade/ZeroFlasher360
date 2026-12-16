/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include "furi.h"
#define CDC_DATA_SZ 64
typedef enum { CdcStateDisconnected, CdcStateConnected } CdcState;
typedef enum { CdcCtrlLineNone = 0, CdcCtrlLineDTR = 1 } CdcCtrlLine;
struct usb_cdc_line_coding { uint32_t dwDTERate; };
typedef struct {
    void (*tx_ep_callback)(void*);
    void (*rx_ep_callback)(void*);
    void (*state_callback)(void*, CdcState);
    void (*config_callback)(void*, struct usb_cdc_line_coding*);
    void (*ctrl_line_callback)(void*, CdcCtrlLine);
} CdcCallbacks;
void furi_hal_cdc_set_callbacks(uint8_t, CdcCallbacks*, void*);
int32_t furi_hal_cdc_receive(uint8_t, uint8_t*, uint16_t);
void furi_hal_cdc_send(uint8_t, uint8_t*, uint16_t);
