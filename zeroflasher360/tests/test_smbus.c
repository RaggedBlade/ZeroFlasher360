/* SPDX-License-Identifier: GPL-2.0-only */
#include <furi_hal.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

const GpioPin gpio_ext_pa7 = {0}, gpio_ext_pa6 = {1};
const GpioPin gpio_ext_pc1 = {0}, gpio_ext_pc0 = {1};
static bool alternate;
const GpioPin* zf_transport_sda(void) { return alternate ? &gpio_ext_pc1 : &gpio_ext_pa7; }
const GpioPin* zf_transport_scl(void) { return alternate ? &gpio_ext_pc0 : &gpio_ext_pa6; }
static struct {
    bool sda, scl, active, reading, address, nack, stretch;
    unsigned bit, starts, stops, released, writes;
    uint8_t byte, transcript[32], response[3];
    unsigned length, received, acks, nacks;
    uint32_t us;
    const GpioPin* data_pin;
} model;
int32_t zf_smbus_transfer(uint32_t, uint8_t[528]);
uint32_t furi_get_tick(void) { return model.us / 1000; }
uint32_t furi_ms_to_ticks(uint32_t ms) { return ms; }
void furi_delay_us(uint32_t us) { model.us += us; }
void furi_hal_gpio_init(const GpioPin* pin, GpioMode mode, int pull, int speed) {
    (void)pin; (void)speed; assert(pull == GpioPullNo);
    assert(mode == GpioModeAnalog || mode == GpioModeOutputOpenDrain);
    if(mode == GpioModeAnalog) ++model.released;
    if(pin->id == 0 && mode == GpioModeOutputOpenDrain) model.data_pin = pin;
}
void furi_hal_gpio_write(const GpioPin* pin, bool high) {
    ++model.writes;
    if(pin->id == 0) {
        if(model.scl && model.sda && !high) {
            ++model.starts; model.active = true; model.address = true;
            model.bit = model.byte = 0; model.reading = false;
        } else if(model.scl && !model.sda && high && model.active) {
            ++model.stops; model.active = false;
        }
        model.sda = high;
    } else {
        if(!model.scl && high && model.active && !model.stretch) {
            ++model.bit;
            if(model.bit <= 8 && !model.reading) model.byte = (model.byte << 1) | model.sda;
            if(model.bit == 9) {
                if(model.reading) {
                    if(model.sda) ++model.nacks; else ++model.acks;
                    ++model.received;
                } else {
                    assert(model.length < sizeof(model.transcript));
                    model.transcript[model.length++] = model.byte;
                    if(model.address) { model.address = false; model.reading = model.byte & 1; }
                }
                model.byte = 0;
            }
        }
        if(model.scl && !high && model.bit == 9) model.bit = 0;
        model.scl = high;
    }
}
bool furi_hal_gpio_read(const GpioPin* pin) {
    if(pin->id == 1) return model.scl && !model.stretch;
    if(model.active && model.bit == 9) return model.nack;
    if(model.active && model.reading && model.bit >= 1 && model.bit <= 8) {
        assert(model.received < 3);
        return (model.response[model.received] >> (8 - model.bit)) & 1;
    }
    return model.sda;
}
static void setup(void) {
    memset(&model, 0, sizeof(model)); model.sda = model.scl = true;
    model.response[0] = 0x12; model.response[1] = 0x80; model.response[2] = 0xa5;
}
int main(void) {
    uint8_t data[528] = {0xab, 0xcd};
    setup();
    assert(zf_smbus_transfer(0x30000 | 0x200 | 0x10, data) == 0x30002);
    const uint8_t expected[] = {0x20, 0xab, 0xcd, 0x21};
    assert(model.length == 4 && !memcmp(model.transcript, expected, 4));
    assert(model.starts == 2 && model.stops == 1 && model.released == 2);
    assert(model.received == 3 && model.acks == 2 && model.nacks == 1);
    assert(!memcmp(data, model.response, 3));
    setup(); model.nack = true; data[0] = 0x77;
    assert(zf_smbus_transfer(0x100 | 0x10, data) == -1 && model.stops == 1 && model.released == 2);
    setup(); model.stretch = true;
    assert(zf_smbus_transfer(0x10000 | 0x10, data) == -1 && model.us >= 100000 && model.released == 2);
    setup(); assert(zf_smbus_transfer(0, data) == 0 && !model.writes);
    assert(zf_smbus_transfer(0x410000, data) == -1 && !model.writes);
    assert(zf_smbus_transfer(0x4100, data) == -1 && !model.writes);
    assert(zf_smbus_transfer(0x80, data) == -1 && !model.writes);
    setup(); alternate = true; data[0] = 0xab; data[1] = 0xcd;
    assert(zf_smbus_transfer(0x30000 | 0x200 | 0x10, data) == 0x30002);
    assert(model.data_pin == &gpio_ext_pc1 && model.released == 2);
    puts("ZeroFlasher360 SMBus tests passed: MSB-first addressing, repeated START, ACK/NACK, clock-stretch timeout and released pins");
}
