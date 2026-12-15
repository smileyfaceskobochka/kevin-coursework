/* P4 <-> S3 UART link framing and messages (see docs/PROTOCOL.md).
 *
 * Pure C so both firmware projects and the host test build the same codec.
 * Wire frame: COBS(version(1) | type(1) | seq(2 LE) | payload(N) | crc16(2 LE))
 * followed by one 0x00 delimiter. CRC-16 is CCITT-FALSE (poly 0x1021,
 * init 0xFFFF) over version..payload. Multi-byte values are little-endian.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S3_PROTO_VERSION      1
#define S3_PROTO_MAX_PAYLOAD  24
#define S3_PROTO_FRAME_MAX    40

/* Message types. */
#define S3_PROTO_MSG_HEARTBEAT   0x01
#define S3_PROTO_MSG_STOP        0x02
#define S3_PROTO_MSG_SET_HEAD    0x10
#define S3_PROTO_MSG_SET_WHEEL   0x11
#define S3_PROTO_MSG_HEAD_STATE  0x20
#define S3_PROTO_MSG_WHEEL_STATE 0x21

/* HEAD_STATE flags. */
#define S3_HEAD_FLAG_BUSY  0x01
#define S3_HEAD_FLAG_FAULT 0x02

/* WHEEL_STATE flags. */
#define S3_WHEEL_FLAG_STALL     0x01
#define S3_WHEEL_FLAG_FAULT     0x02
#define S3_WHEEL_FLAG_ENC_VALID 0x04

/* Payload sizes (bytes). */
#define S3_PROTO_HEARTBEAT_LEN   4
#define S3_PROTO_STOP_LEN        0
#define S3_PROTO_SET_HEAD_LEN    8
#define S3_PROTO_SET_WHEEL_LEN   8
#define S3_PROTO_HEAD_STATE_LEN  9
#define S3_PROTO_WHEEL_STATE_LEN 17

typedef struct {
    uint8_t version;
    uint8_t type;
    uint16_t seq;
    uint8_t payload_len;
    uint8_t payload[S3_PROTO_MAX_PAYLOAD];
} s3_frame_t;

/* Encode one frame (COBS + trailing 0x00). Returns bytes written or 0 on error. */
size_t s3_proto_encode(uint8_t type, uint16_t seq, const uint8_t *payload,
                       uint8_t payload_len, uint8_t *out, size_t out_max);

/* Decode one COBS frame with the delimiter already stripped. out->payload
 * receives the message payload. Returns 0 on success, -1 on error. */
int s3_proto_decode(const uint8_t *in, size_t len, s3_frame_t *out);

void s3_proto_put_f32(uint8_t *p, float v);
float s3_proto_get_f32(const uint8_t *p);

#ifdef __cplusplus
}
#endif
