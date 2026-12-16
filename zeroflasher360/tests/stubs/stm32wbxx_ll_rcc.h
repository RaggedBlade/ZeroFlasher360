/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdint.h>
#define RCC_CFGR_PPRE2_Pos 11
extern uint32_t zf_mock_apb;
static inline uint32_t LL_RCC_GetAPB2Prescaler(void) { return zf_mock_apb << RCC_CFGR_PPRE2_Pos; }
