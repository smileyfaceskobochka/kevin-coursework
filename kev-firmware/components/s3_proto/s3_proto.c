#include "s3_proto.h"

#include <string.h>

static uint16_t crc16_ccitt_false(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                                 : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/* Standard COBS encode. Caller guarantees dst has room for len + len/254 + 2. */
static size_t cobs_encode(const uint8_t *src, size_t len, uint8_t *dst)
{
    size_t read = 0;
    size_t write = 1;
    size_t code_pos = 0;
    uint8_t code = 1;

    while (read < len) {
        if (src[read] == 0) {
            dst[code_pos] = code;
            code = 1;
            code_pos = write++;
            read++;
        } else {
            dst[write++] = src[read++];
            code++;
            if (code == 0xFF) {
                dst[code_pos] = code;
                code = 1;
                code_pos = write++;
            }
        }
    }
    dst[code_pos] = code;
    return write;
}

/* Returns 0 on success, -1 on malformed input. */
static int cobs_decode(const uint8_t *src, size_t len, uint8_t *dst,
                       size_t dst_max, size_t *out_len)
{
    size_t read = 0;
    size_t write = 0;

    while (read < len) {
        const uint8_t code = src[read++];
        if (code == 0) {
            return -1;
        }
        for (uint8_t i = 1; i < code; i++) {
            if (read >= len || write >= dst_max) {
                return -1;
            }
            dst[write++] = src[read++];
        }
        if (code < 0xFF && read < len) {
            if (write >= dst_max) {
                return -1;
            }
            dst[write++] = 0;
        }
    }
    *out_len = write;
    return 0;
}

void s3_proto_put_f32(uint8_t *p, float v)
{
    uint32_t u;
    memcpy(&u, &v, sizeof(u));
    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8) & 0xFFu);
    p[2] = (uint8_t)((u >> 16) & 0xFFu);
    p[3] = (uint8_t)((u >> 24) & 0xFFu);
}

float s3_proto_get_f32(const uint8_t *p)
{
    const uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float v;
    memcpy(&v, &u, sizeof(v));
    return v;
}

size_t s3_proto_encode(uint8_t type, uint16_t seq, const uint8_t *payload,
                       uint8_t payload_len, uint8_t *out, size_t out_max)
{
    if (out == NULL || payload_len > S3_PROTO_MAX_PAYLOAD ||
        (payload_len > 0 && payload == NULL)) {
        return 0;
    }

    uint8_t raw[S3_PROTO_MAX_PAYLOAD + 6];
    const size_t raw_len = (size_t)payload_len + 6;
    raw[0] = S3_PROTO_VERSION;
    raw[1] = type;
    raw[2] = (uint8_t)(seq & 0xFFu);
    raw[3] = (uint8_t)(seq >> 8);
    if (payload_len > 0) {
        memcpy(raw + 4, payload, payload_len);
    }
    const uint16_t crc = crc16_ccitt_false(raw, 4 + payload_len);
    raw[4 + payload_len] = (uint8_t)(crc & 0xFFu);
    raw[5 + payload_len] = (uint8_t)(crc >> 8);

    /* Worst case COBS length plus delimiter; for these small frames raw_len+2
     * is always sufficient (max raw len is 30 < 254). */
    if (out_max < raw_len + 2) {
        return 0;
    }
    const size_t enc_len = cobs_encode(raw, raw_len, out);
    out[enc_len] = 0x00;
    return enc_len + 1;
}

int s3_proto_decode(const uint8_t *in, size_t len, s3_frame_t *out)
{
    if (in == NULL || out == NULL || len == 0) {
        return -1;
    }

    uint8_t raw[S3_PROTO_MAX_PAYLOAD + 6];
    size_t raw_len = 0;
    if (cobs_decode(in, len, raw, sizeof(raw), &raw_len) != 0 ||
        raw_len < 6) {
        return -1;
    }
    if (raw[0] != S3_PROTO_VERSION) {
        return -1;
    }
    const size_t payload_len = raw_len - 6;
    if (payload_len > S3_PROTO_MAX_PAYLOAD) {
        return -1;
    }
    const uint16_t got = (uint16_t)raw[raw_len - 2] |
                         ((uint16_t)raw[raw_len - 1] << 8);
    const uint16_t want = crc16_ccitt_false(raw, raw_len - 2);
    if (got != want) {
        return -1;
    }

    memset(out, 0, sizeof(*out));
    out->version = raw[0];
    out->type = raw[1];
    out->seq = (uint16_t)raw[2] | ((uint16_t)raw[3] << 8);
    out->payload_len = (uint8_t)payload_len;
    if (payload_len > 0) {
        memcpy(out->payload, raw + 4, payload_len);
    }
    return 0;
}
