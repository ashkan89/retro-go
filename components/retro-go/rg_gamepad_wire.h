#pragma once
#include "rg_gamepad.h"
#include <string.h>

#define RG_BT_MSG_ID 0x52475044u
#define RG_BT_WIRE_VERSION 1
// A handoff acknowledgement is also an enabled heartbeat for older hosts.
#define RG_BT_HANDOFF_ACK 2
enum { W_HELLO = 1, W_STATE, W_LEAVE, W_DISCOVERY, W_ERROR, W_COMMAND };

typedef struct __attribute__((packed)) {
    uint32_t buttons;
    int16_t axis[4];
    uint16_t trigger[2];
    uint8_t battery, type, protocol, capabilities;
    char name[RG_BT_NAME_SIZE];
} rg_wire_state_t;

typedef struct __attribute__((packed)) {
    uint8_t version, kind, length, crc;
    uint32_t seq, id;
    union {
        rg_wire_state_t state;
        struct { uint8_t op, value, strong, weak; uint16_t duration; } command;
        struct { uint8_t limit, pairing, enabled, revision; uint32_t echo; } hello;
    } data;
} rg_wire_t;

static inline size_t rg_wire_size(uint8_t kind)
{
    switch (kind) {
    case W_STATE: case W_DISCOVERY: return sizeof(rg_wire_state_t);
    case W_HELLO: return sizeof(((rg_wire_t *)0)->data.hello);
    case W_COMMAND: return sizeof(((rg_wire_t *)0)->data.command);
    case W_LEAVE: case W_ERROR: return 0;
    default: return SIZE_MAX;
    }
}

static inline uint8_t rg_wire_crc(const rg_wire_t *packet)
{
    const uint8_t *bytes = (const uint8_t *)packet;
    uint8_t crc = 0;
    for (size_t i = 0; i < offsetof(rg_wire_t, data) + packet->length; i++) {
        if (i == offsetof(rg_wire_t, crc))
            continue;
        crc ^= bytes[i];
        for (int b = 0; b < 8; b++)
            crc = (crc << 1) ^ (crc & 128 ? 0x07 : 0);
    }
    return crc;
}

static inline size_t rg_wire_encode(rg_wire_t *packet)
{
    packet->version = RG_BT_WIRE_VERSION;
    packet->length = rg_wire_size(packet->kind);
    packet->crc = rg_wire_crc(packet);
    return offsetof(rg_wire_t, data) + packet->length;
}

static inline bool rg_wire_decode(rg_wire_t *packet, const void *bytes, size_t length)
{
    if (length < offsetof(rg_wire_t, data) || length > sizeof(*packet))
        return false;
    memcpy(packet, bytes, length);
    return packet->version == RG_BT_WIRE_VERSION &&
           packet->length == length - offsetof(rg_wire_t, data) &&
           packet->length == rg_wire_size(packet->kind) &&
           packet->crc == rg_wire_crc(packet);
}
