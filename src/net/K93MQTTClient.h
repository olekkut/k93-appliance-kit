#ifndef K93_MQTT_CLIENT_H
#define K93_MQTT_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net/K93TLSStream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define K93_MQTT_DEFAULT_MAX_PACKET (256u * 1024u)

typedef enum {
    K93_MQTT_PKT_CONNECT     = 1,
    K93_MQTT_PKT_CONNACK     = 2,
    K93_MQTT_PKT_PUBLISH     = 3,
    K93_MQTT_PKT_PUBACK      = 4,
    K93_MQTT_PKT_SUBSCRIBE   = 8,
    K93_MQTT_PKT_SUBACK      = 9,
    K93_MQTT_PKT_UNSUBSCRIBE = 10,
    K93_MQTT_PKT_UNSUBACK    = 11,
    K93_MQTT_PKT_PINGREQ     = 12,
    K93_MQTT_PKT_PINGRESP    = 13,
    K93_MQTT_PKT_DISCONNECT  = 14
} K93MQTTPacketType;

typedef enum {
    K93_MQTT_OK                = 0,
    K93_MQTT_ERR_INVALID_ARG   = -1,
    K93_MQTT_ERR_BUFFER_SMALL  = -2,
    K93_MQTT_ERR_PROTOCOL      = -3,
    K93_MQTT_ERR_CONN_REFUSED  = -4,
    K93_MQTT_ERR_IO            = -5,
    K93_MQTT_ERR_TIMEOUT       = -6,
    K93_MQTT_ERR_TOO_LARGE     = -7,
    K93_MQTT_ERR_OOM           = -8,
    K93_MQTT_ERR_DISCONNECTED  = -9
} K93MQTTStatus;

typedef struct {
    const char *client_id;
    const char *username;      /* Optional */
    const char *password;      /* Optional */
    uint16_t keepalive_sec;
    bool clean_session;
    /* Optional Last Will and Testament (LWT) */
    const char *will_topic;
    const uint8_t *will_payload;
    size_t will_payload_len;
    uint8_t will_qos;          /* 0 or 1 */
    bool will_retain;
} K93MQTTConnectOptions;

typedef struct {
    bool session_present;
    uint8_t return_code;       /* 0 = Connection Accepted */
} K93MQTTConnack;

typedef struct {
    const char *topic;         /* Points into decoded packet buffer (not NUL-terminated unless copied) */
    size_t topic_len;
    const uint8_t *payload;
    size_t payload_len;
    uint8_t qos;
    bool retain;
    bool dup;
    uint16_t packet_id;
} K93MQTTPublishView;

typedef void (*k93_mqtt_message_cb)(const char *topic,
                                    const uint8_t *payload,
                                    size_t payload_len,
                                    uint8_t qos,
                                    bool retain,
                                    void *user_ctx);

typedef struct K93MQTTClient {
    K93TLSStream *stream;
    bool owns_stream;
    bool connected;
    uint16_t next_packet_id;
    size_t max_packet_bytes;
    k93_mqtt_message_cb on_message;
    void *user_ctx;
    uint8_t last_connack_rc;
} K93MQTTClient;

/* MQTT 3.1.1 Section 4.7 topic filter wildcard matcher (+ single-level, # multi-level). */
bool k93_mqtt_topic_matches(const char *filter, const char *topic);

/* Pure MQTT 3.1.1 variable-length integer codec (1..4 bytes). */
int k93_mqtt_encode_rem_len(uint32_t value, uint8_t out[4]);
int k93_mqtt_decode_rem_len(const uint8_t *buf, size_t len, uint32_t *out_value, size_t *out_consumed);

/* Pure MQTT 3.1.1 packet encoders/decoders (return byte count or negative K93MQTTStatus). */
int k93_mqtt_encode_connect(const K93MQTTConnectOptions *opts, uint8_t *out, size_t out_cap);
int k93_mqtt_decode_connack(const uint8_t *pkt, size_t pkt_len, K93MQTTConnack *out_ack);

int k93_mqtt_encode_publish(const char *topic,
                            const uint8_t *payload,
                            size_t payload_len,
                            uint8_t qos,
                            bool retain,
                            bool dup,
                            uint16_t packet_id,
                            uint8_t *out,
                            size_t out_cap);
int k93_mqtt_decode_publish(const uint8_t *pkt, size_t pkt_len, K93MQTTPublishView *out_pub);

int k93_mqtt_encode_puback(uint16_t packet_id, uint8_t *out, size_t out_cap);
int k93_mqtt_decode_puback(const uint8_t *pkt, size_t pkt_len, uint16_t *out_packet_id);

int k93_mqtt_encode_subscribe(uint16_t packet_id,
                              const char *topic_filter,
                              uint8_t qos,
                              uint8_t *out,
                              size_t out_cap);
int k93_mqtt_decode_suback(const uint8_t *pkt,
                           size_t pkt_len,
                           uint16_t *out_packet_id,
                           uint8_t *out_return_code);

int k93_mqtt_encode_unsubscribe(uint16_t packet_id,
                                const char *topic_filter,
                                uint8_t *out,
                                size_t out_cap);
int k93_mqtt_decode_unsuback(const uint8_t *pkt, size_t pkt_len, uint16_t *out_packet_id);

int k93_mqtt_encode_pingreq(uint8_t out[2]);
int k93_mqtt_encode_pingresp(uint8_t out[2]);
int k93_mqtt_encode_disconnect(uint8_t out[2]);

/* High-level MQTT 3.1.1 client over K93TLSStream (TCP + MQTTS TLS 1.3). */
void k93_mqtt_init(K93MQTTClient *client,
                   k93_mqtt_message_cb on_message,
                   void *user_ctx);

int k93_mqtt_connect(K93MQTTClient *client,
                     const char *host,
                     uint16_t port,
                     const K93TLSStreamConfig *tls_cfg,
                     const K93MQTTConnectOptions *opts);

int k93_mqtt_publish(K93MQTTClient *client,
                     const char *topic,
                     const uint8_t *payload,
                     size_t payload_len,
                     uint8_t qos,
                     bool retain);

int k93_mqtt_subscribe(K93MQTTClient *client,
                       const char *topic_filter,
                       uint8_t qos,
                       uint8_t *out_granted_qos);

int k93_mqtt_unsubscribe(K93MQTTClient *client, const char *topic_filter);

int k93_mqtt_ping(K93MQTTClient *client);

/* Reads and processes one incoming MQTT packet (auto-PUBACKs QoS 1 PUBLISH). */
int k93_mqtt_poll_once(K93MQTTClient *client, uint32_t timeout_ms);

int k93_mqtt_disconnect(K93MQTTClient *client);
void k93_mqtt_free(K93MQTTClient *client);

#ifdef __cplusplus
}
#endif

#endif /* K93_MQTT_CLIENT_H */
