#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "net/K93MQTTClient.h"

#include <stdlib.h>
#include <string.h>

/* ---------------- MQTT 3.1.1 Section 4.7 Topic Wildcard Matcher ---------------- */

bool k93_mqtt_topic_matches(const char *filter, const char *topic) {
    if (!filter || !topic || filter[0] == '\0' || topic[0] == '\0') {
        return false;
    }
    /* Published topic names MUST NOT contain wildcard characters */
    if (strchr(topic, '+') != NULL || strchr(topic, '#') != NULL) {
        return false;
    }
    /* MQTT 3.1.1 Section 4.7.2: '$' topics never match leading '#' or '+' */
    if (topic[0] == '$' && (filter[0] == '#' || filter[0] == '+')) {
        return false;
    }

    const char *f = filter;
    const char *t = topic;

    for (;;) {
        if (*f == '#') {
            /* '#' MUST be last character and occupy an entire level */
            if (f[1] != '\0') return false;
            return true;
        }

        if (*f == '+') {
            /* '+' MUST occupy an entire level */
            if (f[1] != '\0' && f[1] != '/') return false;
            while (*t != '\0' && *t != '/') t++;
            f++;
        } else {
            while (*f != '\0' && *f != '/') {
                if (*f == '+' || *f == '#') return false;
                if (*t != *f) return false;
                f++;
                t++;
            }
            if (*t != '\0' && *t != '/') return false;
        }

        /* End of level alignment */
        if (*f == '\0' && *t == '\0') return true;
        if (*f == '/' && f[1] == '#' && f[2] == '\0' && *t == '\0') {
            /* "sport/tennis/#" matches parent "sport/tennis" per MQTT 3.1.1 §4.7.1.2 */
            return true;
        }
        if (*f == '/' && *t == '/') {
            f++;
            t++;
            /* Trailing slash on topic e.g. "a/" vs "a/+" or "a/#" continues cleanly */
            if (*f == '#') {
                return (f[1] == '\0');
            }
            continue;
        }
        return false;
    }
}

/* ---------------- Variable Remaining Length Codec ---------------- */

int k93_mqtt_encode_rem_len(uint32_t value, uint8_t out[4]) {
    if (!out || value > 268435455u) return K93_MQTT_ERR_INVALID_ARG;
    int count = 0;
    do {
        uint8_t byte = (uint8_t)(value & 0x7Fu);
        value >>= 7;
        if (value > 0u) byte |= 0x80u;
        out[count++] = byte;
    } while (value > 0u && count < 4);
    return count;
}

int k93_mqtt_decode_rem_len(const uint8_t *buf, size_t len, uint32_t *out_value, size_t *out_consumed) {
    if (!buf || !out_value || !out_consumed || len == 0u) return K93_MQTT_ERR_INVALID_ARG;
    uint32_t mult = 1u;
    uint32_t val = 0u;
    size_t i = 0u;

    for (;;) {
        if (i >= len) return K93_MQTT_ERR_PROTOCOL;
        if (i >= 4u) return K93_MQTT_ERR_PROTOCOL;
        uint8_t byte = buf[i++];
        val += (uint32_t)(byte & 0x7Fu) * mult;
        if ((byte & 0x80u) == 0u) {
            *out_value = val;
            *out_consumed = i;
            return K93_MQTT_OK;
        }
        if (i >= 4u) return K93_MQTT_ERR_PROTOCOL;
        mult *= 128u;
    }
}

static void k93_mqtt_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static uint16_t k93_mqtt_get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static size_t k93_mqtt_put_str(uint8_t *p, const uint8_t *data, size_t len) {
    k93_mqtt_put_u16(p, (uint16_t)len);
    if (len > 0u) memcpy(p + 2u, data, len);
    return 2u + len;
}

/* ---------------- Pure Packet Encoders & Decoders ---------------- */

int k93_mqtt_encode_connect(const K93MQTTConnectOptions *opts, uint8_t *out, size_t out_cap) {
    if (!opts || !out) return K93_MQTT_ERR_INVALID_ARG;
    const char *cid = opts->client_id ? opts->client_id : "";
    size_t cid_len = strlen(cid);
    if (cid_len > 65535u) return K93_MQTT_ERR_INVALID_ARG;

    bool has_will = (opts->will_topic && opts->will_topic[0] != '\0');
    bool has_user = (opts->username != NULL);
    bool has_pass = (opts->password != NULL);
    if (has_pass && !has_user) return K93_MQTT_ERR_INVALID_ARG;
    if (has_will && opts->will_qos > 1u) return K93_MQTT_ERR_INVALID_ARG;

    size_t wt_len = has_will ? strlen(opts->will_topic) : 0u;
    size_t wp_len = has_will ? opts->will_payload_len : 0u;
    if (has_will && wp_len > 0u && !opts->will_payload) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    if (has_will && (strchr(opts->will_topic, '+') != NULL || strchr(opts->will_topic, '#') != NULL)) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    size_t u_len = has_user ? strlen(opts->username) : 0u;
    size_t pw_len = has_pass ? strlen(opts->password) : 0u;
    if (wt_len > 65535u || wp_len > 65535u || u_len > 65535u || pw_len > 65535u) {
        return K93_MQTT_ERR_INVALID_ARG;
    }

    /* Variable header = 10 bytes: 0x00 0x04 'M''Q''T''T' 0x04 flags keepalive(2) */
    uint32_t rem_len = 10u + (uint32_t)(2u + cid_len);
    if (has_will) rem_len += (uint32_t)(2u + wt_len + 2u + wp_len);
    if (has_user) rem_len += (uint32_t)(2u + u_len);
    if (has_pass) rem_len += (uint32_t)(2u + pw_len);

    uint8_t rbuf[4];
    int rlen = k93_mqtt_encode_rem_len(rem_len, rbuf);
    if (rlen < 0) return rlen;

    size_t total = 1u + (size_t)rlen + (size_t)rem_len;
    if (total > out_cap) return K93_MQTT_ERR_BUFFER_SMALL;

    uint8_t flags = 0u;
    if (opts->clean_session) flags |= 0x02u;
    if (has_will) {
        flags |= 0x04u;
        flags |= (uint8_t)((opts->will_qos & 0x03u) << 3);
        if (opts->will_retain) flags |= 0x20u;
    }
    if (has_user) flags |= 0x80u;
    if (has_pass) flags |= 0x40u;

    size_t pos = 0u;
    out[pos++] = (uint8_t)(K93_MQTT_PKT_CONNECT << 4);
    memcpy(out + pos, rbuf, (size_t)rlen);
    pos += (size_t)rlen;

    out[pos++] = 0x00u;
    out[pos++] = 0x04u;
    out[pos++] = 'M';
    out[pos++] = 'Q';
    out[pos++] = 'T';
    out[pos++] = 'T';
    out[pos++] = 0x04u; /* MQTT 3.1.1 */
    out[pos++] = flags;
    k93_mqtt_put_u16(out + pos, opts->keepalive_sec);
    pos += 2u;

    pos += k93_mqtt_put_str(out + pos, (const uint8_t *)cid, cid_len);
    if (has_will) {
        pos += k93_mqtt_put_str(out + pos, (const uint8_t *)opts->will_topic, wt_len);
        pos += k93_mqtt_put_str(out + pos, opts->will_payload, wp_len);
    }
    if (has_user) {
        pos += k93_mqtt_put_str(out + pos, (const uint8_t *)opts->username, u_len);
    }
    if (has_pass) {
        pos += k93_mqtt_put_str(out + pos, (const uint8_t *)opts->password, pw_len);
    }
    return (int)pos;
}

int k93_mqtt_decode_connack(const uint8_t *pkt, size_t pkt_len, K93MQTTConnack *out_ack) {
    if (!pkt || !out_ack) return K93_MQTT_ERR_INVALID_ARG;
    if (pkt_len != 4u || pkt[0] != (uint8_t)(K93_MQTT_PKT_CONNACK << 4) || pkt[1] != 2u) {
        return K93_MQTT_ERR_PROTOCOL;
    }
    if ((pkt[2] & 0xFEu) != 0u) return K93_MQTT_ERR_PROTOCOL;
    out_ack->session_present = (pkt[2] & 0x01u) != 0u;
    out_ack->return_code = pkt[3];
    return K93_MQTT_OK;
}

int k93_mqtt_encode_publish(const char *topic,
                            const uint8_t *payload,
                            size_t payload_len,
                            uint8_t qos,
                            bool retain,
                            bool dup,
                            uint16_t packet_id,
                            uint8_t *out,
                            size_t out_cap) {
    if (!topic || topic[0] == '\0' || !out || qos > 1u) return K93_MQTT_ERR_INVALID_ARG;
    if (payload_len > 0u && !payload) return K93_MQTT_ERR_INVALID_ARG;
    if (qos > 0u && packet_id == 0u) return K93_MQTT_ERR_INVALID_ARG;

    size_t tlen = strlen(topic);
    if (tlen > 65535u || strchr(topic, '+') != NULL || strchr(topic, '#') != NULL) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    size_t var_len = 2u + tlen + (qos > 0u ? 2u : 0u);
    if (payload_len > 268435455u - var_len) return K93_MQTT_ERR_TOO_LARGE;
    uint32_t rem_len = (uint32_t)(var_len + payload_len);

    uint8_t rbuf[4];
    int rlen = k93_mqtt_encode_rem_len(rem_len, rbuf);
    if (rlen < 0) return rlen;

    size_t total = 1u + (size_t)rlen + (size_t)rem_len;
    if (total > out_cap) return K93_MQTT_ERR_BUFFER_SMALL;

    uint8_t fh = (uint8_t)((K93_MQTT_PKT_PUBLISH << 4) |
                           (dup ? 0x08u : 0x00u) |
                           ((qos & 0x03u) << 1) |
                           (retain ? 0x01u : 0x00u));
    size_t pos = 0u;
    out[pos++] = fh;
    memcpy(out + pos, rbuf, (size_t)rlen);
    pos += (size_t)rlen;

    pos += k93_mqtt_put_str(out + pos, (const uint8_t *)topic, tlen);
    if (qos > 0u) {
        k93_mqtt_put_u16(out + pos, packet_id);
        pos += 2u;
    }
    if (payload_len > 0u) {
        memcpy(out + pos, payload, payload_len);
        pos += payload_len;
    }
    return (int)pos;
}

int k93_mqtt_decode_publish(const uint8_t *pkt, size_t pkt_len, K93MQTTPublishView *out_pub) {
    if (!pkt || !out_pub || pkt_len < 4u) return K93_MQTT_ERR_INVALID_ARG;
    if ((pkt[0] >> 4) != K93_MQTT_PKT_PUBLISH) return K93_MQTT_ERR_PROTOCOL;

    memset(out_pub, 0, sizeof(*out_pub));
    out_pub->dup = (pkt[0] & 0x08u) != 0u;
    out_pub->qos = (uint8_t)((pkt[0] >> 1) & 0x03u);
    out_pub->retain = (pkt[0] & 0x01u) != 0u;
    if (out_pub->qos > 2u) return K93_MQTT_ERR_PROTOCOL;

    uint32_t rem_len = 0u;
    size_t rconsumed = 0u;
    if (k93_mqtt_decode_rem_len(pkt + 1u, pkt_len - 1u, &rem_len, &rconsumed) != K93_MQTT_OK) {
        return K93_MQTT_ERR_PROTOCOL;
    }
    size_t body_start = 1u + rconsumed;
    if (rem_len != pkt_len - body_start) return K93_MQTT_ERR_PROTOCOL;
    size_t body_end = body_start + (size_t)rem_len;

    if (body_start + 2u > body_end) return K93_MQTT_ERR_PROTOCOL;
    uint16_t tlen = k93_mqtt_get_u16(pkt + body_start);
    size_t pos = body_start + 2u;
    if (tlen == 0u || (size_t)tlen > body_end - pos) return K93_MQTT_ERR_PROTOCOL;

    const char *topic_ptr = (const char *)(pkt + pos);
    if (memchr(topic_ptr, '\0', (size_t)tlen) != NULL ||
        memchr(topic_ptr, '+', (size_t)tlen) != NULL ||
        memchr(topic_ptr, '#', (size_t)tlen) != NULL) {
        return K93_MQTT_ERR_PROTOCOL;
    }

    out_pub->topic = topic_ptr;
    out_pub->topic_len = (size_t)tlen;
    pos += (size_t)tlen;

    if (out_pub->qos > 0u) {
        if (pos + 2u > body_end) return K93_MQTT_ERR_PROTOCOL;
        out_pub->packet_id = k93_mqtt_get_u16(pkt + pos);
        if (out_pub->packet_id == 0u) return K93_MQTT_ERR_PROTOCOL;
        pos += 2u;
    }
    out_pub->payload = pkt + pos;
    out_pub->payload_len = body_end - pos;
    return K93_MQTT_OK;
}

int k93_mqtt_encode_puback(uint16_t packet_id, uint8_t *out, size_t out_cap) {
    if (!out || out_cap < 4u || packet_id == 0u) return K93_MQTT_ERR_BUFFER_SMALL;
    out[0] = (uint8_t)(K93_MQTT_PKT_PUBACK << 4);
    out[1] = 2u;
    k93_mqtt_put_u16(out + 2u, packet_id);
    return 4;
}

int k93_mqtt_decode_puback(const uint8_t *pkt, size_t pkt_len, uint16_t *out_packet_id) {
    if (!pkt || !out_packet_id) return K93_MQTT_ERR_INVALID_ARG;
    if (pkt_len != 4u || pkt[0] != (uint8_t)(K93_MQTT_PKT_PUBACK << 4) || pkt[1] != 2u) {
        return K93_MQTT_ERR_PROTOCOL;
    }
    *out_packet_id = k93_mqtt_get_u16(pkt + 2u);
    return K93_MQTT_OK;
}

int k93_mqtt_encode_subscribe(uint16_t packet_id,
                              const char *topic_filter,
                              uint8_t qos,
                              uint8_t *out,
                              size_t out_cap) {
    if (!topic_filter || topic_filter[0] == '\0' || !out || packet_id == 0u || qos > 1u) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    size_t flen = strlen(topic_filter);
    if (flen > 65535u) return K93_MQTT_ERR_INVALID_ARG;
    uint32_t rem_len = (uint32_t)(2u + 2u + flen + 1u);

    uint8_t rbuf[4];
    int rlen = k93_mqtt_encode_rem_len(rem_len, rbuf);
    if (rlen < 0) return rlen;
    size_t total = 1u + (size_t)rlen + (size_t)rem_len;
    if (total > out_cap) return K93_MQTT_ERR_BUFFER_SMALL;

    size_t pos = 0u;
    out[pos++] = (uint8_t)((K93_MQTT_PKT_SUBSCRIBE << 4) | 0x02u); /* Reserved bits 0010 */
    memcpy(out + pos, rbuf, (size_t)rlen);
    pos += (size_t)rlen;
    k93_mqtt_put_u16(out + pos, packet_id);
    pos += 2u;
    pos += k93_mqtt_put_str(out + pos, (const uint8_t *)topic_filter, flen);
    out[pos++] = qos;
    return (int)pos;
}

int k93_mqtt_decode_suback(const uint8_t *pkt,
                           size_t pkt_len,
                           uint16_t *out_packet_id,
                           uint8_t *out_return_code) {
    if (!pkt || !out_packet_id || !out_return_code || pkt_len < 5u) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    if (pkt[0] != (uint8_t)(K93_MQTT_PKT_SUBACK << 4)) return K93_MQTT_ERR_PROTOCOL;

    uint32_t rem_len = 0u;
    size_t rconsumed = 0u;
    if (k93_mqtt_decode_rem_len(pkt + 1u, pkt_len - 1u, &rem_len, &rconsumed) != K93_MQTT_OK) {
        return K93_MQTT_ERR_PROTOCOL;
    }
    size_t start = 1u + rconsumed;
    if (rem_len < 3u || rem_len != pkt_len - start) return K93_MQTT_ERR_PROTOCOL;

    *out_packet_id = k93_mqtt_get_u16(pkt + start);
    *out_return_code = pkt[start + 2u];
    return K93_MQTT_OK;
}

int k93_mqtt_encode_unsubscribe(uint16_t packet_id,
                                const char *topic_filter,
                                uint8_t *out,
                                size_t out_cap) {
    if (!topic_filter || topic_filter[0] == '\0' || !out || packet_id == 0u) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    size_t flen = strlen(topic_filter);
    if (flen > 65535u) return K93_MQTT_ERR_INVALID_ARG;
    uint32_t rem_len = (uint32_t)(2u + 2u + flen);

    uint8_t rbuf[4];
    int rlen = k93_mqtt_encode_rem_len(rem_len, rbuf);
    if (rlen < 0) return rlen;
    size_t total = 1u + (size_t)rlen + (size_t)rem_len;
    if (total > out_cap) return K93_MQTT_ERR_BUFFER_SMALL;

    size_t pos = 0u;
    out[pos++] = (uint8_t)((K93_MQTT_PKT_UNSUBSCRIBE << 4) | 0x02u); /* Reserved bits 0010 */
    memcpy(out + pos, rbuf, (size_t)rlen);
    pos += (size_t)rlen;
    k93_mqtt_put_u16(out + pos, packet_id);
    pos += 2u;
    pos += k93_mqtt_put_str(out + pos, (const uint8_t *)topic_filter, flen);
    return (int)pos;
}

int k93_mqtt_decode_unsuback(const uint8_t *pkt, size_t pkt_len, uint16_t *out_packet_id) {
    if (!pkt || !out_packet_id) return K93_MQTT_ERR_INVALID_ARG;
    if (pkt_len != 4u || pkt[0] != (uint8_t)(K93_MQTT_PKT_UNSUBACK << 4) || pkt[1] != 2u) {
        return K93_MQTT_ERR_PROTOCOL;
    }
    *out_packet_id = k93_mqtt_get_u16(pkt + 2u);
    return K93_MQTT_OK;
}

int k93_mqtt_encode_pingreq(uint8_t out[2]) {
    if (!out) return K93_MQTT_ERR_INVALID_ARG;
    out[0] = (uint8_t)(K93_MQTT_PKT_PINGREQ << 4);
    out[1] = 0u;
    return 2;
}

int k93_mqtt_encode_pingresp(uint8_t out[2]) {
    if (!out) return K93_MQTT_ERR_INVALID_ARG;
    out[0] = (uint8_t)(K93_MQTT_PKT_PINGRESP << 4);
    out[1] = 0u;
    return 2;
}

int k93_mqtt_encode_disconnect(uint8_t out[2]) {
    if (!out) return K93_MQTT_ERR_INVALID_ARG;
    out[0] = (uint8_t)(K93_MQTT_PKT_DISCONNECT << 4);
    out[1] = 0u;
    return 2;
}

/* ---------------- High-Level MQTT Client over K93TLSStream ---------------- */

static uint16_t k93_mqtt_alloc_id(K93MQTTClient *c) {
    c->next_packet_id++;
    if (c->next_packet_id == 0u) c->next_packet_id = 1u;
    return c->next_packet_id;
}

static int k93_mqtt_read_exact(K93TLSStream *s, uint8_t *buf, size_t len) {
    size_t got = 0u;
    while (got < len) {
        ssize_t n = k93_stream_read(s, buf + got, len - got);
        if (n == 0) return K93_MQTT_ERR_DISCONNECTED;
        if (n == K93_STREAM_ERR_TIMEOUT) return K93_MQTT_ERR_TIMEOUT;
        if (n < 0) return K93_MQTT_ERR_IO;
        got += (size_t)n;
    }
    return K93_MQTT_OK;
}

static int k93_mqtt_read_packet(K93MQTTClient *c, uint8_t **out_pkt, size_t *out_len) {
    *out_pkt = NULL;
    *out_len = 0u;
    if (!c || !c->stream) return K93_MQTT_ERR_DISCONNECTED;

    uint8_t fh = 0u;
    int rc = k93_mqtt_read_exact(c->stream, &fh, 1u);
    if (rc != K93_MQTT_OK) return rc;

    uint8_t rl_bytes[4];
    size_t rl_count = 0u;
    uint32_t rem_len = 0u;
    uint32_t mult = 1u;
    for (;;) {
        if (rl_count >= 4u) {
            c->connected = false;
            return K93_MQTT_ERR_PROTOCOL;
        }
        rc = k93_mqtt_read_exact(c->stream, &rl_bytes[rl_count], 1u);
        if (rc != K93_MQTT_OK) {
            /* Mid-packet timeout or IO error desynchronizes framing; mark disconnected */
            c->connected = false;
            return (rc == K93_MQTT_ERR_TIMEOUT) ? K93_MQTT_ERR_IO : rc;
        }
        uint8_t b = rl_bytes[rl_count++];
        rem_len += (uint32_t)(b & 0x7Fu) * mult;
        if ((b & 0x80u) == 0u) break;
        if (rl_count >= 4u) {
            c->connected = false;
            return K93_MQTT_ERR_PROTOCOL;
        }
        mult *= 128u;
    }

    if ((size_t)rem_len > c->max_packet_bytes) {
        c->connected = false;
        return K93_MQTT_ERR_TOO_LARGE;
    }

    size_t total = 1u + rl_count + (size_t)rem_len;
    uint8_t *pkt = (uint8_t *)malloc(total);
    if (!pkt) {
        c->connected = false;
        return K93_MQTT_ERR_OOM;
    }

    pkt[0] = fh;
    memcpy(pkt + 1u, rl_bytes, rl_count);
    if (rem_len > 0u) {
        rc = k93_mqtt_read_exact(c->stream, pkt + 1u + rl_count, (size_t)rem_len);
        if (rc != K93_MQTT_OK) {
            free(pkt);
            c->connected = false;
            return (rc == K93_MQTT_ERR_TIMEOUT) ? K93_MQTT_ERR_IO : rc;
        }
    }

    *out_pkt = pkt;
    *out_len = total;
    return K93_MQTT_OK;
}

static int k93_mqtt_handle_incoming(K93MQTTClient *c, const uint8_t *pkt, size_t pkt_len) {
    uint8_t ptype = (uint8_t)(pkt[0] >> 4);
    if (ptype == K93_MQTT_PKT_PUBLISH) {
        K93MQTTPublishView view;
        int rc = k93_mqtt_decode_publish(pkt, pkt_len, &view);
        if (rc != K93_MQTT_OK) return rc;

        if (view.qos == 1u && view.packet_id != 0u) {
            uint8_t ack[4];
            if (k93_mqtt_encode_puback(view.packet_id, ack, sizeof(ack)) == 4) {
                if (k93_stream_write_all(c->stream, ack, sizeof(ack)) != K93_STREAM_OK) {
                    c->connected = false;
                    return K93_MQTT_ERR_IO;
                }
            }
        }
        if (c->on_message) {
            char *topic_z = (char *)malloc(view.topic_len + 1u);
            if (!topic_z) return K93_MQTT_ERR_OOM;
            memcpy(topic_z, view.topic, view.topic_len);
            topic_z[view.topic_len] = '\0';
            c->on_message(topic_z, view.payload, view.payload_len,
                          view.qos, view.retain, c->user_ctx);
            free(topic_z);
        }
    }
    return K93_MQTT_OK;
}

void k93_mqtt_init(K93MQTTClient *client,
                   k93_mqtt_message_cb on_message,
                   void *user_ctx) {
    if (!client) return;
    memset(client, 0, sizeof(*client));
    client->max_packet_bytes = K93_MQTT_DEFAULT_MAX_PACKET;
    client->on_message = on_message;
    client->user_ctx = user_ctx;
}

int k93_mqtt_connect(K93MQTTClient *client,
                     const char *host,
                     uint16_t port,
                     const K93TLSStreamConfig *tls_cfg,
                     const K93MQTTConnectOptions *opts) {
    if (!client || !host || port == 0u || !opts) return K93_MQTT_ERR_INVALID_ARG;
    k93_mqtt_free(client);

    K93TLSStream *stream = NULL;
    int src = k93_stream_connect(host, port, tls_cfg, &stream);
    if (src != K93_STREAM_OK || !stream) {
        return (src == K93_STREAM_ERR_TIMEOUT) ? K93_MQTT_ERR_TIMEOUT : K93_MQTT_ERR_IO;
    }

    uint8_t pkt[4096];
    int n = k93_mqtt_encode_connect(opts, pkt, sizeof(pkt));
    if (n < 0) {
        k93_stream_close(stream);
        return n;
    }

    if (k93_stream_write_all(stream, pkt, (size_t)n) != K93_STREAM_OK) {
        k93_stream_close(stream);
        return K93_MQTT_ERR_IO;
    }

    client->stream = stream;
    client->owns_stream = true;

    uint8_t *resp = NULL;
    size_t rlen = 0u;
    int rc = k93_mqtt_read_packet(client, &resp, &rlen);
    if (rc != K93_MQTT_OK) {
        k93_mqtt_free(client);
        return rc;
    }

    K93MQTTConnack ack;
    rc = k93_mqtt_decode_connack(resp, rlen, &ack);
    free(resp);
    if (rc != K93_MQTT_OK) {
        k93_mqtt_free(client);
        return rc;
    }

    client->last_connack_rc = ack.return_code;
    if (ack.return_code != 0u) {
        k93_mqtt_free(client);
        return K93_MQTT_ERR_CONN_REFUSED;
    }

    client->connected = true;
    return K93_MQTT_OK;
}

int k93_mqtt_publish(K93MQTTClient *client,
                     const char *topic,
                     const uint8_t *payload,
                     size_t payload_len,
                     uint8_t qos,
                     bool retain) {
    if (!client || !client->connected || !client->stream) return K93_MQTT_ERR_DISCONNECTED;
    if (!topic || topic[0] == '\0' || qos > 1u) return K93_MQTT_ERR_INVALID_ARG;
    if (payload_len > 0u && !payload) return K93_MQTT_ERR_INVALID_ARG;

    size_t tlen = strlen(topic);
    if (tlen > 65535u || strchr(topic, '+') != NULL || strchr(topic, '#') != NULL) {
        return K93_MQTT_ERR_INVALID_ARG;
    }
    size_t var_len = 2u + tlen + (qos > 0u ? 2u : 0u);
    size_t max_rem = (client->max_packet_bytes > 0u && client->max_packet_bytes < 268435455u)
                         ? client->max_packet_bytes
                         : 268435455u;
    if (var_len > max_rem || payload_len > max_rem - var_len) {
        return K93_MQTT_ERR_TOO_LARGE;
    }

    uint16_t pid = (qos > 0u) ? k93_mqtt_alloc_id(client) : 0u;
    size_t cap = var_len + payload_len + 8u;
    uint8_t *pkt = (uint8_t *)malloc(cap);
    if (!pkt) return K93_MQTT_ERR_OOM;

    int n = k93_mqtt_encode_publish(topic, payload, payload_len, qos, retain, false, pid, pkt, cap);
    if (n < 0) {
        free(pkt);
        return n;
    }

    int wrc = k93_stream_write_all(client->stream, pkt, (size_t)n);
    free(pkt);
    if (wrc != K93_STREAM_OK) {
        client->connected = false;
        return K93_MQTT_ERR_IO;
    }

    if (qos == 1u) {
        for (int tries = 0; tries < 128; tries++) {
            uint8_t *resp = NULL;
            size_t rlen = 0u;
            int rc = k93_mqtt_read_packet(client, &resp, &rlen);
            if (rc != K93_MQTT_OK) return rc;

            uint8_t ptype = (uint8_t)(resp[0] >> 4);
            if (ptype == K93_MQTT_PKT_PUBACK) {
                uint16_t ack_id = 0u;
                rc = k93_mqtt_decode_puback(resp, rlen, &ack_id);
                free(resp);
                if (rc != K93_MQTT_OK) return rc;
                if (ack_id == pid) return K93_MQTT_OK;
                return K93_MQTT_ERR_PROTOCOL;
            }
            rc = k93_mqtt_handle_incoming(client, resp, rlen);
            free(resp);
            if (rc != K93_MQTT_OK) return rc;
        }
        return K93_MQTT_ERR_PROTOCOL;
    }

    return K93_MQTT_OK;
}

int k93_mqtt_subscribe(K93MQTTClient *client,
                       const char *topic_filter,
                       uint8_t qos,
                       uint8_t *out_granted_qos) {
    if (!client || !client->connected || !client->stream) return K93_MQTT_ERR_DISCONNECTED;
    if (!topic_filter || qos > 1u) return K93_MQTT_ERR_INVALID_ARG;

    uint16_t pid = k93_mqtt_alloc_id(client);
    uint8_t pkt[1024];
    int n = k93_mqtt_encode_subscribe(pid, topic_filter, qos, pkt, sizeof(pkt));
    if (n < 0) return n;

    if (k93_stream_write_all(client->stream, pkt, (size_t)n) != K93_STREAM_OK) {
        return K93_MQTT_ERR_IO;
    }

    for (int tries = 0; tries < 128; tries++) {
        uint8_t *resp = NULL;
        size_t rlen = 0u;
        int rc = k93_mqtt_read_packet(client, &resp, &rlen);
        if (rc != K93_MQTT_OK) return rc;

        uint8_t ptype = (uint8_t)(resp[0] >> 4);
        if (ptype == K93_MQTT_PKT_SUBACK) {
            uint16_t ack_id = 0u;
            uint8_t gr = 0x80u;
            rc = k93_mqtt_decode_suback(resp, rlen, &ack_id, &gr);
            free(resp);
            if (rc != K93_MQTT_OK || ack_id != pid) return K93_MQTT_ERR_PROTOCOL;
            if (out_granted_qos) *out_granted_qos = gr;
            return (gr == 0x80u) ? K93_MQTT_ERR_CONN_REFUSED : K93_MQTT_OK;
        }
        rc = k93_mqtt_handle_incoming(client, resp, rlen);
        free(resp);
        if (rc != K93_MQTT_OK) return rc;
    }
    return K93_MQTT_ERR_PROTOCOL;
}

int k93_mqtt_unsubscribe(K93MQTTClient *client, const char *topic_filter) {
    if (!client || !client->connected || !client->stream) return K93_MQTT_ERR_DISCONNECTED;
    if (!topic_filter) return K93_MQTT_ERR_INVALID_ARG;

    uint16_t pid = k93_mqtt_alloc_id(client);
    uint8_t pkt[1024];
    int n = k93_mqtt_encode_unsubscribe(pid, topic_filter, pkt, sizeof(pkt));
    if (n < 0) return n;

    if (k93_stream_write_all(client->stream, pkt, (size_t)n) != K93_STREAM_OK) {
        return K93_MQTT_ERR_IO;
    }

    for (int tries = 0; tries < 128; tries++) {
        uint8_t *resp = NULL;
        size_t rlen = 0u;
        int rc = k93_mqtt_read_packet(client, &resp, &rlen);
        if (rc != K93_MQTT_OK) return rc;

        uint8_t ptype = (uint8_t)(resp[0] >> 4);
        if (ptype == K93_MQTT_PKT_UNSUBACK) {
            uint16_t ack_id = 0u;
            rc = k93_mqtt_decode_unsuback(resp, rlen, &ack_id);
            free(resp);
            return (rc == K93_MQTT_OK && ack_id == pid) ? K93_MQTT_OK : K93_MQTT_ERR_PROTOCOL;
        }
        rc = k93_mqtt_handle_incoming(client, resp, rlen);
        free(resp);
        if (rc != K93_MQTT_OK) return rc;
    }
    return K93_MQTT_ERR_PROTOCOL;
}

int k93_mqtt_ping(K93MQTTClient *client) {
    if (!client || !client->connected || !client->stream) return K93_MQTT_ERR_DISCONNECTED;
    uint8_t ping[2];
    k93_mqtt_encode_pingreq(ping);
    if (k93_stream_write_all(client->stream, ping, sizeof(ping)) != K93_STREAM_OK) {
        return K93_MQTT_ERR_IO;
    }

    for (int tries = 0; tries < 128; tries++) {
        uint8_t *resp = NULL;
        size_t rlen = 0u;
        int rc = k93_mqtt_read_packet(client, &resp, &rlen);
        if (rc != K93_MQTT_OK) return rc;

        uint8_t ptype = (uint8_t)(resp[0] >> 4);
        if (ptype == K93_MQTT_PKT_PINGRESP && rlen == 2u && resp[1] == 0u) {
            free(resp);
            return K93_MQTT_OK;
        }
        rc = k93_mqtt_handle_incoming(client, resp, rlen);
        free(resp);
        if (rc != K93_MQTT_OK) return rc;
    }
    return K93_MQTT_ERR_PROTOCOL;
}

int k93_mqtt_poll_once(K93MQTTClient *client, uint32_t timeout_ms) {
    if (!client || !client->connected || !client->stream) return K93_MQTT_ERR_DISCONNECTED;
    if (timeout_ms > 0u) {
        (void)k93_stream_set_timeout(client->stream, timeout_ms);
    }

    uint8_t *pkt = NULL;
    size_t plen = 0u;
    int rc = k93_mqtt_read_packet(client, &pkt, &plen);
    if (rc != K93_MQTT_OK) return rc;

    rc = k93_mqtt_handle_incoming(client, pkt, plen);
    free(pkt);
    return rc;
}

int k93_mqtt_disconnect(K93MQTTClient *client) {
    if (!client) return K93_MQTT_ERR_INVALID_ARG;
    if (client->connected && client->stream) {
        uint8_t disc[2];
        k93_mqtt_encode_disconnect(disc);
        (void)k93_stream_write_all(client->stream, disc, sizeof(disc));
    }
    k93_mqtt_free(client);
    return K93_MQTT_OK;
}

void k93_mqtt_free(K93MQTTClient *client) {
    if (!client) return;
    if (client->stream && client->owns_stream) {
        k93_stream_close(client->stream);
    }
    client->stream = NULL;
    client->connected = false;
}
