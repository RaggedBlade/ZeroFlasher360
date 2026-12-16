/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdlib.h>
void* zf_usb_test_calloc(size_t count, size_t size);
#define ZF_USB_ALLOC_MOCK 1
#define calloc zf_usb_test_calloc
