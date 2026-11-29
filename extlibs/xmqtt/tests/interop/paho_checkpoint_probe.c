#include "MQTTClient.h"
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char topic[] = "paho/checkpoint";
static const char subscriber[] = "paho-checkpoint-subscriber";
static unsigned char payloads[][5] = {{'A', 0, 0xff, 0x12, 'a'}, {'B', 0xff, 0, 0x19, 'b'}};

static void require(bool ok, const char* operation)
{
    if (!ok) {
        fprintf(stderr, "Paho checkpoint probe failed: %s\n", operation);
        exit(1);
    }
}

static void response(MQTTResponse result, const char* operation, bool exact, int reason)
{
    int actual = result.reasonCode;
    MQTTResponse_free(result);
    if ((exact && actual != reason) || (!exact && (actual < 0 || actual >= 0x80))) {
        fprintf(stderr, "Paho checkpoint probe failed: %s, reason %d\n", operation, actual);
        exit(1);
    }
}

static void publish(MQTTClient client)
{
    for (size_t index = 0; index < sizeof(payloads) / sizeof(payloads[0]); ++index) {
        MQTTClient_message message = MQTTClient_message_initializer;
        message.qos = 2;
        message.payload = payloads[index];
        message.payloadlen = sizeof(payloads[index]);
        MQTTClient_deliveryToken token = 0;
        response(MQTTClient_publishMessage5(client, topic, &message, &token), "publish", false, 0);
        require(MQTTClient_waitForCompletion(client, token, 5000) == MQTTCLIENT_SUCCESS, "PUBCOMP completion");
    }
}

static void receive(MQTTClient client, bool existing)
{
    for (size_t index = 0; existing && index < sizeof(payloads) / sizeof(payloads[0]); ++index) {
        MQTTClient_message* message = NULL;
        char* received = NULL;
        int length = 0;
        int result = MQTTClient_receive(client, &received, &length, &message, 5000);
        require(result == MQTTCLIENT_SUCCESS && message && received, "queued message");
        if (length == 0) length = (int)strlen(received);
        require(length == (int)sizeof(topic) - 1 && !memcmp(received, topic, sizeof(topic) - 1), "message topic");
        require(message->qos == 2 && message->payloadlen == (int)sizeof(payloads[index]) &&
                !memcmp(message->payload, payloads[index], sizeof(payloads[index])), "ordered binary QoS 2 payload");
        MQTTClient_freeMessage(&message);
        MQTTClient_free(received);
    }
    MQTTClient_message* extra = NULL;
    char* ignored = NULL;
    int length = 0;
    require(MQTTClient_receive(client, &ignored, &length, &extra, 250) == MQTTCLIENT_SUCCESS &&
            extra == NULL && ignored == NULL && MQTTClient_isConnected(client), "live session without duplicate delivery");
}

static atomic_bool rejected_name;

static int certificate_error(const char* text, size_t length, void* context)
{
    static const char expected[] = "certificate verify failed";
    const size_t bytes = sizeof(expected) - 1;
    for (size_t i = 0; length >= bytes && i <= length - bytes; ++i) {
        if (!memcmp(text + i, expected, bytes)) {
            atomic_store((atomic_bool*)context, true);
            break;
        }
    }
    return 1;
}

static void hostname_trace(enum MQTTCLIENT_TRACE_LEVELS level, char* message)
{
    (void)level;
    if (strstr(message, "X509_check_host for hostname ") && strstr(message, " failed, rc "))
        atomic_store(&rejected_name, true);
}

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) return 2;
    bool seed = !strcmp(argv[1], "seed");
    bool publishing = !strcmp(argv[1], "publish");
    bool draining = !strcmp(argv[1], "drain");
    bool empty = !strcmp(argv[1], "empty");
    bool reject_ca = !strcmp(argv[1], "reject-ca");
    bool reject_host = !strcmp(argv[1], "reject-host");
    bool reject = reject_ca || reject_host;
    if ((!seed && !publishing && !draining && !empty && !reject) || (reject && argc != 4)) return 2;
    MQTTClient client = NULL;
    MQTTClient_createOptions create = MQTTClient_createOptions_initializer;
    create.MQTTVersion = MQTTVERSION_5;
    require(MQTTClient_createWithOptions(&client, argv[2], publishing ? "paho-checkpoint-publisher" : subscriber,
             MQTTCLIENT_PERSISTENCE_NONE, NULL, &create) == MQTTCLIENT_SUCCESS, "create MQTT 5 client");
    MQTTClient_connectOptions connect = MQTTClient_connectOptions_initializer5;
    connect.cleanstart = seed || publishing;
    connect.connectTimeout = 5;
    MQTTClient_SSLOptions ssl = MQTTClient_SSLOptions_initializer;
    atomic_bool rejected_certificate = false;
    if (argc == 4) {
        ssl.trustStore = argv[3];
        ssl.verify = 1;
        ssl.disableDefaultTrustStore = 1;
        ssl.ssl_error_cb = certificate_error;
        ssl.ssl_error_context = &rejected_certificate;
        connect.ssl = &ssl;
    }
    if (reject_host) {
        MQTTClient_setTraceCallback(hostname_trace);
        MQTTClient_setTraceLevel(MQTTCLIENT_TRACE_PROTOCOL);
    }
    MQTTProperties properties = MQTTProperties_initializer;
    if (!publishing) {
        MQTTProperty expiry = {.identifier = MQTTPROPERTY_CODE_SESSION_EXPIRY_INTERVAL};
        expiry.value.integer4 = 300;
        require(MQTTProperties_add(&properties, &expiry) == 0, "session expiry");
    }
    MQTTResponse connected = MQTTClient_connect5(client, &connect, &properties, NULL);
    MQTTProperties_free(&properties);
    if (reject) {
        bool evidence = reject_ca ? atomic_load(&rejected_certificate) : atomic_load(&rejected_name);
        int reason = (int)connected.reasonCode;
        if (reason >= 0 || !evidence || MQTTClient_isConnected(client)) {
            fprintf(stderr, "TLS refusal check failed: reason=%d verification_evidence=%d\n", reason, evidence);
            exit(1);
        }
        MQTTResponse_free(connected);
        MQTTClient_destroy(&client);
        puts(argv[1]);
        return 0;
    }
    response(connected, "CONNECT", true, 0);
    require(connect.returned.MQTTVersion == MQTTVERSION_5 &&
            connect.returned.sessionPresent == (int)(draining || empty), "CONNACK session-present");
    if (seed) {
        response(MQTTClient_subscribe5(client, topic, 2, NULL, NULL), "SUBACK QoS 2", true, 2);
    } else if (publishing) {
        publish(client);
    } else {
        receive(client, draining);
    }
    require(MQTTClient_disconnect5(client, 1000, MQTTREASONCODE_SUCCESS, NULL) == MQTTCLIENT_SUCCESS, "disconnect");
    MQTTClient_destroy(&client);
    printf("%s session_present=%d deliveries=%u\n", argv[1], connect.returned.sessionPresent, draining ? 2u : 0u);
    return 0;
}
