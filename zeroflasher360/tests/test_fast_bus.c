/* SPDX-License-Identifier: GPL-2.0-only */
#define main shared_bus_tests
#define furi_hal_gpio_write model_gpio_write
#define furi_hal_gpio_read model_gpio_read
#define furi_hal_gpio_init model_gpio_init
#include "../../tests/test_nand_bus.c"
#undef main
#undef furi_hal_gpio_write
#undef furi_hal_gpio_read
#undef furi_hal_gpio_init
#include "../zf_host.h"
#include <limits.h>

extern unsigned zf_mock_spi_tx, zf_mock_stall_after, zf_mock_spi_acquires, zf_mock_spi_releases;
extern uint32_t zf_mock_apb;
extern bool zf_mock_stale_rx, zf_mock_hold_busy, zf_mock_deferred;
extern unsigned zf_mock_rx_pause;
extern unsigned zf_mock_spi_writes8, zf_mock_spi_writes16, zf_mock_phase_changes;
extern unsigned zf_mock_spi_reads8, zf_mock_spi_reads16;
extern uint32_t zf_mock_cycles, zf_mock_jump_by;
extern unsigned zf_mock_jump_at, zf_mock_peak_rx;
extern bool zf_mock_hold_rx, zf_mock_rx_burst, zf_mock_hold_tail_rx;
extern unsigned zf_mock_gpio_pairs;
static bool inject_data_fault, inject_write_fault;
static unsigned data_fault_after;
static unsigned aborted;
static uint32_t clock_override;
static const GpioPin* mapped(const GpioPin* pin) {
    if(zf_transport_profile() != ZfTransportSpi1) return pin;
    if(pin == &gpio_ext_pa7) return &gpio_ext_pc0;
    if(pin == &gpio_ext_pa6) return &gpio_ext_pc1;
    if(pin == &gpio_ext_pb3) return &gpio_ext_pc3;
    if(pin == &gpio_ext_pc3) return &gpio_ext_pb2;
    if(pin == &gpio_ext_pb2) return &gpio_ext_pb3;
    return pin;
}
void furi_hal_gpio_write(const GpioPin* physical, bool level) {
    const GpioPin* pin = mapped(physical);
    if(pin->id == Ss && level && !zf_transport_ok() && model.bits) {
        ++aborted; model.bits = 0; /* An aborted partial frame is not a successful register transfer. */
    }
    model_gpio_write(pin, level);
    if(inject_write_fault && pin->id == Ss && level && model.bits == 40 &&
       ((model.outgoing & 0xff) == 0x42 || (model.outgoing & 0xff) == 0x82) && !data_fault_after--) {
        zf_mock_stall_after = zf_mock_spi_tx;
        inject_write_fault = false;
    }
    if(pin->id == Clk && level && model.bits == 16 && (model.outgoing & 0xff) == 0xb1)
        model.incoming = clock_override;
    if(inject_data_fault && pin->id == Clk && level && model.bits == 16 &&
       ((model.outgoing & 0xff) == 0x41 || (model.outgoing & 0xff) == 0x81) && !data_fault_after--) {
        zf_mock_stall_after = zf_mock_spi_tx + 1;
        inject_data_fault = false;
    }
}
bool furi_hal_gpio_read(const GpioPin* pin) { return model_gpio_read(mapped(pin)); }
void furi_hal_gpio_init(const GpioPin* pin, GpioMode mode, int pull, int speed) {
    model_gpio_init(mapped(pin), mode, pull, speed);
}

static void stream_setup(NandBus* bus, uint32_t config) {
    if(bus->active) nand_bus_close(bus);
    *bus = (NandBus){0}; clock_override = 0;
    zf_mock_stall_after = UINT_MAX; zf_mock_hold_busy = false;
    /* Each vector starts a fresh test, often with a different media type. */
    assert(zf_transport_select(zf_transport_profile()));
    zf_transport_clock(0);
    setup(config); assert(nand_bus_open(bus, NULL));
    zf_transport_accept(32000000, config, false); clear_frames();
}
static void test_gpio_combined_edges(void) {
    NandBus bus = {0}; uint32_t values[2];
    const ZfTransportProfile profiles[] = {ZfTransportSafe, ZfTransportFastGpio, ZfTransportFastGpio, ZfTransportFastGpio, ZfTransportSpi1};
    for(unsigned p = 0; p < COUNT_OF(profiles); ++p) {
        assert(zf_transport_select(profiles[p])); zf_transport_clock(4000);
        stream_setup(&bus, 0x1198010);
        if(p == 2) zf_transport_reference(true);
        if(p == 3) zf_transport_accept(250000, 0x1198010, true);
        clear_frames(); unsigned before = zf_mock_gpio_pairs;
        zf_transport_write(16, 0x962be14d);
        assert(zf_transport_read(0) == bus.config);
        assert(zf_mock_gpio_pairs - before == (p == 1 ? 56U : 0U));
        assert(write_values(16, values, COUNT_OF(values)) == 1 && values[0] == 0x962be14d);
        assert(model.frame_count == 2 && model.frames[0].clocks == 40 && model.frames[1].clocks == 48);
        nand_bus_close(&bus);
    }
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_write_fifo_phases(void) {
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    NandBus bus = {0}; uint32_t values[2];
    stream_setup(&bus, 0x1198010);
    zf_mock_peak_rx = 0; zf_mock_deferred = zf_mock_rx_burst = true;
    zf_transport_write(16, 0xa5f0c312);
    assert(zf_transport_ok() && zf_mock_peak_rx == 4);
    assert(write_values(16, values, 2) == 1 && values[0] == 0xa5f0c312);
    zf_mock_deferred = zf_mock_rx_burst = false;
    zf_mock_cycles = UINT32_MAX - 128;
    zf_transport_write(16, 0x12345678);
    assert(zf_transport_ok() && zf_mock_cycles < 4096);
    assert(zf_transport_read(0) == bus.config);
    nand_bus_close(&bus);
    for(unsigned fault = 0; fault < 6; ++fault) {
        stream_setup(&bus, 0x1198010);
        if(fault == 0) zf_mock_hold_rx = true;
        if(fault == 1) zf_mock_hold_busy = true;
        if(fault == 2) zf_mock_stall_after = zf_mock_spi_tx;
        if(fault == 5) zf_mock_hold_tail_rx = true;
        if(fault == 3 || fault == 4) {
            zf_mock_jump_at = zf_mock_spi_tx + (fault == 3 ? 3 : 5);
            zf_mock_jump_by = 64 * 10000;
        }
        unsigned packed = zf_mock_spi_writes16, bytes = zf_mock_spi_writes8;
        uint32_t before = zf_mock_cycles;
        zf_transport_write(16, 0x87654321);
        assert(!zf_transport_ok());
        assert((uint32_t)(zf_mock_cycles - before) >= 64 * 10000 &&
               (uint32_t)(zf_mock_cycles - before) < 64 * 10100);
        if(fault >= 3) {
            assert(zf_mock_spi_writes16 - packed == 2);
            assert(zf_mock_spi_writes8 - bytes == (fault == 3 ? 0U : 1U));
        }
        zf_mock_hold_rx = zf_mock_hold_busy = zf_mock_hold_tail_rx = false;
        zf_mock_stall_after = zf_mock_jump_at = UINT_MAX;
        nand_bus_close(&bus);
    }
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_fifo_phases(void) {
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    NandBus bus = {0};
    stream_setup(&bus, 0x1198010);
    zf_mock_peak_rx = 0; zf_mock_deferred = zf_mock_rx_burst = true;
    assert(zf_transport_read(0) == bus.config && zf_mock_peak_rx == 4);
    zf_mock_deferred = zf_mock_rx_burst = false;
    zf_mock_cycles = UINT32_MAX - 128;
    assert(zf_transport_read(0) == bus.config && zf_transport_ok() && zf_mock_cycles < 4096);
    nand_bus_close(&bus);
    for(unsigned fault = 0; fault < 5; ++fault) {
        stream_setup(&bus, 0x1198010);
        if(fault == 0) zf_mock_hold_rx = true;
        if(fault == 1) zf_mock_hold_busy = true;
        if(fault == 2) zf_mock_stall_after = zf_mock_spi_tx;
        if(fault >= 3) {
            zf_mock_jump_at = zf_mock_spi_tx + (fault == 3 ? 3 : 5);
            zf_mock_jump_by = 64 * 10000;
        }
        unsigned tx = zf_mock_spi_writes16;
        uint32_t before = zf_mock_cycles;
        assert(zf_transport_read(0) == UINT32_MAX && !zf_transport_ok());
        assert((uint32_t)(zf_mock_cycles - before) >= 64 * 10000 &&
               (uint32_t)(zf_mock_cycles - before) < 64 * 10100);
        if(fault >= 3) assert(zf_mock_spi_writes16 - tx == (fault == 3 ? 2U : 3U));
        zf_mock_hold_rx = zf_mock_hold_busy = false;
        zf_mock_stall_after = zf_mock_jump_at = UINT_MAX;
        nand_bus_close(&bus);
    }
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_bulk_pages(void) {
    NandBus bus = {0}; uint8_t expected[528], guarded[530];
    uint8_t frames[sizeof(model.frames)];
    const ZfTransportProfile profiles[] = {ZfTransportSafe, ZfTransportFastGpio, ZfTransportSpi1, ZfTransportSpi1, ZfTransportSpi1};
    for(unsigned p = 0; p < sizeof(profiles) / sizeof(profiles[0]); ++p) {
        assert(zf_transport_select(profiles[p])); zf_transport_clock(32000);
        stream_setup(&bus, 0x1198010);
        if(p == 3) zf_transport_reference(true);
        if(p == 4) zf_transport_accept(250000, 0x1198010, true);
        /* Explicit predecessor transcript: independent of the new bulk hook. */
        zf_transport_write(4, zf_transport_read(4));
        zf_transport_write(12, 7u << 9); zf_transport_write(8, 3);
        assert(zf_transport_read(4) == 0); zf_transport_write(12, 0);
        for(unsigned i = 0; i < 132; ++i) {
            zf_transport_write(8, 0);
            uint32_t value = zf_transport_read(16);
            for(unsigned b = 0; b < 4; ++b) expected[i * 4 + b] = (uint8_t)(value >> (b * 8));
        }
        unsigned count = model.frame_count;
        memcpy(frames, model.frames, count * sizeof(model.frames[0]));
        clear_frames(); memset(guarded, 0xee, sizeof(guarded));
        unsigned owns = zf_mock_spi_acquires;
        assert(!zf_bus_command(&bus, 2, 7, guarded + 1));
        assert(model.frame_count == count && !memcmp(frames, model.frames, count * sizeof(model.frames[0])));
        assert(!memcmp(expected, guarded + 1, 528) && guarded[0] == 0xee && guarded[529] == 0xee);
        assert(zf_mock_spi_acquires == owns);
        nand_bus_close(&bus);
        stream_setup(&bus, 0xc0462002);
        if(p == 3) zf_transport_reference(true);
        if(p == 4) zf_transport_accept(250000, 0xc0462002, true);
        ZfBusStream stream = {0}; memset(guarded, 0xee, sizeof(guarded));
        assert(zf_bus_stream_begin(&bus, &stream, 0, 1));
        assert(zf_bus_stream_next(&bus, &stream, guarded + 1) && !stream.active);
        assert(model.frame_count == 158 && guarded[0] == 0xee);
        for(unsigned i = 0; i < 512; ++i) assert(guarded[i + 1] == (uint8_t)i);
        for(unsigned i = 513; i < sizeof(guarded); ++i) assert(guarded[i] == 0xee);
        nand_bus_close(&bus);
    }
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    for(unsigned nand = 0; nand < 2; ++nand) {
        stream_setup(&bus, nand ? 0x1198010 : 0xc0462002);
        memset(guarded, 0xee, sizeof(guarded));
        inject_data_fault = true; data_fault_after = 5;
        assert(!zf_transport_read_page(nand, guarded + 1) && !zf_transport_ok());
        assert(model.frame_count == (nand ? 11U : 5U));
        for(unsigned i = 25; i < sizeof(guarded); ++i) assert(guarded[i] == 0xee);
        unsigned count = model.frame_count;
        assert(!zf_transport_read_page(nand, guarded + 1) && model.frame_count == count);
        nand_bus_close(&bus);
    }
    data_fault_after = 0;
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_bulk_local_reads(void) {
    NandBus bus = {0}; uint8_t data[530];
    const ZfTransportProfile profiles[] = {ZfTransportSafe, ZfTransportFastGpio, ZfTransportSpi1, ZfTransportSpi1, ZfTransportSpi1};
    for(unsigned p = 0; p < COUNT_OF(profiles); ++p) {
        assert(zf_transport_select(profiles[p])); zf_transport_clock(32000);
        for(unsigned nand = 0; nand < 2; ++nand) {
            uint32_t config = nand ? 0x1198010 : 0xc0462002;
            stream_setup(&bus, config);
            if(p == 3) zf_transport_reference(true);
            if(p == 4) zf_transport_accept(250000, config, true);
            memset(data, 0xee, sizeof(data));
            unsigned owns = zf_mock_spi_acquires;
            assert(nand_bus_read_page(&bus, 7, data + 1));
            assert(model.frame_count == (nand ? 270U : 152U));
            /* Qualification can release setup ownership; first I/O may acquire once. */
            assert(zf_mock_spi_acquires - owns <= 1);
            if(p != 2) assert(zf_mock_spi_acquires == owns);
            assert(data[0] == 0xee && data[529] == 0xee);
            for(unsigned i = 0; i < (nand ? 528U : 512U); ++i) assert(data[i + 1] == (uint8_t)i);
            if(!nand) for(unsigned i = 513; i < 529; ++i) assert(data[i] == 0xff);
            nand_bus_close(&bus);
        }
    }
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    for(unsigned nand = 0; nand < 2; ++nand) {
        stream_setup(&bus, nand ? 0x1198010 : 0xc0462002);
        memset(data, 0xee, sizeof(data)); inject_data_fault = true; data_fault_after = 5;
        assert(!nand_bus_read_page(&bus, 7, data + 1));
        assert(bus.status == NAND_BUS_ERROR_TIMEOUT && !bus.active && !zf_transport_ok());
        assert(data[0] == 0xee && data[529] == 0xee);
        for(unsigned i = 25; i < (nand ? 529U : 513U); ++i) assert(data[i] == 0xee);
        if(!nand) {
            uint32_t values[16]; unsigned count = write_values(12, values, COUNT_OF(values));
            for(unsigned i = 0; i < count; ++i) assert(values[i] != 0x07000000u);
        }
        zf_mock_stall_after = UINT_MAX;
    }
    stream_setup(&bus, 0x1198010); model.status = 0x7c;
    assert(!nand_bus_read_page(&bus, 7, data + 1) && !model.data_word);
    stream_setup(&bus, 0x1198010); model.status = 0x7c;
    assert(!zf_bus_command(&bus, 2, 7, data + 1) && model.data_word == 132);
    nand_bus_close(&bus); data_fault_after = 0;
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_bulk_program_pages(void) {
    NandBus bus = {0}; uint8_t data[530]; Frame expected[264];
    for(unsigned i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 73u + 19u);
    const ZfTransportProfile profiles[] = {ZfTransportSafe, ZfTransportFastGpio, ZfTransportSpi1, ZfTransportSpi1, ZfTransportSpi1};
    for(unsigned p = 0; p < COUNT_OF(profiles); ++p) {
        assert(zf_transport_select(profiles[p])); zf_transport_clock(32000);
        for(unsigned nand = 0; nand < 2; ++nand) {
            uint32_t config = nand ? 0x1198010 : 0xc0462002;
            stream_setup(&bus, config);
            if(p == 3) zf_transport_reference(true);
            if(p == 4) zf_transport_accept(250000, config, true);
            unsigned words = nand ? 132 : 128;
            for(unsigned i = 0; i < words; ++i) {
                uint32_t value = 0;
                for(unsigned b = 0; b < 4; ++b) value |= (uint32_t)data[1 + i * 4 + b] << (b * 8);
                zf_transport_write(nand ? 16 : 32, value);
                if(nand) zf_transport_write(8, 1);
            }
            unsigned count = model.frame_count;
            assert(count == words * (nand ? 2U : 1U));
            memcpy(expected, model.frames, count * sizeof(Frame)); clear_frames();
            unsigned owns = zf_mock_spi_acquires;
            assert(zf_transport_write_page(nand, data + 1));
            assert(model.frame_count == count && zf_mock_spi_acquires == owns);
            for(unsigned i = 0; i < count; ++i) {
                assert(model.frames[i].header == expected[i].header);
                assert(model.frames[i].clocks == expected[i].clocks);
                assert(model.frames[i].value == expected[i].value);
            }
            nand_bus_close(&bus);
        }
    }
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    for(unsigned nand = 0; nand < 2; ++nand) {
        stream_setup(&bus, nand ? 0x1198010 : 0xc0462002);
        inject_write_fault = true; data_fault_after = 5;
        assert(!nand_bus_write_page(&bus, 7, data + 1));
        assert(!bus.active && bus.status == NAND_BUS_ERROR_TIMEOUT);
        uint32_t values[140];
        assert(write_values(nand ? 16 : 32, values, COUNT_OF(values)) == 6);
        if(nand) {
            unsigned count = write_values(8, values, COUNT_OF(values));
            for(unsigned i = 0; i < count; ++i) assert(values[i] == 1); /* No unlock/program after a failed fill. */
        }
        unsigned count = model.frame_count;
        assert(!zf_transport_write_page(nand, data + 1) && model.frame_count == count);
        zf_mock_stall_after = UINT_MAX;
    }
    data_fault_after = 0;
    assert(zf_transport_select(ZfTransportSafe));
}
static void test_read_sessions(void) {
    assert(zf_transport_select(ZfTransportSpi1)); zf_transport_clock(32000);
    NandBus bus = {0}; ZfBusStream stream = {0}; uint8_t data[528]; uint32_t values[16];
    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 0) && !model.frame_count);
    assert(zf_bus_stream_end(&bus, &stream) && !model.frame_count);
    assert(!zf_bus_stream_next(&bus, &stream, data));
    assert(zf_bus_stream_begin(&bus, &stream, 0, 3));
    for(unsigned page = 0; page < 3; ++page) {
        assert(zf_bus_stream_next(&bus, &stream, data));
        for(unsigned i = 0; i < 512; ++i) assert(data[i] == (uint8_t)i);
    }
    assert(!stream.active && model.frame_count == 3 * 129 + 29);
    assert(write_values(12, values, 16) == 5);
    assert(values[0] == 0x071a0000 && values[1] == 0x101a0000 && values[2] == 0x123a0032 &&
           values[3] == 0x0c1a0000 && values[4] == 0x07000000);
    unsigned frames = model.frame_count;
    assert(zf_bus_stream_end(&bus, &stream) && model.frame_count == frames);

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0x18000, 2));
    assert(zf_bus_stream_next(&bus, &stream, data));
    assert(write_values(8, values, 16) == 3 && values[2] == 0x03000000);
    assert(zf_bus_stream_end(&bus, &stream) && !stream.active && bus.active);
    assert(write_values(44, values, 16) == 1 && values[0] == 0x06000000);
    assert(!zf_bus_command(&bus, 0x55, 7, data)); /* Ordinary reads work after cleanup. */

    stream_setup(&bus, 0xc0462002);
    assert(!zf_bus_stream_begin(&bus, &stream, 0x7fffff, 2) && !model.frame_count);
    assert(!zf_bus_stream_begin(&bus, &stream, 0x800000, 1) && !model.frame_count);
    assert(zf_bus_stream_begin(&bus, &stream, 0x7fffff, 1));
    assert(zf_bus_stream_next(&bus, &stream, data) && !stream.active);
    assert(write_values(8, values, 16) == 5 && values[2] == 0xfffffe00);

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 0x8001));
    assert(zf_bus_stream_next(&bus, &stream, data));
    assert(write_values(4, values, 16) == 3 && values[2] == 0x80000200);
    /* Place counters at the chunk boundary without millions of duplicate FIFO frames. */
    stream.next = 0x7fff; stream.remaining = 2; stream.chunk_remaining = 1; clear_frames();
    assert(zf_bus_stream_next(&bus, &stream, data) && !stream.chunk_open);
    assert(zf_bus_stream_next(&bus, &stream, data) && !stream.active);
    assert(write_values(12, values, 16) == 4 && values[0] == 0x0c1a0000 &&
           values[1] == 0x123a0032 && values[2] == 0x0c1a0000 && values[3] == 0x07000000);
    assert(write_values(8, values, 16) == 4 && values[1] == 0x01000000);

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 2)); model.mmc_interrupt = 0x8001;
    assert(!zf_bus_stream_next(&bus, &stream, data) && !stream.active && !bus.active);
    assert(write_values(12, values, 16) == 5 && values[3] == 0x0c1a0000 && values[4] == 0x07000000);
    assert(write_values(44, values, 16) == 1);

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 2)); assert(zf_bus_stream_next(&bus, &stream, data));
    clock_override = 0x06000000; uint32_t tick = model.tick;
    assert(!zf_bus_stream_end(&bus, &stream) && !bus.active && model.tick - tick >= 100 && model.tick - tick < 300);

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 1)); model.mmc_interrupt = 0x20;
    assert(!zf_bus_stream_next(&bus, &stream, data) && !stream.active && !bus.active); /* Failed final cleanup is not success. */

    stream_setup(&bus, 0xc0462002);
    assert(zf_bus_stream_begin(&bus, &stream, 0, 2)); inject_data_fault = true;
    assert(!zf_bus_stream_next(&bus, &stream, data) && !stream.active && !bus.active);

    stream_setup(&bus, 0x1198010); model.status = 0x7c;
    assert(zf_bus_stream_begin(&bus, &stream, 0, 2)); assert(zf_bus_stream_next(&bus, &stream, data));
    assert(bus.status == 0x7c && zf_bus_stream_end(&bus, &stream));
    nand_bus_close(&bus); assert(zf_transport_select(ZfTransportSafe));
}
static void test_session_speeds(void) {
    const uint32_t config = 0x1198010;
    NandBus bus = {0};
    uint8_t data[528] = {0};
    assert(!zf_transport_resume(ZfTransportSafe));
    assert(zf_transport_select(ZfTransportFastGpio) && !zf_transport_ready());
    zf_transport_accept(2000000, config, false);
    assert(zf_transport_select(ZfTransportSpi1) && !zf_transport_ready());
    zf_transport_accept(8000000, config, false);
    setup(config);
    assert(nand_bus_open(&bus, NULL) && !zf_transport_resume(ZfTransportFastGpio));
    nand_bus_close(&bus);
    assert(zf_transport_ready() && zf_transport_write_allowed(config | 8));
    assert(zf_transport_clock(1000) == 1000000);
    assert(zf_transport_resume(ZfTransportFastGpio) && zf_transport_rate() == 2000000);
    assert(zf_transport_resume(ZfTransportSpi1) && zf_transport_rate() == 8000000);
    assert(zf_transport_clock(32000) == 8000000);
    /* A new config, or a failed wire, revokes the active result for both clients. */
    setup(0xc0462002);
    assert(!nand_bus_open(&bus, NULL) && !bus.active && !zf_transport_ready());
    assert(zf_transport_resume(ZfTransportSpi1) && !zf_transport_ready());
    assert(zf_transport_resume(ZfTransportFastGpio) && zf_transport_ready());
    setup(0xc0462002);
    assert(!zf_bus_command(&bus, 0x21, 0, data));
    assert(!zf_bus_command(&bus, 0x01, 0, data) && !zf_transport_ready());
    assert(!zf_transport_write_allowed(config) && !bus.config);
    nand_bus_close(&bus);
    assert(zf_transport_resume(ZfTransportFastGpio) && !zf_transport_ready());
    assert(zf_transport_select(ZfTransportSpi1));
    zf_transport_accept(250000, config, true);
    assert(zf_transport_resume(ZfTransportFastGpio));
    assert(zf_transport_resume(ZfTransportSpi1) && zf_transport_ready());
    assert(zf_transport_rate() == 250000 && zf_transport_clock(32000) == 250000);
    setup(config);
    unsigned acquired = zf_mock_spi_acquires;
    assert(nand_bus_open(&bus, NULL) && zf_mock_spi_acquires == acquired);
    nand_bus_close(&bus);
    assert(zf_transport_select(ZfTransportSpi1) && !zf_transport_ready());
    assert(zf_transport_select(ZfTransportSafe));
}
int main(void) {
    shared_bus_tests();
    assert(zf_transport_select(ZfTransportSpi1));
    assert(zf_transport_clock(32000) == 32000000);
    assert(zf_transport_clock(UINT_MAX) == 32000000);
    assert(zf_transport_clock(1) == 250000);
    zf_mock_apb = 4;
    assert(zf_transport_clock(32000) == 16000000); /* APB divider is honored. */
    zf_mock_apb = 0; zf_transport_clock(32000);
    zf_mock_stale_rx = true;
    setup(0x1198010); NandBus bus = {0}; uint8_t data[528]; uint32_t config;
    assert(nand_bus_open(&bus, &config) && config == model.config);
    assert(!zf_transport_select(ZfTransportSafe));
    unsigned writes8 = zf_mock_spi_writes8, writes16 = zf_mock_spi_writes16;
    unsigned phases = zf_mock_phase_changes;
    unsigned reads8 = zf_mock_spi_reads8, reads16 = zf_mock_spi_reads16;
    zf_transport_write(16, 0x78563412);
    zf_transport_write(16, 0xf0debc9a);
    assert(zf_mock_spi_writes16 - writes16 == 4 && zf_mock_spi_writes8 - writes8 == 2);
    assert(zf_mock_phase_changes - phases == 1); /* Second write needs no phase change. */
    assert(zf_mock_spi_reads8 - reads8 == 2 && zf_mock_spi_reads16 - reads16 == 4); /* Packed prefix, byte tail. */
    reads8 = zf_mock_spi_reads8; reads16 = zf_mock_spi_reads16;
    writes8 = zf_mock_spi_writes8; writes16 = zf_mock_spi_writes16;
    assert(zf_transport_read(0) == config);
    assert(zf_mock_spi_writes16 - writes16 == 3 && zf_mock_spi_writes8 == writes8);
    assert(zf_mock_spi_reads16 - reads16 == 3 && zf_mock_spi_reads8 == reads8); /* 6 bytes, 3 packed reads. */
    zf_mock_deferred = true; zf_mock_rx_pause = 2;
    zf_transport_write(16, 0xabcdef01);
    assert(zf_transport_ok() && zf_transport_read(0) == config);
    zf_mock_deferred = false;
    clear_frames();
    assert(zf_bus_command(&bus, 3, 0, data) && !model.frame_count);
    unsigned accesses = zf_mock_spi_writes8 + zf_mock_spi_writes16;
    assert(nand_bus_read_page(&bus, 0x1234, data));
    assert(zf_mock_spi_writes8 + zf_mock_spi_writes16 - accesses == model.frame_count * 3);
    for(unsigned i = 0; i < 528; ++i) assert(data[i] == (uint8_t)i);
    assert(model.frame_count == 270 && model.delay_us == 0);
    assert(zf_mock_spi_acquires == 1); /* Ownership is not reacquired for every register. */
    zf_transport_accept(8000000, config, false);
    assert(zf_transport_ready() && zf_transport_clock(UINT_MAX) == 8000000);
    assert(!zf_transport_write_allowed(config ^ 1));
    assert(zf_transport_write_allowed(config | 8));
    clear_frames();
    assert(nand_bus_write_page(&bus, 1, data));
    uint32_t values[140];
    assert(write_values(16, values, 140) == 132);
    for(unsigned i = 0; i < 132; ++i) assert(values[i] == pattern_word(i));
    uint32_t before = model.tick;
    for(unsigned i = 0; i < 64; ++i) zf_transport_poll();
    assert(model.tick - before == 2); /* Bounded scheduling without a 1ms floor per poll. */
    nand_bus_close(&bus); released(&bus);
    assert(zf_mock_spi_acquires == zf_mock_spi_releases);
    assert(zf_transport_sda() == &gpio_ext_pc1 && zf_transport_scl() == &gpio_ext_pc0);
    zf_transport_accept(8000000, 0xc0462002, false);
    test_emmc(); /* Reuse the independent controller read/write/bounds vectors on SPI1. */
    assert(zf_mock_spi_acquires == zf_mock_spi_releases);

    assert(zf_transport_select(ZfTransportSpi1));
    zf_transport_accept(8000000, 0x1198010, false);
    setup(0x1198010); assert(nand_bus_open(&bus, NULL)); clear_frames();
    zf_mock_spi_tx = 0; zf_mock_stall_after = UINT_MAX; inject_data_fault = true;
    assert(!nand_bus_read_page(&bus, 0, data));
    assert(bus.status == NAND_BUS_ERROR_TIMEOUT && !bus.active && aborted == 1);
    assert(zf_transport_resume(ZfTransportSpi1) && !zf_transport_ready());
    assert(zf_transport_select(ZfTransportSpi1));
    zf_transport_accept(8000000, 0x1198010, false);
    assert(zf_mock_spi_acquires == zf_mock_spi_releases);
    zf_mock_stall_after = UINT_MAX;
    setup(0x1198010); assert(nand_bus_open(&bus, NULL)); clear_frames();
    zf_mock_hold_busy = true;
    assert(!nand_bus_read_page(&bus, 0, data));
    /* A status-register timeout reaches SFCX's invalid-status error path. */
    assert(bus.status != 0 && !bus.active && !zf_transport_ok());
    assert(zf_mock_spi_acquires == zf_mock_spi_releases);
    zf_mock_hold_busy = false;
    assert(zf_transport_select(ZfTransportFastGpio));
    assert(!zf_transport_ready());
    zf_transport_clock(4000);
    setup(0x1198010); assert(nand_bus_open(&bus, NULL)); clear_frames();
    assert(nand_bus_read_page(&bus, 0, data) && model.delay_us == 0);
    assert(!nand_bus_write_page(&bus, 0, data)); /* Local restore cannot bypass qualification. */
    assert(!bus.active);
    assert(zf_transport_select(ZfTransportSafe) && zf_transport_ready());
    assert(zf_transport_sda() == &gpio_ext_pa7 && zf_transport_scl() == &gpio_ext_pa6);
    test_session_speeds();
    test_bulk_pages();
    test_bulk_local_reads();
    test_bulk_program_pages();
    test_read_sessions();
    test_fifo_phases();
    test_write_fifo_phases();
    test_gpio_combined_edges();
    puts("Fast bus tests passed: packed/odd-byte SPI framing,phase reuse,32MHz/APB limits,shared ownership,qualification gate,DWT GPIO,polling,mid-data and busy timeout rejection");
}
