/* SPDX-License-Identifier: GPL-2.0-only
 * Edge-driven GPIO model: captures the actual SS/CLK/MOSI pins of nand_bus.c.
 * It independently decodes LSB-first frames and returns register bits on MISO.
 * This verifies software transcripts; electrical/timing behavior requires hardware.
 */
#include "nand_bus.h"
#include <furi.h>
#include <furi_hal.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { Mosi, Miso, Clk, Ss, Dbg, Reset, PinCount };
const GpioPin gpio_ext_pc0 = {Mosi}, gpio_ext_pc1 = {Miso}, gpio_ext_pc3 = {Clk};
const GpioPin gpio_ext_pb2 = {Ss}, gpio_ext_pa4 = {Dbg}, gpio_ext_pb3 = {Reset};

typedef struct { uint8_t header; unsigned clocks; uint32_t value; } Frame;
static struct {
    bool levels[PinCount];
    GpioMode modes[PinCount];
    uint32_t tick, config, status, mmc_interrupt, mmc_status;
    unsigned config_reads, config_mismatch_at, reset_asserts, reset_releases;
    unsigned bits, data_word, read_calls, discarded_empty;
    uint64_t outgoing;
    uint32_t delay_us;
    uint32_t incoming;
    Frame frames[12000];
    unsigned frame_count;
} model;

static uint32_t pattern_word(unsigned word) {
    uint32_t value = 0;
    for(unsigned b = 0; b < 4; ++b) value |= (uint32_t)(uint8_t)(word * 4 + b) << (8 * b);
    return value;
}

static uint32_t register_read(uint8_t reg) {
    switch(reg) {
    case 0:
        ++model.config_reads;
        return model.config ^ (model.config_reads == model.config_mismatch_at ? 1u : 0u);
    case 4: return model.status;
    case 16:
    case 32: return pattern_word(model.data_word++);
    case 44: return 0;
    case 48: return model.mmc_interrupt;
    case 60: return model.mmc_status;
    default: assert(!"Unexpected register read"); return 0;
    }
}

void furi_hal_gpio_write(const GpioPin* pin, bool level) {
    unsigned id = pin->id;
    bool previous = model.levels[id];
    model.levels[id] = level;
    /* Reset must never be driven high by the implementation. */
    if(id == Reset) assert(!level);
    if(id == Ss && previous && !level) {
        model.bits = 0;
        model.outgoing = 0;
        model.read_calls = 0;
    }
    if(id == Clk && !previous && level && !model.levels[Ss]) {
        assert(model.bits < 48);
        if(model.levels[Mosi]) model.outgoing |= UINT64_C(1) << model.bits;
        ++model.bits;
        if(model.bits == 16 && (model.outgoing & 3) == 1)
            model.incoming = register_read((uint8_t)model.outgoing >> 2);
    }
    if(id == Ss && !previous && level) {
        if(model.bits == 0) { ++model.discarded_empty; return; }
        assert(model.frame_count < COUNT_OF(model.frames));
        uint8_t header = (uint8_t)model.outgoing;
        Frame* frame = &model.frames[model.frame_count++];
        frame->header = header;
        frame->clocks = model.bits;
        if((header & 3) == 1) {
            assert(model.bits == 48);
            /* Read header is followed by eight zero wait clocks. */
            assert(((model.outgoing >> 8) & 0xff) == 0);
            assert(model.read_calls == 32);
            frame->value = model.incoming;
        } else {
            assert((header & 3) == 2 && model.bits == 40);
            assert(model.read_calls == 0);
            frame->value = (uint32_t)(model.outgoing >> 8);
        }
    }
}

bool furi_hal_gpio_read(const GpioPin* pin) {
    assert(pin->id == Miso && !model.levels[Ss]);
    assert((model.outgoing & 3) == 1 && model.bits >= 17 && model.bits <= 48);
    ++model.read_calls;
    return (model.incoming >> (model.bits - 17)) & 1u;
}

void furi_hal_gpio_init(const GpioPin* pin, GpioMode mode, GpioPull pull, GpioSpeed speed) {
    (void)speed;
    model.modes[pin->id] = mode;
    if(pin->id == Reset) {
        assert(mode != GpioModeOutputPushPull);
        if(mode == GpioModeOutputOpenDrain) {
            assert(!model.levels[Reset]); ++model.reset_asserts;
        }
        if(mode == GpioModeInput) ++model.reset_releases;
    }
    if(pin->id == Miso && mode == GpioModeInput) assert(pull == GpioPullUp);
}
void furi_delay_us(uint32_t microseconds) { model.delay_us += microseconds; }
void furi_delay_ms(uint32_t milliseconds) { model.tick += milliseconds; }
uint32_t furi_get_tick(void) { return model.tick; }
uint32_t furi_ms_to_ticks(uint32_t milliseconds) { return milliseconds; }

static void setup(uint32_t config) {
    memset(&model, 0, sizeof(model));
    model.levels[Ss] = true;
    model.config = config;
    model.mmc_status = 1u << 24;
    model.mmc_interrupt = 0x23;
}
static void released(const NandBus* bus) {
    assert(!bus->active);
    for(unsigned i = 0; i < PinCount; ++i) assert(model.modes[i] == GpioModeAnalog);
    assert(model.reset_asserts == model.reset_releases);
    assert(!model.levels[Dbg]);
}
static unsigned write_values(uint8_t reg, uint32_t* values, unsigned capacity) {
    unsigned found = 0;
    for(unsigned i = 0; i < model.frame_count; ++i) {
        const Frame* f = &model.frames[i];
        if(f->header == ((reg << 2) | 2)) {
            assert(found < capacity);
            values[found++] = f->value;
        }
    }
    return found;
}
static void clear_frames(void) { model.frame_count = 0; model.data_word = 0; model.delay_us = 0; }

static void test_open_and_read(void) {
    setup(0x01198010);
    NandBus bus = {0}; uint32_t config = 0;
    assert(nand_bus_open(&bus, &config));
    assert(bus.active && !bus.emmc && config == model.config);
    assert(model.reset_asserts == 1 && model.reset_releases == 1);
    assert(model.levels[Dbg] && model.levels[Ss] && !model.levels[Clk]);
    assert(model.frame_count == 3 && model.config_reads == 3);
    assert(model.tick >= 100 && model.discarded_empty == 1);
    for(unsigned i = 0; i < 3; ++i) assert(model.frames[i].header == 1 && model.frames[i].clocks == 48);
    clear_frames(); uint8_t data[528];
    assert(nand_bus_read_page(&bus, 0x1234, data));
    for(unsigned i = 0; i < sizeof(data); ++i) assert(data[i] == (uint8_t)i);
    uint32_t values[140];
    assert(write_values(12, values, 140) == 2);
    assert(values[0] == 0x246800 && values[1] == 0);
    assert(write_values(8, values, 140) == 133 && values[0] == 3);
    for(unsigned i = 1; i < 133; ++i) assert(values[i] == 0);
    assert(model.data_word == 132);
    assert(model.frame_count == 270 && model.delay_us == 48568);
    puts("SFCX page read: 270 register frames, 48568 us programmed delay (model; excludes CPU/SD/busy waits)");
    nand_bus_close(&bus); released(&bus);
    assert(model.reset_asserts == 2);
}

static void test_erase_and_write(void) {
    setup(0x008a3020); NandBus bus = {0};
    assert(nand_bus_open(&bus, NULL)); clear_frames();
    assert(nand_bus_erase_block(&bus, 256));
    uint32_t values[140];
    assert(write_values(8, values, 140) == 3);
    assert(values[0] == 0xaa && values[1] == 0x55 && values[2] == 5);
    assert(write_values(0, values, 140) == 1 && values[0] == (model.config | 8));
    assert(write_values(12, values, 140) == 1 && values[0] == 256u * 512);
    clear_frames(); uint8_t data[528];
    for(unsigned i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)i;
    assert(nand_bus_write_page(&bus, 257, data));
    assert(write_values(16, values, 140) == 132);
    for(unsigned i = 0; i < 132; ++i) assert(values[i] == pattern_word(i));
    /* The buffer data word must precede its REG_TO_PAGE_BUF command. */
    unsigned pairs = 0;
    for(unsigned i = 0; i < model.frame_count; ++i) {
        if(model.frames[i].header == ((16u << 2) | 2u)) {
            assert(i + 1 < model.frame_count);
            assert(model.frames[i + 1].header == ((8u << 2) | 2u));
            assert(model.frames[i + 1].value == 1);
            ++pairs;
        }
    }
    assert(pairs == 132);
    assert(write_values(8, values, 140) == 135);
    for(unsigned i = 0; i < 132; ++i) assert(values[i] == 1);
    assert(values[132] == 0x55 && values[133] == 0xaa && values[134] == 4);
    assert(write_values(12, values, 140) == 2 && values[0] == 0 && values[1] == 257u * 512);
    nand_bus_close(&bus); released(&bus);
}

static void test_emmc(void) {
    setup(0xc0462002); NandBus bus = {0}; uint32_t config;
    assert(nand_bus_open(&bus, &config) && bus.emmc && config == 0xc0462002);
    clear_frames(); uint8_t data[528]; memset(data, 0, sizeof(data));
    assert(nand_bus_read_page(&bus, 0x17fff, data));
    for(unsigned i = 0; i < 512; ++i) assert(data[i] == (uint8_t)i);
    for(unsigned i = 512; i < 528; ++i) assert(data[i] == 0xff);
    uint32_t values[140];
    assert(write_values(8, values, 140) == 4);
    assert(values[0] == 0xffff0000 && values[1] == 512);
    assert(values[2] == 0x2fffe00 && values[3] == 0);
    assert(write_values(12, values, 140) == 4);
    assert(values[0] == 0x071a0000 && values[1] == 0x101a0000 &&
           values[2] == 0x113a0010 && values[3] == 0x07000000);
    clear_frames();
    assert(nand_bus_write_page(&bus, 0x17fff, data));
    assert(write_values(32, values, 140) == 128);
    for(unsigned i = 0; i < 128; ++i) assert(values[i] == pattern_word(i));
    assert(write_values(12, values, 140) == 4 && values[2] == 0x183a0000);
    clear_frames();
    assert(!nand_bus_read_page(&bus, 0x18000, data));
    assert(bus.status == NAND_BUS_ERROR_ADDRESS && model.frame_count == 0);
    released(&bus);
}

static void test_failures(void) {
    const uint32_t invalid[] = {0, 0xffffffff};
    for(unsigned i = 0; i < COUNT_OF(invalid); ++i) {
        setup(invalid[i]); NandBus bus = {0}; uint32_t config = 123;
        assert(!nand_bus_open(&bus, &config) && config == 0);
        assert(bus.status == NAND_BUS_ERROR_CONFIG); released(&bus);
    }
    setup(0x01198010); model.config_mismatch_at = 3;
    NandBus bus = {0}; uint8_t data[528];
    assert(!nand_bus_open(&bus, NULL)); released(&bus);
    setup(0x01198010); assert(nand_bus_open(&bus, NULL));
    model.status = 1;
    assert(!nand_bus_read_page(&bus, 0, data));
    assert(bus.status == (NAND_BUS_ERROR_TIMEOUT | 1)); released(&bus);
    assert(model.tick >= 2100);
    setup(0x01198010); assert(nand_bus_open(&bus, NULL)); model.status = 0x20;
    assert(!nand_bus_read_page(&bus, 0, data) && bus.status == 0x20); released(&bus);
    setup(0x01198010); assert(nand_bus_open(&bus, NULL)); model.status = UINT32_MAX;
    assert(!nand_bus_read_page(&bus, 0, data) && bus.status == UINT32_MAX); released(&bus);
    setup(0x01198010); assert(nand_bus_open(&bus, NULL));
    assert(!nand_bus_erase_block(&bus, 1) && bus.status == NAND_BUS_ERROR_ADDRESS); released(&bus);
    setup(0x01198010); assert(nand_bus_open(&bus, NULL)); clear_frames();
    assert(!nand_bus_read_page(&bus, 0x800000, data) && bus.status == NAND_BUS_ERROR_ADDRESS);
    assert(model.frame_count == 0); released(&bus);
    assert(!nand_bus_write_page(&bus, 0, data) && bus.status == NAND_BUS_ERROR_INACTIVE); released(&bus);
    setup(0xc0462002); model.mmc_status = 0;
    assert(!nand_bus_open(&bus, NULL) && bus.status == NAND_BUS_ERROR_TIMEOUT); released(&bus);
    setup(0xc0462002); assert(nand_bus_open(&bus, NULL)); model.mmc_interrupt = 0x8000;
    assert(!nand_bus_read_page(&bus, 0, data) && bus.status == 0x8000); released(&bus);
    setup(0xc0462002); assert(nand_bus_open(&bus, NULL)); model.mmc_interrupt = 0;
    assert(!nand_bus_read_page(&bus, 0, data) && bus.status == NAND_BUS_ERROR_TIMEOUT); released(&bus);
}

int main(void) {
    test_open_and_read(); test_erase_and_write(); test_emmc(); test_failures();
    puts("GPIO protocol tests passed (edge framing, read/write/erase, eMMC bounds, failures)");
    return 0;
}
