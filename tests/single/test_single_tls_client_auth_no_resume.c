#define XRT_MODULE_TLS_CLIENT_AUTH
#define XRT_MODULE_TLS_IDENTITY_RSA
#define XRT_MODULE_TLS_KEY_EXCHANGE_X25519
#define XRT_MODULE_TLS_RECORD_AES
#define XRT_MODULE_TLS_SCHEDULE_SHA256
#define XRT_MODULE_PEM
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include "../test.h"
#include "../fixtures/tls_identity_legacy.h"

#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
#error "Client authentication must remain independent of ticket resumption"
#endif

int main(void)
{
    uint8 key[2048]; size_t size;
    xbytesview cert = { X509_LEGACY_RSA_CERT, sizeof(X509_LEGACY_RSA_CERT) };
    testRequire(testTlsIdentityLegacyKey(key, sizeof(key), &size), "decode fixture");
    xtlsidentity* identity = xrtTlsIdentityRsa(&cert, 1, (xbytesview){ key, size });
    xrtSecureZero(key, sizeof(key));
    xx509store* store = xrtX509StoreCreate();
    testRequire(identity && store && xrtX509StoreAdd(store, cert.Data, cert.Size) == X509_VALUE, "identity and store");
    xtlsverifierconfig verify; xrtTlsVerifierConfigInit(&verify); verify.Store = store;
    xtlsverifier* verifier = xrtTlsVerifierCreate(&verify);
    xtlsclientconfig config; xrtTlsClientConfigInit(&config);
    config.ServerName = XRT_STR_LITERAL("example.com"); config.Verifier = verifier;
    xtlsclientauthconfigv1 auth; xrtTlsClientAuthConfigInitV1(&auth); auth.Identity = identity;
    testRequire(verifier && !xrtTlsClientCreateAuthV2(&config, &auth, XTLS_CLIENT_AUTH_RESUME, NULL) &&
        xrtErrorIs(xrtGetError(), XERR_UNSUPPORTED), "unavailable resume option rejected");
    xrtClearError();
    for (unsigned mode = 0; mode < 3; mode++) {
        xtlssession* session = mode ? xrtTlsClientCreateAuthV2(&config, &auth,
            mode == 2 ? XTLS_CLIENT_AUTH_POST_HANDSHAKE : 0, NULL) : xrtTlsClientCreateAuthV1(&config, &auth, NULL);
        xnetspan span; xtlsrecord record; xtlshandshake message; xtlsclienthello hello; xtlsextension extension;
        testRequire(session && xrtTlsSessionSendFront(session, &span) &&
            xrtTlsRecordParse((xbytesview){ span.Data, span.Size }, &record, NULL) == XTLS_OK &&
            xrtTlsHandshakeParse(record.Payload, &message, NULL) == XTLS_OK &&
            xrtTlsClientHelloParse(message.Body, &hello), "client hello without resume support");
        xtlsitemresult found = xrtTlsExtensionsFind(hello.Extensions, XTLS_EXTENSION_POST_HANDSHAKE_AUTH, &extension);
        testRequire(mode == 2 ? found == XTLS_ITEM_VALUE && !extension.Data.Size : found == XTLS_ITEM_DONE,
            "only explicit post-handshake opt-in emits the empty extension");
        xrtTlsSessionDestroy(session);
    }
    xrtTlsIdentityRelease(identity); xrtTlsVerifierRelease(verifier); xrtX509StoreFree(store);
    puts("[PASS] TLS client authentication without resumption");
    return 0;
}
