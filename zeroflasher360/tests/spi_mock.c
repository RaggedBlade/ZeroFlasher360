/* SPDX-License-Identifier: GPL-2.0-only */
#include <furi_hal_spi.h>
#include <assert.h>
#include <limits.h>

const GpioPin gpio_ext_pa7 = {6}, gpio_ext_pa6 = {7};
static SPI_TypeDef peripheral;
FuriHalSpiBus furi_hal_spi_bus_r = {&peripheral, NULL};
uint32_t zf_mock_apb;
bool zf_mock_stale_rx, zf_mock_hold_busy, zf_mock_deferred;
unsigned zf_mock_rx_pause;
unsigned zf_mock_spi_tx, zf_mock_spi_acquires, zf_mock_spi_releases;
unsigned zf_mock_spi_writes8, zf_mock_spi_writes16, zf_mock_phase_changes;
unsigned zf_mock_spi_reads8, zf_mock_spi_reads16;
static unsigned rx_threshold = 1;
unsigned zf_mock_stall_after = UINT_MAX;
uint32_t zf_mock_cycles, zf_mock_jump_by;
unsigned zf_mock_jump_at = UINT_MAX, zf_mock_peak_rx;
bool zf_mock_hold_rx, zf_mock_rx_burst, zf_mock_hold_tail_rx;
static uint8_t fifo[4];
static unsigned count, head;
static uint8_t tx_fifo[5]; /* Four TX FIFO bytes plus the shift register. */
static unsigned tx_count, tx_head;
static void advance(SPI_TypeDef* s);

unsigned zf_mock_gpio_pairs;
void zf_test_gpio_low_data(const GpioPin* clk, const GpioPin* mosi, bool high) {
    assert(clk->id == gpio_ext_pc3.id && mosi->id == gpio_ext_pc0.id);
    ++zf_mock_gpio_pairs;
    furi_hal_gpio_write(clk, false);
    furi_hal_gpio_write(mosi, high);
}
uint32_t zf_test_cycles(void) {
    zf_mock_cycles += 64;
    if(zf_mock_spi_tx >= zf_mock_jump_at) {
        zf_mock_cycles += zf_mock_jump_by; zf_mock_jump_at = UINT_MAX;
    }
    return zf_mock_cycles;
}
uint32_t furi_hal_cortex_instructions_per_microsecond(void) { return 64; }
void furi_hal_gpio_init_ex(const GpioPin* pin, GpioMode mode, int pull, int speed, int alt) {
    assert(alt == GpioAltFn5SPI1); furi_hal_gpio_init(pin, mode, pull, speed);
}
void furi_hal_spi_bus_handle_init(const FuriHalSpiBusHandle* h) { h->callback(h, FuriHalSpiBusHandleEventInit); }
void furi_hal_spi_bus_handle_deinit(const FuriHalSpiBusHandle* h) { h->callback(h, FuriHalSpiBusHandleEventDeinit); }
void furi_hal_spi_acquire(const FuriHalSpiBusHandle* h) {
    assert(!h->bus->current_handle); h->bus->current_handle = h;
    ++zf_mock_spi_acquires; h->callback(h, FuriHalSpiBusHandleEventActivate);
}
void furi_hal_spi_release(const FuriHalSpiBusHandle* h) {
    assert(h->bus->current_handle == h);
    h->callback(h, FuriHalSpiBusHandleEventDeactivate);
    h->bus->current_handle = NULL; ++zf_mock_spi_releases;
}
void LL_SPI_Init(SPI_TypeDef* s, LL_SPI_InitTypeDef* c) {
    assert(c->BitOrder == LL_SPI_LSB_FIRST && c->ClockPolarity == LL_SPI_POLARITY_LOW);
    assert(c->DataWidth == 8 && c->ClockPhase == LL_SPI_PHASE_1EDGE);
    s->phase = c->ClockPhase; s->baud = c->BaudRate; count = head = tx_count = tx_head = 0;
    if(zf_mock_stale_rx) { fifo[0] = 0xa5; count = 1; zf_mock_stale_rx = false; }
}
void LL_SPI_SetRxFIFOThreshold(SPI_TypeDef* s, uint32_t value) {
    /* Acquisition and an odd tail can select byte RX with data still pending. */
    (void)s; assert(!tx_count && (value == 0 || value == 1)); rx_threshold = value ? 1 : 2;
}
void LL_SPI_ClearFlag_OVR(SPI_TypeDef* s) { (void)s; assert(!count); }
void LL_SPI_Enable(SPI_TypeDef* s) { (void)s; }
void LL_SPI_Disable(SPI_TypeDef* s) { (void)s; }
void LL_SPI_SetClockPhase(SPI_TypeDef* s, uint32_t value) {
    assert(!count && !tx_count); s->phase = value; ++zf_mock_phase_changes;
}
bool LL_SPI_IsActiveFlag_BSY(SPI_TypeDef* s) {
    if(zf_mock_deferred && tx_count) advance(s);
    return zf_mock_hold_busy || tx_count;
}
bool LL_SPI_IsActiveFlag_TXE(SPI_TypeDef* s) {
    if(zf_mock_deferred && tx_count > 3) advance(s);
    return zf_mock_spi_tx < zf_mock_stall_after && tx_count <= 3;
}
bool LL_SPI_IsActiveFlag_RXNE(SPI_TypeDef* s) {
    if(zf_mock_hold_rx || (zf_mock_hold_tail_rx && rx_threshold == 1 && count == 1)) return false;
    if(zf_mock_deferred) {
        if(zf_mock_rx_burst) { while(tx_count) advance(s); }
        else if(count < rx_threshold && tx_count && !zf_mock_rx_pause) advance(s);
        if(zf_mock_rx_pause) --zf_mock_rx_pause;
    }
    return count >= rx_threshold;
}
static void shift_byte(SPI_TypeDef* s, uint8_t byte) {
    assert(count < sizeof(fifo)); uint8_t response = 0;
    for(unsigned i = 0; i < 8; ++i) {
        furi_hal_gpio_write(&gpio_ext_pb3, false);
        furi_hal_gpio_write(&gpio_ext_pa7, byte & 1); byte >>= 1;
        furi_hal_gpio_write(&gpio_ext_pb3, true);
        if(s->phase == LL_SPI_PHASE_2EDGE && furi_hal_gpio_read(&gpio_ext_pa6)) response |= 1u << i;
        furi_hal_gpio_write(&gpio_ext_pb3, false);
    }
    fifo[(head + count) % sizeof(fifo)] = response; ++count; ++zf_mock_spi_tx;
    if(count > zf_mock_peak_rx) zf_mock_peak_rx = count;
}
static void advance(SPI_TypeDef* s) {
    assert(tx_count);
    uint8_t byte = tx_fifo[tx_head];
    tx_head = (tx_head + 1) % sizeof(tx_fifo); --tx_count;
    shift_byte(s, byte);
}
static void enqueue(SPI_TypeDef* s, uint8_t byte) {
    if(!zf_mock_deferred) { shift_byte(s, byte); return; }
    assert(tx_count < sizeof(tx_fifo));
    tx_fifo[(tx_head + tx_count) % sizeof(tx_fifo)] = byte; ++tx_count;
    /* Model a CPU preemption: queued bytes keep arriving at RX autonomously. */
    if(count + tx_count > sizeof(fifo)) while(tx_count) advance(s);
}
void LL_SPI_TransmitData8(SPI_TypeDef* s, uint8_t byte) {
    ++zf_mock_spi_writes8; enqueue(s, byte);
}
void LL_SPI_TransmitData16(SPI_TypeDef* s, uint16_t pair) {
    ++zf_mock_spi_writes16;
    /* RM0434 data packing: low byte is the oldest 8-bit frame. */
    enqueue(s, (uint8_t)pair); enqueue(s, (uint8_t)(pair >> 8));
}
static uint8_t receive_byte(void) {
    assert(count); uint8_t byte = fifo[head]; head = (head + 1) % sizeof(fifo); --count; return byte;
}
uint8_t LL_SPI_ReceiveData8(SPI_TypeDef* s) {
    (void)s; ++zf_mock_spi_reads8; return receive_byte();
}
uint16_t LL_SPI_ReceiveData16(SPI_TypeDef* s) {
    (void)s; assert(count >= 2); ++zf_mock_spi_reads16;
    uint16_t low = receive_byte(); return low | ((uint16_t)receive_byte() << 8);
}
