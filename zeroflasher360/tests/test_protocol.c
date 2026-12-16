/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t input[4096], output[4096];
    size_t length, offset, sent;
    unsigned calls, last_command;
    uint32_t last_argument;
    unsigned fail_command, fail_page;
    bool fail, use_hook, use_read_hook;
    unsigned hooked, read_hooked;
} Wire;
static bool receive(void* ctx, void* bytes, size_t count) {
    Wire* wire = ctx;
    if(count > wire->length - wire->offset) return false;
    memcpy(bytes, wire->input + wire->offset, count);
    wire->offset += count;
    return true;
}
static bool transmit(void* ctx, const void* bytes, size_t count) {
    Wire* wire = ctx;
    assert(wire->sent + count <= sizeof(wire->output));
    memcpy(wire->output + wire->sent, bytes, count);
    wire->sent += count;
    return true;
}
static uint32_t command(void* ctx, unsigned cmd, uint32_t arg, uint8_t data[528]) {
    Wire* w = ctx;
    ++w->calls; w->last_command = cmd; w->last_argument = arg;
    if(w->fail && cmd == w->fail_command && arg == w->fail_page) return 0x12345678;
    if(cmd == 0x100 || cmd == 0x101) return arg <= 4 ? 0 : 0x8000;
    if(cmd == 0x01) return 0x1198010;
    if(cmd == 0x27) return 250000;
    if(cmd == 0x26) {
        assert(data[0] == 0xab && data[1] == 0xcd);
        data[0] = 0x42; data[1] = 0x43; data[2] = 0x44;
        return 0x30002;
    }
    if(cmd == 0x50) return 1;
    if(cmd == 0x25) {
        assert(!memcmp(data, "\x00\x01\x02\x03", 4));
    } else if(cmd == 0x03 || cmd == 0x57) {
        for(unsigned i = 0; i < (cmd == 0x03 ? 528u : 512u); ++i) assert(data[i] == (uint8_t)i);
    } else {
        for(unsigned i = 0; i < 528; ++i) data[i] = (uint8_t)(i + arg);
    }
    return 0;
}
static void request(Wire* w, uint8_t cmd, uint32_t arg) {
    uint8_t packet[] = {cmd, arg, arg >> 8, arg >> 16, arg >> 24};
    memcpy(w->input + w->length, packet, 5); w->length += 5;
}
static void payload(Wire* w, unsigned size) {
    for(unsigned i = 0; i < size; ++i) w->input[w->length++] = (uint8_t)i;
}
static bool hooked_write(void* ctx, unsigned cmd, uint32_t arg, uint8_t data[528]) {
    Wire* w = ctx; ++w->hooked;
    uint32_t status = command(ctx, cmd, arg, data);
    uint8_t bytes[] = {status, status >> 8, status >> 16, status >> 24};
    return transmit(ctx, bytes, sizeof(bytes));
}
static bool hooked_read(void* ctx, unsigned cmd, uint32_t count) {
    Wire* w = ctx; ++w->read_hooked;
    assert(cmd == 4 || cmd == 0x56);
    for(uint32_t page = 0; page < count; ++page) {
        uint8_t frame[532] = {0};
        uint32_t status = command(ctx, cmd == 4 ? 2 : 0x55, page, frame + 4);
        for(unsigned i = 0; i < 4; ++i) frame[i] = status >> (8 * i);
        if(!transmit(ctx, frame, status ? 4 : cmd == 4 ? 532 : 516)) return false;
        if(status) break;
    }
    return true;
}
static bool step(Wire* w) {
    ZfProtocolIo io = {w, receive, transmit, command, w->use_hook ? hooked_write : NULL, w->use_read_hook ? hooked_read : NULL};
    return zf_protocol_step(&io);
}
static uint32_t word(const uint8_t* b) {
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
int main(void) {
    Wire w = {0};
    request(&w, 0, 0); request(&w, 1, 0);
    assert(step(&w) && step(&w));
    assert(w.offset == 10 && w.sent == 8 && word(w.output) == 5 && word(w.output + 4) == 0x1198010);
    w = (Wire){0}; request(&w, 0x02, 0x12345678);
    assert(step(&w) && w.last_argument == 0x12345678 && w.sent == 532 && word(w.output) == 0);
    for(unsigned i = 0; i < 528; ++i) assert(w.output[4 + i] == (uint8_t)(i + 0x78));
    w = (Wire){.fail=true, .fail_command=2, .fail_page=7}; request(&w, 2, 7);
    assert(step(&w) && w.sent == 4 && word(w.output) == 0x12345678);
    for(unsigned cmd = 3; cmd <= 0x57; cmd += 0x54) {
        w = (Wire){0}; request(&w, cmd, 1); payload(&w, cmd == 3 ? 528 : 512); request(&w, 0, 0);
        assert(step(&w) && step(&w) && w.sent == 8 && word(w.output) == 0 && word(w.output + 4) == 5);
    }
    w = (Wire){.fail = true, .fail_command = 5, .fail_page = 32};
    request(&w, 5, 32);
    assert(step(&w) && w.calls == 1 && w.sent == 4 && word(w.output) == 0x12345678);
    const uint8_t hooked[] = {3, 0x57, 5};
    for(unsigned i = 0; i < 3; ++i) {
        w = (Wire){.use_hook = true}; request(&w, hooked[i], 1);
        if(hooked[i] != 5) payload(&w, hooked[i] == 3 ? 528 : 512);
        request(&w, 0, 0);
        assert(step(&w) && w.hooked == 1 && w.calls == 1 && w.sent == 4);
        assert(step(&w) && w.sent == 8 && word(w.output + 4) == 5);
    }
    const uint8_t reads[] = {4, 0x56};
    for(unsigned i = 0; i < 2; ++i) {
        w = (Wire){0}; request(&w, reads[i], 3);
        assert(step(&w) && w.sent == 3 * (4 + (i ? 512 : 528)));
        w = (Wire){0}; request(&w, reads[i], 0xffffffff);
        assert(step(&w) && w.sent == 4 && word(w.output) == 0x8000);
    }
    for(unsigned i = 0; i < 2; ++i) {
        w = (Wire){.use_read_hook = true}; request(&w, reads[i], 2); request(&w, 0, 0);
        assert(step(&w) && w.read_hooked == 1 && w.sent == 2 * (i ? 516 : 532));
        size_t sent = w.sent; assert(step(&w) && w.sent == sent + 4 && word(w.output + sent) == 5);
        w = (Wire){.use_read_hook = true}; request(&w, reads[i], 0);
        assert(step(&w) && w.read_hooked == 1 && !w.sent);
        w = (Wire){.use_read_hook = true}; request(&w, reads[i], 0xffffffff);
        assert(step(&w) && !w.read_hooked && w.sent == 4 && word(w.output) == 0x8000);
    }
    w = (Wire){.use_read_hook=true, .fail=true, .fail_command=2, .fail_page=1}; request(&w, 4, 3);
    assert(step(&w) && w.read_hooked == 1 && w.sent == 532 + 4 && word(w.output + 532) == 0x12345678);
    w = (Wire){.fail=true, .fail_command=2, .fail_page=1}; request(&w, 4, 3);
    assert(step(&w) && w.sent == 532 + 4 && word(w.output + 532) == 0x12345678);
    const uint8_t writes[] = {6, 0x58};
    for(unsigned i = 0; i < 2; ++i) {
        w = (Wire){.use_hook = true, .use_read_hook = true}; request(&w, writes[i], 2); payload(&w, i ? 512 : 528); payload(&w, i ? 512 : 528);
        w.input[w.length++] = 0; request(&w, 0, 0);
        assert(step(&w) && w.sent == 4 && word(w.output) == 0 && !w.hooked && !w.read_hooked);
        assert(step(&w) && word(w.output + 4) == 5);
        w = (Wire){0}; request(&w, writes[i], 1); payload(&w, i ? 512 : 528);
        assert(!step(&w) && w.sent == 0); /* Missing trailer never forges success. */
        w = (Wire){0}; request(&w, writes[i], 2); payload(&w, i ? 512 : 528);
        assert(!step(&w) && w.sent == 0); /* Missing final page. */
    }
    w = (Wire){.fail=true, .fail_command=3}; request(&w, 6, 2); payload(&w, 528); payload(&w, 528);
    assert(!step(&w) && w.sent == 4 && word(w.output) == 0x12345678 && w.offset == 533);
    for(unsigned cmd = 0x52; cmd <= 0x54; ++cmd) {
        w = (Wire){.fail=true, .fail_command=cmd}; request(&w, cmd, 0);
        assert(step(&w) && w.sent == (cmd == 0x54 ? 512 : 16));
        for(size_t i = 0; i < w.sent; ++i) assert(w.output[i] == 0);
    }
    w = (Wire){0}; request(&w, 0x26, 0x30000 | 0x200 | 0x10);
    w.input[w.length++] = 0xab; w.input[w.length++] = 0xcd;
    assert(step(&w) && w.sent == 7 && word(w.output) == 0x30002 && w.output[4] == 0x42);
    const uint32_t bad_i2c[] = {0x410000, 0x4100, 0x80};
    for(unsigned i = 0; i < 3; ++i) {
        w = (Wire){0}; request(&w, 0x26, bad_i2c[i]); assert(!step(&w) && !w.calls && !w.sent);
    }
    for(size_t length = 0; length < 5; ++length) {
        w = (Wire){0}; request(&w, 0, 0); w.length = length;
        assert(!step(&w) && !w.sent && !w.calls);
    }
    w = (Wire){0}; request(&w, 0xff, 0); assert(!step(&w) && !w.sent);
    /* SMC commands and register writes do not send status words. The next
     * GET_VERSION must begin at the very next byte in both directions. */
    const uint8_t silent[] = {0x20, 0x21, 0x22, 0x23, 0x25};
    for(size_t i = 0; i < sizeof(silent); ++i) {
        w = (Wire){0}; request(&w, silent[i], 1);
        if(silent[i] == 0x25) payload(&w, 4);
        request(&w, 0, 0);
        assert(step(&w) && !w.sent && w.last_command == silent[i] && w.last_argument == 1);
        assert(step(&w) && w.offset == w.length && w.sent == 4 && word(w.output) == 5);
    }
    w = (Wire){0}; request(&w, 0x24, 7);
    assert(step(&w) && w.sent == 4 && word(w.output) == 0x0a090807);
    w = (Wire){0}; request(&w, 0x27, 250);
    assert(step(&w) && w.last_argument == 250 && w.sent == 4 && word(w.output) == 250000);
    w = (Wire){0}; request(&w, 0x51, 0);
    assert(step(&w) && w.last_command == 0x51 && w.sent == 4 && word(w.output) == 0);
    for(unsigned cmd = 0x52; cmd <= 0x55; ++cmd) {
        w = (Wire){0}; request(&w, cmd, 0);
        size_t header = cmd == 0x55 ? 4 : 0;
        assert(step(&w) && w.last_command == cmd && w.sent == header + (cmd < 0x54 ? 16 : 512));
        if(header) assert(word(w.output) == 0);
        for(size_t i = header; i < w.sent; ++i) assert(w.output[i] == (uint8_t)(i - header));
    }
    /* The Flipper exits the programmer instead of booting a Pico ROM. */
    w = (Wire){0}; request(&w, 0xfe, 0);
    assert(!step(&w) && w.calls == 1 && w.last_command == 0xfe && !w.sent);
    w = (Wire){0}; request(&w, 0x50, 0); assert(step(&w) && w.sent == 1 && w.output[0] == 1);
    puts("ZeroFlasher360 protocol tests passed: independent v5 wire vectors, streams, truncation, errors and bounds");
}
