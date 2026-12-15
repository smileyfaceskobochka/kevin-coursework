#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "s3_proto.h"

static void test_f32_roundtrip(void)
{
    uint8_t b[4];
    const float vals[] = { 0.0f, 12.5f, -35.25f, 0.001f };
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        s3_proto_put_f32(b, vals[i]);
        float got = s3_proto_get_f32(b);
        assert(got == vals[i]);
    }
    s3_proto_put_f32(b, 1.0f);
    assert(b[0] == 0x00 && b[1] == 0x00 && b[2] == 0x80 && b[3] == 0x3f);
}

static void test_roundtrip_set_head(void)
{
    uint8_t payload[S3_PROTO_SET_HEAD_LEN];
    s3_proto_put_f32(payload + 0, -12.25f);
    s3_proto_put_f32(payload + 4, 7.5f);

    uint8_t wire[S3_PROTO_FRAME_MAX];
    size_t n = s3_proto_encode(S3_PROTO_MSG_SET_HEAD, 0x1234, payload,
                               sizeof(payload), wire, sizeof(wire));
    assert(n > 0 && n <= sizeof(wire));
    assert(wire[n - 1] == 0x00);
    for (size_t i = 0; i + 1 < n; i++) {
        assert(wire[i] != 0x00); /* COBS removes embedded delimiters */
    }

    s3_frame_t f;
    memset(&f, 0, sizeof(f));
    assert(s3_proto_decode(wire, n - 1, &f) == 0);
    assert(f.version == S3_PROTO_VERSION);
    assert(f.type == S3_PROTO_MSG_SET_HEAD);
    assert(f.seq == 0x1234);
    assert(f.payload_len == S3_PROTO_SET_HEAD_LEN);
    assert(s3_proto_get_f32(f.payload + 0) == -12.25f);
    assert(s3_proto_get_f32(f.payload + 4) == 7.5f);
}

static void test_corrupt_crc_rejected(void)
{
    uint8_t payload[4] = { 1, 2, 3, 4 };
    uint8_t wire[S3_PROTO_FRAME_MAX];
    size_t n = s3_proto_encode(S3_PROTO_MSG_HEARTBEAT, 7, payload,
                               sizeof(payload), wire, sizeof(wire));
    assert(n > 0);

    /* Decode must fail after corrupting the COBS payload. */
    wire[0] ^= 0x01;
    s3_frame_t f;
    assert(s3_proto_decode(wire, n - 1, &f) != 0);
}

static void test_bad_inputs(void)
{
    uint8_t wire[S3_PROTO_FRAME_MAX];
    /* Payload too large for the protocol. */
    uint8_t big[S3_PROTO_MAX_PAYLOAD + 1] = { 0 };
    assert(s3_proto_encode(S3_PROTO_MSG_HEARTBEAT, 1, big, sizeof(big),
                           wire, sizeof(wire)) == 0);
    /* Truncated frame. */
    s3_frame_t f;
    assert(s3_proto_decode(wire, 0, &f) != 0);
    uint8_t tiny[3] = { 1, 2, 3 };
    assert(s3_proto_decode(tiny, sizeof(tiny), &f) != 0);
}

int main(void)
{
    test_f32_roundtrip();
    test_roundtrip_set_head();
    test_corrupt_crc_rejected();
    test_bad_inputs();
    printf("s3_proto tests passed\n");
    return 0;
}
