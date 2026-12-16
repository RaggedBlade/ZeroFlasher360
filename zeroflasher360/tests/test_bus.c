/* SPDX-License-Identifier: GPL-2.0-only */
/* Reuse the independent edge-decoding console model, exercise the ZeroFlasher360 adapter itself. */
#define main shared_bus_tests
#include "../../tests/test_nand_bus.c"
#undef main
#include "../zf_host.h"

int main(void) {
    shared_bus_tests();
    uint8_t data[528]; NandBus bus = {0}; uint32_t values[140];
    setup(0x1198010);
    assert(!zf_bus_command(&bus, 0x21, 0, data) && bus.active && bus.config == 0);
    assert(zf_bus_command(&bus, 1, 0, data) == 0x1198010 && model.config_reads == 3);
    clear_frames(); model.status = 0x7c;
    assert(!zf_bus_command(&bus, 2, 0, data) && bus.active && bus.status == 0x7c);
    for(unsigned i = 0; i < 528; ++i) assert(data[i] == (uint8_t)i);
    model.status = 0x80; clear_frames();
    assert(zf_bus_command(&bus, 2, 0, data)); released(&bus);
    setup(0x1198010); assert(!zf_bus_command(&bus, 0x21, 0, data));
    assert(zf_bus_command(&bus, 1, 0, data) == 0x1198010);
    clear_frames(); uint32_t command = 4; memcpy(data, &command, 4);
    assert(zf_bus_command(&bus, 0x25, 8, data) && !model.frame_count);
    assert(zf_bus_command(&bus, 0x25, 0x48, data) && !model.frame_count);
    command = 3; memcpy(data, &command, 4);
    assert(!zf_bus_command(&bus, 0x25, 8, data) && model.frame_count == 1);
    command = 0xffffffff; memcpy(data, &command, 4); clear_frames();
    assert(zf_bus_command(&bus, 0x25, 0, data) && !model.frame_count);
    clear_frames(); model.status = 0;
    assert(zf_bus_clock(100) == 100000);
    assert(!zf_bus_command(&bus, 2, 0, data) && model.delay_us == 121420);
    assert(zf_bus_clock(0xffffffff) == 250000);
    assert(!zf_bus_command(&bus, 0x22, 0, data)); released(&bus);
    unsigned resets = model.reset_asserts;
    assert(!zf_bus_command(&bus, 0x22, 0, data) && model.reset_asserts == resets + 1);
    assert(!zf_bus_command(&bus, 0x23, 1, data) && model.levels[Dbg]);
    assert(!zf_bus_command(&bus, 0x23, 0, data) && !model.levels[Dbg]);
    setup(0xc0462002); assert(!zf_bus_command(&bus, 0x21, 0, data));
    assert(zf_bus_command(&bus, 1, 0, data) == 0xc0462002);
    assert(!zf_bus_command(&bus, 0x51, 0, data)); clear_frames();
    assert(!zf_bus_command(&bus, 0x55, 0x18000, data));
    assert(write_values(8, values, 140) == 4 && values[2] == 0x3000000);
    const uint32_t forbidden[] = {0x183a0000, 0x583a0000, 0x063a0000, 0x263a0000};
    for(unsigned i = 0; i < COUNT_OF(forbidden); ++i) {
        memcpy(data, &forbidden[i], 4); clear_frames();
        assert(zf_bus_command(&bus, 0x25, 12, data) && !model.frame_count);
    }
    model.config = UINT32_MAX;
    assert(!zf_bus_command(&bus, 1, 0, data) && bus.status == UINT32_MAX);
    model.config = 0;
    assert(zf_bus_command(&bus, 1, 0, data) == 0 && bus.config == 0 && !bus.emmc);
    nand_bus_close(&bus);
    puts("ZeroFlasher360 bus adapter tests passed: raw ECC/bad-block reads, fatal errors, independent SMC control, eMMC beyond 48MiB, clocks and raw-register guards");
}
