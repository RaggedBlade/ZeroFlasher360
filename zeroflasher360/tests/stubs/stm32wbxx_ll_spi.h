/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct { uint32_t phase, baud; } SPI_TypeDef;
typedef struct {
    uint32_t Mode, TransferDirection, DataWidth, ClockPolarity, ClockPhase;
    uint32_t NSS, BaudRate, BitOrder, CRCCalculation, CRCPoly;
} LL_SPI_InitTypeDef;
#define SPI_CR1_BR_Pos 3
#define LL_SPI_MODE_MASTER 1
#define LL_SPI_FULL_DUPLEX 2
#define LL_SPI_DATAWIDTH_8BIT 8
#define LL_SPI_POLARITY_LOW 0
#define LL_SPI_PHASE_1EDGE 0
#define LL_SPI_PHASE_2EDGE 1
#define LL_SPI_NSS_SOFT 3
#define LL_SPI_LSB_FIRST 4
#define LL_SPI_CRCCALCULATION_DISABLE 0
#define LL_SPI_RX_FIFO_TH_QUARTER 1
#define LL_SPI_RX_FIFO_TH_HALF 0
void LL_SPI_Init(SPI_TypeDef*, LL_SPI_InitTypeDef*);
void LL_SPI_SetRxFIFOThreshold(SPI_TypeDef*, uint32_t);
void LL_SPI_Enable(SPI_TypeDef*);
void LL_SPI_Disable(SPI_TypeDef*);
void LL_SPI_SetClockPhase(SPI_TypeDef*, uint32_t);
void LL_SPI_ClearFlag_OVR(SPI_TypeDef*);
bool LL_SPI_IsActiveFlag_BSY(SPI_TypeDef*);
bool LL_SPI_IsActiveFlag_TXE(SPI_TypeDef*);
bool LL_SPI_IsActiveFlag_RXNE(SPI_TypeDef*);
void LL_SPI_TransmitData8(SPI_TypeDef*, uint8_t);
void LL_SPI_TransmitData16(SPI_TypeDef*, uint16_t);
uint8_t LL_SPI_ReceiveData8(SPI_TypeDef*);
uint16_t LL_SPI_ReceiveData16(SPI_TypeDef*);
