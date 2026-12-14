#include "../internal/xrt_tls_client.h"
#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
#include "../internal/xrt_tls_client_auth.h"
#endif



#if defined(XRT_FEATURE_TLS_CLIENT)

#define XTLS_CLIENT_SHARED_MAX_SIZE 56u
#define XTLS_CLIENT_KEY_MAX_SIZE 32u
#define XTLS_CLIENT_IV_MAX_SIZE 12u



/* ServerHello 临时结果只在全部验证和派生成功后提交到会话。 */
typedef struct xtlsclientserverstate {
	xtlstranscript Transcript;
	xtlscipher Cipher;
	xcryptohash Hash;
	bool Resumed;
	size_t HashSize;
	size_t KeySize;
	size_t IvSize;
	uint8 HandshakeSecret[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 ClientTraffic[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 ServerTraffic[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 ReadKey[XTLS_CLIENT_KEY_MAX_SIZE];
	uint8 ReadIv[XTLS_CLIENT_IV_MAX_SIZE];
	uint8 WriteKey[XTLS_CLIENT_KEY_MAX_SIZE];
	uint8 WriteIv[XTLS_CLIENT_IV_MAX_SIZE];
} xtlsclientserverstate;



/* Finished 临时状态在客户端响应成功排队前不修改会话 epoch。 */
typedef struct xtlsclientfinishedstate {
	xtlstranscript Transcript;
	xtlsrecordkey ReadKey;
	xtlsrecordkey WriteKey;
	uint8 ClientTraffic[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 ServerTraffic[XTLS_CLIENT_SECRET_MAX_SIZE];
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		uint8 ResumptionMaster[XTLS_CLIENT_SECRET_MAX_SIZE];
	#endif
	uint8 Message[XTLS_HANDSHAKE_HEADER_SIZE + XTLS_CLIENT_SECRET_MAX_SIZE
		#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)
			+ XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE
		#endif
	];
	size_t MessageSize;
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		bytes AuthMessage;
		size_t AuthCapacity;
	#endif
} xtlsclientfinishedstate;



/* 把当前客户端会话推进到失败终态，同时保留已经设置的根错误。 */
static xtlsresult __xrtTlsClientFailed(xtlssession* pSession)
{
	return __xrtTlsSessionFail(pSession);
}



/* 设置客户端协议错误并进入失败终态。 */
xtlsresult __xrtTlsClientProtocol(
	xtlssession* pSession,
	xtlserror Code,
	cstr sOperation,
	cstr sMessage
)
{
	(void)__xrtTlsClientError(
		XERR_PROTOCOL, Code, sOperation, sMessage
	);
	return __xrtTlsClientFailed(pSession);
}



/* 检查服务端选择是否确实存在于线路 offer 中。 */
bool __xrtTlsClientOffered(
	const uint16* pValues,
	size_t iCount,
	uint16 iValue
)
{
	for ( size_t i = 0; i < iCount; i++ ) {
		if ( pValues[i] == iValue ) {
			return true;
		}
	}
	return false;
}



/* 根据发送队列和是否缺少输入发布精确等待方向。 */
bool __xrtTlsClientWait(
	xtlssession* pSession,
	bool bInput
)
{
	uint32 iWait = XTLS_WAIT_NONE;

	if ( bInput && !pSession->CloseReceived && !pSession->TransportEof ) {
		iWait |= XTLS_WAIT_INPUT;
	}
	if ( xrtTlsSessionSendSize(pSession) != 0 ) {
		iWait |= XTLS_WAIT_OUTPUT;
	}
	return __xrtTlsSessionSetWait(pSession, iWait);
}



/* 明文队列达到硬上限时等待应用消费，同时保留待发密文方向。 */
static bool __xrtTlsClientApplicationWait(xtlssession* pSession)
{
	uint32 iWait = XTLS_WAIT_APPLICATION;

	if ( xrtTlsSessionSendSize(pSession) != 0 ) {
		iWait |= XTLS_WAIT_OUTPUT;
	}
	return __xrtTlsSessionSetWait(pSession, iWait);
}



/* 当前实现到达尚未落地的后续握手步骤时暂停并保留线路后缀。 */
static bool __xrtTlsClientPaused(const xtlsclientstate* pState)
{
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)
		(void)pState;
		return false;
	#else
		return pState->Step == XTLS_CLIENT_WAIT_CERTIFICATE;
	#endif
}



/* 校验普通 TLS 1.3 ServerHello 的选择和扩展集合。 */
static bool __xrtTlsClientServerHello(
	const xtlsclientstate* pState,
	const xtlsserverhello* pHello,
	const xtlscipherinfo** ppCipher,
	xtlskeyshare* pShare,
	bool* pResumed
)
{
	xtlsextensioncursor Cursor;
	xtlsextension Extension;
	xtlsitemresult Result;
	const xtlscipherinfo* pCipher;
	bool bVersion = false;
	bool bShare = false;
	bool bResumed = false;

	*ppCipher = NULL;
	memset(pShare, 0, sizeof(*pShare));
	*pResumed = false;
	if ( pHello->Retry ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
			"process-server-hello",
			"TLS client expected a normal ServerHello"
		);
	}
	if ( (pHello->SessionId.Size != sizeof(pState->SessionId)) ||
		(memcmp(
			pHello->SessionId.Data, pState->SessionId,
			sizeof(pState->SessionId)
		) != 0) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
			"process-server-hello",
			"TLS ServerHello did not echo the client session identifier"
		);
	}
	if ( !__xrtTlsClientOffered(
		pState->Ciphers, pState->CipherCount, pHello->CipherSuite
	) || (pState->RetrySeen &&
		(pHello->CipherSuite != (uint16)pState->Cipher)) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CIPHER,
			"process-server-hello",
			"TLS server selected a cipher that the client did not offer"
		);
	}
	pCipher = xrtTlsCipherInfo((xtlscipher)pHello->CipherSuite);
	if ( (pCipher == NULL) || (pCipher->Version != XTLS_VERSION_13) ||
		(pCipher->HashSize > pState->SecretCapacity) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CIPHER,
			"process-server-hello",
			"TLS server selected an unusable TLS 1.3 cipher"
		);
	}
	if ( !xrtTlsExtensionsInit(&Cursor, pHello->Extensions) ) {
		return false;
	}
	while ( (Result = xrtTlsExtensionsRead(
		&Cursor, &Extension
	)) == XTLS_ITEM_VALUE ) {
		if ( Extension.Type == XTLS_EXTENSION_SUPPORTED_VERSIONS ) {
			uint16 iVersion;

			if ( !xrtTlsServerVersion(Extension.Data, &iVersion) ) {
				return false;
			}
			if ( iVersion != XTLS_VERSION_13 ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_VERSION,
					"process-server-hello",
					"TLS server selected a version that the client did not offer"
				);
			}
			bVersion = true;
		} else if ( Extension.Type == XTLS_EXTENSION_KEY_SHARE ) {
			if ( !xrtTlsServerKeyShare(Extension.Data, pShare) ) {
				return false;
			}
			if ( pShare->Group != pState->Group ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_KEY_EXCHANGE,
					"process-server-hello",
					"TLS server selected a key share that the client did not send"
				);
			}
			bShare = true;
		#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		} else if ( Extension.Type == XTLS_EXTENSION_PRE_SHARED_KEY ) {
			xtlsresumeinfo Resume;
			const xtlscipherinfo* pResumeCipher;
			uint16 iSelected;

			if ( (pState->OfferResume == NULL) ||
				!xrtTlsServerPsk(Extension.Data, &iSelected) ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
					"process-server-hello",
					"TLS server selected a PSK that the client did not offer"
				);
			}
			if ( iSelected != 0 ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_NEGOTIATION,
					"process-server-hello",
					"TLS server selected an unknown PSK identity"
				);
			}
			if ( !__xrtTlsResumeInfo(pState->OfferResume, &Resume) ) {
				return false;
			}
			pResumeCipher = xrtTlsCipherInfo(Resume.Cipher);
			if ( (pResumeCipher == NULL) ||
				(pResumeCipher->Hash != pCipher->Hash) ||
				(Resume.Secret.Size != pCipher->HashSize) ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_CIPHER,
					"process-server-hello",
					"TLS server selected a cipher with the wrong PSK hash"
				);
			}
			bResumed = true;
		#endif
		} else {
			return __xrtTlsClientError(
				XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
				"process-server-hello",
				"TLS ServerHello contains an extension not offered for this message"
			);
		}
	}
	if ( Result == XTLS_ITEM_ERROR ) {
		return false;
	}
	if ( !bVersion || !bShare ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
			"process-server-hello",
			"TLS ServerHello is missing supported_versions or key_share"
		);
	}
	*ppCipher = pCipher;
	*pResumed = bResumed;
	return true;
}



/* 严格验证一次 HelloRetryRequest 并发布选择的组、套件和 cookie。 */
static bool __xrtTlsClientRetryHello(
	const xtlsclientstate* pState,
	const xtlsserverhello* pHello,
	const xtlscipherinfo** ppCipher,
	uint16* pGroup,
	xbytesview* pCookie
)
{
	xtlsextensioncursor Cursor;
	xtlsextension Extension;
	xtlsitemresult Result;
	const xtlscipherinfo* pCipher;
	bool bVersion = false;
	bool bGroup = false;

	*ppCipher = NULL;
	*pGroup = 0;
	memset(pCookie, 0, sizeof(*pCookie));
	if ( !pHello->Retry || pState->RetrySeen ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
			"process-hello-retry-request",
			"TLS peer sent an invalid or repeated HelloRetryRequest"
		);
	}
	if ( (pHello->SessionId.Size != sizeof(pState->SessionId)) ||
		(memcmp(
			pHello->SessionId.Data, pState->SessionId,
			sizeof(pState->SessionId)
		) != 0) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
			"process-hello-retry-request",
			"TLS HelloRetryRequest did not echo the session identifier"
		);
	}
	if ( !__xrtTlsClientOffered(
		pState->Ciphers, pState->CipherCount, pHello->CipherSuite
	) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CIPHER,
			"process-hello-retry-request",
			"TLS HelloRetryRequest selected an unoffered cipher"
		);
	}
	pCipher = xrtTlsCipherInfo((xtlscipher)pHello->CipherSuite);
	if ( (pCipher == NULL) || (pCipher->Version != XTLS_VERSION_13) ||
		(pCipher->HashSize > pState->SecretCapacity) ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CIPHER,
			"process-hello-retry-request",
			"TLS HelloRetryRequest selected an unusable cipher"
		);
	}
	if ( !xrtTlsExtensionsInit(&Cursor, pHello->Extensions) ) {
		return false;
	}
	while ( (Result = xrtTlsExtensionsRead(
		&Cursor, &Extension
	)) == XTLS_ITEM_VALUE ) {
		if ( Extension.Type == XTLS_EXTENSION_SUPPORTED_VERSIONS ) {
			uint16 iVersion;

			if ( !xrtTlsServerVersion(Extension.Data, &iVersion) ||
				(iVersion != XTLS_VERSION_13) ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_VERSION,
					"process-hello-retry-request",
					"TLS HelloRetryRequest did not select TLS 1.3"
				);
			}
			bVersion = true;
		} else if ( Extension.Type == XTLS_EXTENSION_KEY_SHARE ) {
			uint16 iGroup;

			if ( !xrtTlsRetryGroup(Extension.Data, &iGroup) ) {
				return false;
			}
			if ( !__xrtTlsClientOffered(
				pState->Groups, pState->GroupCount, iGroup
			) || (iGroup == pState->Group) ||
				!xrtTlsGroupAvailable(iGroup) ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_KEY_EXCHANGE,
					"process-hello-retry-request",
					"TLS HelloRetryRequest selected an invalid retry group"
				);
			}
			*pGroup = iGroup;
			bGroup = true;
		} else if ( Extension.Type == XTLS_EXTENSION_COOKIE ) {
			if ( !xrtTlsRetryCookie(Extension.Data, pCookie) ) {
				return false;
			}
		} else {
			return __xrtTlsClientError(
				XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
				"process-hello-retry-request",
				"TLS HelloRetryRequest contains a forbidden extension"
			);
		}
	}
	if ( (Result != XTLS_ITEM_DONE) || !bVersion || !bGroup ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
			"process-hello-retry-request",
			"TLS HelloRetryRequest is missing a required extension"
		);
	}
	*ppCipher = pCipher;
	return true;
}



/* 提交 HRR transcript，生成新密钥共享并排队第二个 ClientHello。 */
static xtlsresult __xrtTlsClientRetryHelloCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage,
	const xtlsserverhello* pHello
)
{
	const xtlscipherinfo* pCipher;
	xtlstranscript Next;
	xbytesview Cookie;
	xbytesview Encoded;
	uint16 iGroup;
	bool bCommitted = false;

	memset(&Next, 0, sizeof(Next));
	if ( !__xrtTlsClientRetryHello(
		pState, pHello, &pCipher, &iGroup, &Cookie
	) ) {
		goto cleanup;
	}
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptInit(
		&Next, __xrtTlsHash(pCipher->Hash)
	) || !__xrtTlsTranscriptUpdate(
		&Next,
		(xbytesview) { pState->ClientHello, pState->ClientHelloSize }
	) || !__xrtTlsTranscriptRetry(&Next) ||
		!__xrtTlsTranscriptUpdate(&Next, Encoded) ) {
		goto cleanup;
	}
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next;
	memset(&Next, 0, sizeof(Next));
	pState->Cipher = pCipher->Cipher;
	pState->Group = iGroup;
	pState->RetrySeen = true;
	if ( !__xrtTlsClientHelloQueue(
		pSession, pState, Cookie, true
	) ) {
		goto cleanup;
	}
	bCommitted = __xrtTlsClientWait(pSession, true);

cleanup:
	__xrtTlsTranscriptClear(&Next);
	return bCommitted ? XTLS_OK : __xrtTlsClientFailed(pSession);
}



/* 生成 TLS 1.3 空 transcript 摘要。 */
static bool __xrtTlsClientEmptyHash(
	xcryptohash Hash,
	void* pDigest,
	size_t iHashSize
)
{
	xtlstranscript Empty;
	bool bResult;

	memset(&Empty, 0, sizeof(Empty));
	bResult = __xrtTlsTranscriptInit(&Empty, Hash) &&
		__xrtTlsTranscriptDigest(&Empty, pDigest, iHashSize);
	__xrtTlsTranscriptClear(&Empty);
	return bResult;
}



/* 从 ClientHello、ServerHello 和 ECDHE 共享秘密派生握手 epoch。 */
static bool __xrtTlsClientServerKeys(
	const xtlsclientstate* pState,
	const xtlscipherinfo* pCipher,
	const xtlskeyshare* pShare,
	bool bResumed,
	xbytesview ServerHello,
	xtlsclientserverstate* pNext
)
{
	const xtlsgroupinfo* pGroup = xrtTlsGroupInfo(pState->Group);
	uint8 Shared[XTLS_CLIENT_SHARED_MAX_SIZE];
	uint8 Zero[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 EmptyHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 HandshakeHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Early[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Derived[XTLS_CLIENT_SECRET_MAX_SIZE];
	xbytesview Empty = { NULL, 0 };
	xbytesview Psk;
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		xtlsresumeinfo Resume;
	#endif
	bool bResult = false;

	memset(pNext, 0, sizeof(*pNext));
	memset(Shared, 0, sizeof(Shared));
	memset(Zero, 0, sizeof(Zero));
	memset(EmptyHash, 0, sizeof(EmptyHash));
	memset(HandshakeHash, 0, sizeof(HandshakeHash));
	memset(Early, 0, sizeof(Early));
	memset(Derived, 0, sizeof(Derived));
	if ( (pGroup == NULL) ||
		(pGroup->SharedSize > sizeof(Shared)) ||
		(pCipher->HashSize > sizeof(Zero)) ||
		(pCipher->KeySize > sizeof(pNext->ReadKey)) ||
		(pCipher->IvSize > sizeof(pNext->ReadIv)) ) {
		(void)__xrtTlsClientError(
			XERR_UNSUPPORTED, XTLS_ERROR_KEY_DERIVATION,
			"derive-server-hello-keys",
			"TLS client key material exceeds the current role capacity"
		);
		goto cleanup;
	}
	pNext->Cipher = pCipher->Cipher;
	pNext->Hash = __xrtTlsHash(pCipher->Hash);
	pNext->HashSize = pCipher->HashSize;
	pNext->KeySize = pCipher->KeySize;
	pNext->IvSize = pCipher->IvSize;
	pNext->Resumed = bResumed;
	Psk = (xbytesview) { Zero, pNext->HashSize };
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if ( bResumed ) {
			if ( (pState->OfferResume == NULL) ||
				!__xrtTlsResumeInfo(pState->OfferResume, &Resume) ||
				(Resume.Secret.Size != pNext->HashSize) ) {
				(void)__xrtTlsClientError(
					XERR_STATE, XTLS_ERROR_KEY_DERIVATION,
					"derive-server-hello-keys",
					"TLS client resume secret is unavailable"
				);
				goto cleanup;
			}
			Psk = Resume.Secret;
		}
	#else
		(void)bResumed;
	#endif
	if ( pState->RetrySeen ) {
		if ( !pState->Transcript.Ready ||
			(pState->Transcript.Hash != pNext->Hash) ) {
			(void)__xrtTlsClientError(
				XERR_STATE, XTLS_ERROR_TRANSCRIPT,
				"derive-server-hello-keys",
				"TLS retry transcript is unavailable"
			);
			goto cleanup;
		}
		pNext->Transcript = pState->Transcript;
	} else if ( !__xrtTlsTranscriptInit(
		&pNext->Transcript, pNext->Hash
	) ) {
		goto cleanup;
	}
	if ( !__xrtTlsTranscriptUpdate(
			&pNext->Transcript,
			(xbytesview) { pState->ClientHello, pState->ClientHelloSize }
		) || !__xrtTlsTranscriptUpdate(
			&pNext->Transcript, ServerHello
		) || !__xrtTlsTranscriptDigest(
			&pNext->Transcript, HandshakeHash, pNext->HashSize
		) || !__xrtTlsClientEmptyHash(
			pNext->Hash, EmptyHash, pNext->HashSize
		) || !xrtTlsKeyShareDerive(
			pState->Group,
			(xbytesview) { pState->PrivateKey, pState->PrivateKeySize },
			pShare->Key, Shared, sizeof(Shared)
		) || !__xrtTls13Extract(
			pNext->Hash, Empty, Psk,
			Early, pNext->HashSize
		) || !__xrtTls13DeriveSecret(
			pNext->Hash, (xbytesview) { Early, pNext->HashSize },
			XRT_STR_LITERAL("derived"),
			(xbytesview) { EmptyHash, pNext->HashSize },
			Derived, pNext->HashSize
		) || !__xrtTls13Extract(
			pNext->Hash,
			(xbytesview) { Derived, pNext->HashSize },
			(xbytesview) { Shared, pGroup->SharedSize },
			pNext->HandshakeSecret, pNext->HashSize
		) || !__xrtTls13DeriveSecret(
			pNext->Hash,
			(xbytesview) { pNext->HandshakeSecret, pNext->HashSize },
			XRT_STR_LITERAL("c hs traffic"),
			(xbytesview) { HandshakeHash, pNext->HashSize },
			pNext->ClientTraffic, pNext->HashSize
		) || !__xrtTls13DeriveSecret(
			pNext->Hash,
			(xbytesview) { pNext->HandshakeSecret, pNext->HashSize },
			XRT_STR_LITERAL("s hs traffic"),
			(xbytesview) { HandshakeHash, pNext->HashSize },
			pNext->ServerTraffic, pNext->HashSize
		) || !__xrtTls13ExpandLabel(
			pNext->Hash,
			(xbytesview) { pNext->ServerTraffic, pNext->HashSize },
			XRT_STR_LITERAL("key"), Empty,
			pNext->ReadKey, pNext->KeySize
		) || !__xrtTls13ExpandLabel(
			pNext->Hash,
			(xbytesview) { pNext->ServerTraffic, pNext->HashSize },
			XRT_STR_LITERAL("iv"), Empty,
			pNext->ReadIv, pNext->IvSize
		) || !__xrtTls13ExpandLabel(
			pNext->Hash,
			(xbytesview) { pNext->ClientTraffic, pNext->HashSize },
			XRT_STR_LITERAL("key"), Empty,
			pNext->WriteKey, pNext->KeySize
		) || !__xrtTls13ExpandLabel(
			pNext->Hash,
			(xbytesview) { pNext->ClientTraffic, pNext->HashSize },
			XRT_STR_LITERAL("iv"), Empty,
			pNext->WriteIv, pNext->IvSize
		) ) {
		goto cleanup;
	}
	bResult = true;

cleanup:
	xrtSecureZero(Derived, sizeof(Derived));
	xrtSecureZero(Early, sizeof(Early));
	xrtSecureZero(HandshakeHash, sizeof(HandshakeHash));
	xrtSecureZero(EmptyHash, sizeof(EmptyHash));
	xrtSecureZero(Zero, sizeof(Zero));
	xrtSecureZero(Shared, sizeof(Shared));
	if ( !bResult ) {
		__xrtTlsTranscriptClear(&pNext->Transcript);
		xrtSecureZero(pNext, sizeof(*pNext));
	}
	return bResult;
}



/* 验证并提交一条普通 TLS 1.3 ServerHello。 */
static xtlsresult __xrtTlsClient13ServerHelloCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage,
	const xtlsserverhello* pHello
)
{
	xtlskeyshare Share;
	const xtlscipherinfo* pCipher;
	xtlsclientserverstate Next;
	xbytesview Encoded;
	bool bResumed;
	bool bCommitted = false;
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		xtlsclientpeer* pResumePeer = NULL;
	#endif

	memset(&Next, 0, sizeof(Next));
	if ( !__xrtTlsClientServerHello(
			pState, pHello, &pCipher, &Share, &bResumed
		) ) {
		goto cleanup;
	}
	if ( pState->ResumeOnly && !bResumed ) {
		(void)__xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_RESUME,
			"process-server-hello",
			"TLS server rejected the required resume object"
		);
		goto cleanup;
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if (bResumed) {
			pResumePeer = __xrtTlsResumePeer(pState->OfferResume);
			if (pState->Verifier &&
				(xrtTlsVerifierFlagsV1(pState->Verifier) & XTLS_VERIFY_RESUME_PEER_V1)) {
				if (!pResumePeer || !xrtTlsVerifierVerify(pState->Verifier,
					XTLS_SERVER, (xstrview){(cstr)pState->ServerName.Data, pState->ServerName.Size},
					pResumePeer->Certificates, pResumePeer->CertificateCount)) {
					if (!xrtGetError()) (void)__xrtTlsClientError(XERR_STATE, XTLS_ERROR_RESUME,
						"process-server-hello", "TLS resume peer certificate chain is missing");
					pResumePeer = NULL;
					goto cleanup;
				}
			}
			if (pResumePeer) {
				pResumePeer = __xrtTlsClientPeerRetain(pResumePeer);
				if (!pResumePeer) goto cleanup;
			}
		}
	#endif
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsClientServerKeys(
		pState, pCipher, &Share, bResumed, Encoded, &Next
	) ) {
		goto cleanup;
	}
	if ( !__xrtTlsSessionNegotiated(
		pSession, XTLS_VERSION_13, Next.Cipher
	) || !__xrtTlsSessionKeys(
		pSession, XTLS_VERSION_13, Next.Cipher,
		(xbytesview) { Next.ReadKey, Next.KeySize },
		(xbytesview) { Next.ReadIv, Next.IvSize },
		(xbytesview) { Next.WriteKey, Next.KeySize },
		(xbytesview) { Next.WriteIv, Next.IvSize }
	) ) {
		goto cleanup;
	}
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next.Transcript;
	memset(&Next.Transcript, 0, sizeof(Next.Transcript));
	memcpy(
		pState->HandshakeSecret, Next.HandshakeSecret, Next.HashSize
	);
	memcpy(
		pState->ClientHandshakeTraffic,
		Next.ClientTraffic, Next.HashSize
	);
	memcpy(
		pState->ServerHandshakeTraffic,
		Next.ServerTraffic, Next.HashSize
	);
	pState->HashSize = Next.HashSize;
	pState->Cipher = Next.Cipher;
	pState->Version = XTLS_VERSION_13;
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		pState->Resumed = Next.Resumed;
		pState->Peer = pResumePeer;
		pResumePeer = NULL;
	#endif
	pState->Step = XTLS_CLIENT_WAIT_ENCRYPTED_EXTENSIONS;
	xrtSecureZero(pState->PrivateKey, pState->PrivateKeySize);
	bCommitted = __xrtTlsClientWait(pSession, true);

cleanup:
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		__xrtTlsClientPeerRelease(pResumePeer);
	#endif
	__xrtTlsTranscriptClear(&Next.Transcript);
	xrtSecureZero(&Next, sizeof(Next));
	return bCommitted ? XTLS_OK : __xrtTlsClientFailed(pSession);
}



/* 只解析一次 ServerHello，再按线路版本分派到对应角色状态机。 */
static xtlsresult __xrtTlsClientServerHelloCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlsserverhello Hello;
	xtlsextension Extension;
	xtlsitemresult Result;
	uint16 iVersion;

	if ( !xrtTlsServerHelloParse(pMessage->Body, &Hello) ) {
		return __xrtTlsClientFailed(pSession);
	}
	Result = xrtTlsExtensionsFind(
		Hello.Extensions, XTLS_EXTENSION_SUPPORTED_VERSIONS, &Extension
	);
	if ( Result == XTLS_ITEM_ERROR ) {
		return __xrtTlsClientFailed(pSession);
	}
	if ( Result == XTLS_ITEM_VALUE ) {
		if ( !xrtTlsServerVersion(Extension.Data, &iVersion) ) {
			return __xrtTlsClientFailed(pSession);
		}
	} else {
		iVersion = Hello.LegacyVersion;
	}
	if ( Hello.Retry ) {
		if ( (iVersion != XTLS_VERSION_13) || !pState->Offer13 ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_VERSION,
				"process-hello-retry-request",
				"TLS HelloRetryRequest did not select an offered TLS version"
			);
		}
		return __xrtTlsClientRetryHelloCommit(
			pSession, pState, pMessage, &Hello
		);
	}
	if ( (iVersion == XTLS_VERSION_13) && pState->Offer13 ) {
		return __xrtTlsClient13ServerHelloCommit(
			pSession, pState, pMessage, &Hello
		);
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES_WRITE)
		if ( (iVersion == XTLS_VERSION_12) && pState->Offer12 &&
			!pState->ResumeOnly ) {
			return __xrtTlsClient12ServerHello(
				pSession, pState, pMessage, &Hello
			);
		}
	#endif
	return __xrtTlsClientProtocol(
		pSession, XTLS_ERROR_VERSION, "process-server-hello",
		"TLS server selected a version that the client did not offer"
	);
}



/* 在客户端实际发送的 ALPN 列表中查找服务端选择。 */
bool __xrtTlsClientProtocolSelect(
	const xtlsclientstate* pState,
	xbytesview Selected,
	xbytesview* pProtocol,
	cstr sOperation
)
{
	for ( size_t i = 0; i < pState->ProtocolCount; i++ ) {
		const xbytesview* pCurrent = &pState->Protocols[i];

		if ( (pCurrent->Size == Selected.Size) &&
			(memcmp(pCurrent->Data, Selected.Data, Selected.Size) == 0) ) {
			*pProtocol = *pCurrent;
			return true;
		}
	}
	return __xrtTlsClientError(
		XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
		sOperation,
		"TLS server selected an ALPN protocol that the client did not offer"
	);
}



/* 校验 EncryptedExtensions 只包含实际请求且允许位于此消息的扩展。 */
static bool __xrtTlsClientEncryptedExtensions(
	const xtlsclientstate* pState,
	const xtlshandshake* pMessage,
	xbytesview* pProtocol
)
{
	static const uint16 Allowed[] = {
		XTLS_EXTENSION_SERVER_NAME,
		XTLS_EXTENSION_SUPPORTED_GROUPS,
		XTLS_EXTENSION_ALPN
	};
	xtlsextensioncursor Cursor;
	xtlsextension Extension;
	xtlsitemresult Result;
	xbytesview Extensions;

	memset(pProtocol, 0, sizeof(*pProtocol));
	if ( !xrtTlsEncryptedExtensionsParse(
		pMessage->Body, &Extensions
	) || !xrtTlsExtensionsInit(&Cursor, Extensions) ) {
		return false;
	}
	while ( (Result = xrtTlsExtensionsRead(
		&Cursor, &Extension
	)) == XTLS_ITEM_VALUE ) {
		if ( !__xrtTlsClientOffered(
			Allowed, sizeof(Allowed) / sizeof(Allowed[0]),
			Extension.Type
		) ) {
			return __xrtTlsClientError(
				XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
				"process-encrypted-extensions",
				"TLS EncryptedExtensions contains an extension not allowed here"
			);
		}
		if ( Extension.Type == XTLS_EXTENSION_SERVER_NAME ) {
			if ( pState->SniName.Size == 0 ) {
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
					"process-encrypted-extensions",
					"TLS server acknowledged a server name that was not offered"
				);
			}
		} else if ( Extension.Type == XTLS_EXTENSION_ALPN ) {
			xbytesview Selected;

			if ( (pState->ProtocolCount == 0) ||
				!xrtTlsProtocolSelected(Extension.Data, &Selected) ||
				!__xrtTlsClientProtocolSelect(
					pState, Selected, pProtocol,
					"process-encrypted-extensions"
				) ) {
				return false;
			}
		}
	}
	return Result == XTLS_ITEM_DONE;
}



/* 验证并提交 TLS 1.3 EncryptedExtensions 和稳定 ALPN 选择。 */
static xtlsresult __xrtTlsClientEncryptedExtensionsCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlstranscript Next = pState->Transcript;
	xbytesview Protocol;
	xbytesview Encoded;

	if ( !__xrtTlsClientEncryptedExtensions(
		pState, pMessage, &Protocol
	) ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if ( pState->Resumed ) {
			xtlsresumeinfo Resume;

			if ( !__xrtTlsResumeInfo(pState->OfferResume, &Resume) ||
				(Protocol.Size != Resume.Protocol.Size) ||
				((Protocol.Size != 0) &&
				 (memcmp(
					Protocol.Data, Resume.Protocol.Data, Protocol.Size
				 ) != 0)) ) {
				(void)__xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_NEGOTIATION,
					"process-encrypted-extensions",
					"TLS resumed connection changed its bound ALPN protocol"
				);
				__xrtTlsTranscriptClear(&Next);
				return __xrtTlsClientFailed(pSession);
			}
		}
	#endif
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptUpdate(&Next, Encoded) ||
		((Protocol.Size != 0) &&
		 !__xrtTlsSessionSetProtocol(pSession, Protocol)) ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next;
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		pState->Step = pState->Resumed ?
			XTLS_CLIENT_WAIT_FINISHED : XTLS_CLIENT_WAIT_CERTIFICATE;
	#else
		pState->Step = XTLS_CLIENT_WAIT_CERTIFICATE;
	#endif
	return XTLS_OK;
}



#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)

/* A missing mandatory signature_algorithms has its own TLS 1.3 alert.
 * Inspect only structurally consistent fields, and preserve the codec error.
 * This extra inspection runs on failed requests, not on successful handshakes. */
static xtlsalert __xrtTlsClientRequestParseAlert(xbytesview Body)
{
	xerror* pRoot = xrtTakeError();
	xtlsalert Alert = XTLS_ALERT_DECODE_ERROR;

	if ( Body.Size >= 3u ) {
		size_t iOffset = 1u + Body.Data[0];

		if ( (iOffset <= Body.Size - 2u) &&
			(__xrtTlsRead16(Body.Data + iOffset) == Body.Size - iOffset - 2u) ) {
			xtlsextension Extension;

			if ( xrtTlsExtensionsFind((xbytesview) {
				Body.Data + iOffset + 2u, Body.Size - iOffset - 2u
			}, XTLS_EXTENSION_SIGNATURE_ALGORITHMS, &Extension) == XTLS_ITEM_DONE ) {
				Alert = XTLS_ALERT_MISSING_EXTENSION;
			}
		}
	}
	xrtErrorFree(xrtTakeError());
	if ( pRoot != NULL ) {
		__xrtErrorSetOwned(pRoot);
	}
	return Alert;
}



/* Unknown CertificateRequest extensions are ignored (RFC 8446 section 4.2).
 * Known extensions confined to other handshake messages must still fail. */
static bool __xrtTlsClientRequestExtensions(xbytesview Extensions)
{
	xtlsextensioncursor Cursor;
	xtlsextension Extension;
	xtlsitemresult Result;

	if ( !xrtTlsExtensionsInit(&Cursor, Extensions) ) {
		return false;
	}
	while ( (Result = xrtTlsExtensionsRead(
		&Cursor, &Extension
	)) == XTLS_ITEM_VALUE ) {
		switch ( Extension.Type ) {
			case XTLS_EXTENSION_SERVER_NAME:
			case XTLS_EXTENSION_MAX_FRAGMENT_LENGTH:
			case XTLS_EXTENSION_SUPPORTED_GROUPS:
			case XTLS_EXTENSION_EC_POINT_FORMATS:
			case XTLS_EXTENSION_USE_SRTP:
			case XTLS_EXTENSION_HEARTBEAT:
			case XTLS_EXTENSION_ALPN:
			case XTLS_EXTENSION_CLIENT_CERTIFICATE_TYPE:
			case XTLS_EXTENSION_SERVER_CERTIFICATE_TYPE:
			case XTLS_EXTENSION_PADDING:
			case XTLS_EXTENSION_ENCRYPT_THEN_MAC:
			case XTLS_EXTENSION_EXTENDED_MASTER_SECRET:
			case XTLS_EXTENSION_RECORD_SIZE_LIMIT:
			case XTLS_EXTENSION_SESSION_TICKET:
			case XTLS_EXTENSION_PRE_SHARED_KEY:
			case XTLS_EXTENSION_EARLY_DATA:
			case XTLS_EXTENSION_SUPPORTED_VERSIONS:
			case XTLS_EXTENSION_COOKIE:
			case XTLS_EXTENSION_PSK_KEY_EXCHANGE_MODES:
			case XTLS_EXTENSION_POST_HANDSHAKE_AUTH:
			case XTLS_EXTENSION_KEY_SHARE:
			case XTLS_EXTENSION_RENEGOTIATION_INFO:
				return __xrtTlsClientError(
					XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
					"process-certificate-request",
					"TLS CertificateRequest contains an extension not allowed here"
				);
			default:
				break;
		}
	}
	return Result == XTLS_ITEM_DONE;
}



/* A client without an identity sends an empty Certificate, not an alert.
 * Keep only a flag: all request views belong to the handshake reader. */
xtlsresult __xrtTlsClientCertificateRequestCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlstranscript Next;
	xbytesview Encoded;

	if ( pState->CertificateRequested ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_HANDSHAKE,
			"process-certificate-request",
			"TLS server sent a duplicate CertificateRequest"
		);
	}
	if ( pState->Version == XTLS_VERSION_13 ) {
		xtls13certificaterequest Request;

		if ( !xrtTls13CertificateRequestParse(pMessage->Body, &Request) ) {
			return __xrtTlsSessionFailAlert(pSession,
				__xrtTlsClientRequestParseAlert(pMessage->Body));
		}
		if ( !__xrtTlsClientRequestExtensions(Request.Extensions) ) {
			return __xrtTlsSessionFailAlert(pSession, XTLS_ALERT_ILLEGAL_PARAMETER);
		}
		if ( Request.RequestContext.Size != 0 ) {
			(void)__xrtTlsClientError(
				XERR_PROTOCOL, XTLS_ERROR_CERTIFICATE,
				"process-certificate-request",
				"TLS initial CertificateRequest context must be empty"
			);
			return __xrtTlsSessionFailAlert(pSession, XTLS_ALERT_ILLEGAL_PARAMETER);
		}
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			if (!__xrtTlsClientAuthSelect13(pState, &Request))
				return __xrtTlsClientAuthFailure(pSession);
		#endif
	} else {
		xtls12certificaterequest Request;

		if ( !xrtTls12CertificateRequestParse(pMessage->Body, &Request) ) {
			return __xrtTlsSessionFailAlert(pSession, XTLS_ALERT_DECODE_ERROR);
		}
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			if (!__xrtTlsClientAuthSelect12(pState, &Request))
				return __xrtTlsClientAuthFailure(pSession);
		#endif
	}
	Next = pState->Transcript;
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptUpdate(&Next, Encoded)
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			|| !__xrtTlsClientAuthTranscriptAppend12(pState, Encoded)
		#endif
	) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next;
	pState->CertificateRequested = true;
	return XTLS_OK;
}



/* 使用当前 X.509 错误作为原因设置 TLS 客户端认证错误。 */
static bool __xrtTlsClientAuthCause(cstr sOperation, cstr sMessage)
{
	const xerror* pCause = xrtGetError();
	xerrkind Kind = pCause != NULL ? xrtErrorKind(pCause) : XERR_PROTOCOL;

	__xrtTlsErrorCause(
		Kind, XTLS_ERROR_VERIFY, sOperation,
		sMessage, SIZE_MAX, pCause
	);
	return false;
}



/* 统计 TLS 1.3 证书链的条目和 DER 总量，并拒绝未请求扩展。 */
static bool __xrtTlsClientCertificateMeasure(
	const xtlscertificatemessage* pCertificate,
	size_t* pCount,
	size_t* pBytes
)
{
	xtlscertificatecursor Cursor;
	xtlscertificateentry Entry;
	xtlsitemresult Result;
	size_t iCount = 0;
	size_t iBytes = 0;

	*pCount = 0;
	*pBytes = 0;
	if ( pCertificate->RequestContext.Size != 0 ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CERTIFICATE,
			"process-server-certificate",
			"TLS server Certificate request context is not empty"
		);
	}
	if ( !xrtTlsCertificateEntries(pCertificate, &Cursor) ) {
		return false;
	}
	while ( (Result = xrtTlsCertificatesRead(
		&Cursor, &Entry
	)) == XTLS_ITEM_VALUE ) {
		if ( Entry.Extensions.Size != 0 ) {
			return __xrtTlsClientError(
				XERR_PROTOCOL, XTLS_ERROR_EXTENSION,
				"process-server-certificate",
				"TLS server sent an unrequested Certificate extension"
			);
		}
		if ( (iCount == SIZE_MAX) ||
			(Entry.Data.Size > (SIZE_MAX - iBytes)) ) {
			return __xrtTlsClientError(
				XERR_RANGE, XTLS_ERROR_LIMIT,
				"process-server-certificate",
				"TLS server certificate chain size overflows"
			);
		}
		iCount++;
		iBytes += Entry.Data.Size;
	}
	if ( Result == XTLS_ITEM_ERROR ) {
		return false;
	}
	if ( iCount == 0 ) {
		return __xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CERTIFICATE,
			"process-server-certificate",
			"TLS server certificate chain is empty"
		);
	}
	*pCount = iCount;
	*pBytes = iBytes;
	return true;
}



/* One precise allocation, shared by sessions and tickets only when resumption
 * is enabled. Published certificate views never change. */
void __xrtTlsClientPeerRelease(xtlsclientpeer* pPeer)
{
	if (!pPeer) return;
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if (xrtRefRelease(&pPeer->RefCount) != 0) return;
	#endif
	xrtFree(pPeer);
}

#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
xtlsclientpeer* __xrtTlsClientPeerRetain(xtlsclientpeer* pPeer)
{
	if (!pPeer || xrtRefRetain(&pPeer->RefCount) < 0) {
		(void)__xrtTlsClientError(XERR_STATE, XTLS_ERROR_STATE,
			"retain-tls-client-peer", "TLS certificate owner reference is invalid");
		return NULL;
	}
	return pPeer;
}
#endif

xtlsclientpeer* __xrtTlsClientPeerAllocate(size_t iCount, size_t iBytes)
{
	const size_t iCertificateAlignment =
		XRT_INTERNAL_ALIGNOF(xx509cert);
	const size_t iHeader = sizeof(xtlsclientpeer) +
		((iCertificateAlignment -
			(sizeof(xtlsclientpeer) % iCertificateAlignment)) %
			iCertificateAlignment);
	size_t iCertificates;
	size_t iTotal;
	xtlsclientpeer* pPeer;
	if ( (iCount == 0) || (iCount > (SIZE_MAX / sizeof(xx509cert))) ) {
		(void)__xrtTlsClientError(
			XERR_RANGE, XTLS_ERROR_LIMIT,
			"process-server-certificate",
			"TLS server certificate view array overflows"
		);
		return NULL;
	}
	iCertificates = iCount * sizeof(xx509cert);
	if ( (iCertificates > (SIZE_MAX - iHeader)) ||
		(iBytes > (SIZE_MAX - iHeader - iCertificates)) ) {
		(void)__xrtTlsClientError(
			XERR_RANGE, XTLS_ERROR_LIMIT,
			"process-server-certificate",
			"TLS server certificate snapshot overflows"
		);
		return NULL;
	}
	iTotal = iHeader + iCertificates + iBytes;
	pPeer = (xtlsclientpeer*)xrtMalloc(iTotal);
	if ( pPeer == NULL ) {
		(void)__xrtTlsClientAuthCause(
			"process-server-certificate",
			"TLS server certificate snapshot allocation failed"
		);
		return NULL;
	}
	memset(pPeer, 0, iHeader + iCertificates);
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		pPeer->RefCount = 1;
	#endif
	pPeer->Certificates = (xx509cert*)((bytes)pPeer + iHeader);
	pPeer->CertificateCount = iCount;
	return pPeer;
}

/* 分配并深复制完整对端证书链，所有解析视图都指向稳定 DER。 */
static xtlsclientpeer* __xrtTlsClientCertificateCopy(
	const xtlscertificatemessage* pCertificate,
	size_t iCount,
	size_t iBytes
)
{
	xtlsclientpeer* pPeer = __xrtTlsClientPeerAllocate(iCount, iBytes);
	xtlscertificatecursor Cursor;
	xtlscertificateentry Entry;
	xtlsitemresult Result;
	bytes pData;
	size_t i = 0;
	if (!pPeer) return NULL;
	pData = (bytes)(pPeer->Certificates + iCount);
	if ( !xrtTlsCertificateEntries(pCertificate, &Cursor) ) {
		xrtFree(pPeer);
		return NULL;
	}
	while ( (Result = xrtTlsCertificatesRead(
		&Cursor, &Entry
	)) == XTLS_ITEM_VALUE ) {
		memcpy(pData, Entry.Data.Data, Entry.Data.Size);
		if ( !xrtX509Parse(
			pData, Entry.Data.Size, &pPeer->Certificates[i]
		) ) {
			xrtFree(pPeer);
			(void)__xrtTlsClientAuthCause(
				"process-server-certificate",
				"TLS server certificate DER parsing failed"
			);
			return NULL;
		}
		pData += Entry.Data.Size;
		i++;
	}
	if ( (Result != XTLS_ITEM_DONE) || (i != iCount) ) {
		xrtFree(pPeer);
		(void)__xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_CERTIFICATE,
			"process-server-certificate",
			"TLS server certificate chain changed during parsing"
		);
		return NULL;
	}
	if ( !xrtX509PublicKey(
		&pPeer->Certificates[0], &pPeer->PublicKey
	) ) {
		xrtFree(pPeer);
		(void)__xrtTlsClientAuthCause(
			"process-server-certificate",
			"TLS server certificate public key parsing failed"
		);
		return NULL;
	}
	return pPeer;
}



/* 验证并提交 TLS 1.3 服务端证书链。 */
xtlsresult __xrtTlsClientCertificateCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlscertificatemessage Certificate;
	xtlsclientpeer* pPeer;
	xtlstranscript Next = pState->Transcript;
	xbytesview Encoded;
	size_t iCount;
	size_t iBytes;

	if ( pState->Verifier == NULL ) {
		(void)__xrtTlsClientError(
			XERR_STATE, XTLS_ERROR_VERIFY,
			"process-server-certificate",
			"TLS client has no certificate verifier"
		);
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	if ( !xrtTlsCertificateParse(
		pState->Version, pMessage->Body, &Certificate
	) || !__xrtTlsClientCertificateMeasure(
		&Certificate, &iCount, &iBytes
	) ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	pPeer = __xrtTlsClientCertificateCopy(
		&Certificate, iCount, iBytes
	);
	if ( pPeer == NULL ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	if ( !xrtTlsVerifierVerify(
		pState->Verifier, XTLS_SERVER,
		(xstrview) {
			(const char*)pState->ServerName.Data,
			pState->ServerName.Size
		},
		pPeer->Certificates, pPeer->CertificateCount
	) ) {
		xrtFree(pPeer);
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptUpdate(&Next, Encoded) ) {
		xrtFree(pPeer);
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (!__xrtTlsClientAuthTranscriptAppend12(pState, Encoded)) {
			xrtFree(pPeer);
			__xrtTlsTranscriptClear(&Next);
			return __xrtTlsClientFailed(pSession);
		}
	#endif
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if ( !xrtSha256(
			pPeer->Certificates[0].Raw.Data,
			pPeer->Certificates[0].Raw.Size,
			pState->PeerIdentity
		) ) {
			xrtFree(pPeer);
			__xrtTlsTranscriptClear(&Next);
			return __xrtTlsClientFailed(pSession);
		}
	#endif
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next;
	pState->Peer = pPeer;
	pState->Step = pState->Version == XTLS_VERSION_13 ?
		XTLS_CLIENT_WAIT_CERTIFICATE_VERIFY :
		XTLS_CLIENT_WAIT_SERVER_KEY_EXCHANGE;
	return XTLS_OK;
}



/* 验证并提交 TLS 1.3 服务端 CertificateVerify。 */
static xtlsresult __xrtTlsClientCertificateVerifyCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlscertificateverify Verify;
	xtlstranscript Next = pState->Transcript;
	uint8 Digest[XTLS_CLIENT_SECRET_MAX_SIZE];
	xbytesview Encoded;
	bool bVerified;

	memset(Digest, 0, sizeof(Digest));
	if ( (pState->Peer == NULL) ||
		!xrtTlsCertificateVerifyParse(pMessage->Body, &Verify) ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	if ( !__xrtTlsClientOffered(
		pState->Signatures, pState->SignatureCount, Verify.Scheme
	) ) {
		(void)__xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_VERIFY,
			"process-server-certificate-verify",
			"TLS server used a signature scheme that was not offered"
		);
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	bVerified = __xrtTlsTranscriptDigest(
		&pState->Transcript, Digest, pState->HashSize
	) && xrtTls13CertificateVerifySignature(
		XTLS_SERVER, (xtlssignature)Verify.Scheme,
		(xbytesview) { Digest, pState->HashSize },
		Verify.Signature, &pState->Peer->PublicKey
	);
	xrtSecureZero(Digest, sizeof(Digest));
	if ( !bVerified ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptUpdate(&Next, Encoded) ) {
		__xrtTlsTranscriptClear(&Next);
		return __xrtTlsClientFailed(pSession);
	}
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next;
	pState->Step = XTLS_CLIENT_WAIT_FINISHED;
	return XTLS_OK;
}

#endif



#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
static size_t __xrtTlsClientAuthCapacity13(const xtlsclientstate* state, size_t context)
{
	const xtlsclientauthstate* auth = state->Auth;
	return xrtTlsHandshakeSize(state->HashSize) + context +
		(auth->Selected ? auth->Certificate13 + 8u + auth->SignatureCapacity :
		 XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE);
}
#endif

/* 检查发送硬上限是否足以原子排队客户端 Finished。 */
static xtlsresult __xrtTlsClientFinishedWritable(
	xtlssession* pSession,
	const xtlsclientstate* pState, size_t iContext
)
{
	const xtlslimits* pLimits = xrtTlsContextLimits(pSession->Context);
	size_t iMessage = xrtTlsHandshakeSize(pState->HashSize);
	size_t iRecord = 0;
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (pState->Auth && (iContext || pState->Auth->Selected)) {
			if (iContext && pLimits && iContext + (pState->Auth->Selected ?
				pState->Auth->Certificate13 : XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE) > pLimits->HandshakeLimit) {
				(void)__xrtTlsClientError(XERR_RANGE, XTLS_ERROR_LIMIT,
					"post-handshake-auth", "TLS Certificate with context exceeds the handshake limit");
				return XTLS_ERROR;
			}
			iMessage = __xrtTlsClientAuthCapacity13(pState, iContext);
			if (!__xrtTlsClientAuthRecordsSize13(&pSession->WriteKey, iMessage, &iRecord)) return XTLS_ERROR;
		} else
	#else
		(void)iContext;
	#endif
	{
		#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)
			if (pState->CertificateRequested) iMessage += XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE;
		#endif
		iRecord = __xrtTlsRecordSealSize(&pSession->WriteKey, iMessage, 0);
	}
	size_t iQueued = xrtTlsSessionSendSize(pSession);

	if ( (pLimits == NULL) || (iMessage == 0) || (iRecord == 0) ) {
		(void)__xrtTlsClientError(
			XERR_INTERNAL, XTLS_ERROR_INTERNAL,
			"process-server-finished",
			"TLS client Finished output state is invalid"
		);
		return XTLS_ERROR;
	}
	if ( iRecord > pLimits->SendLimit ) {
		(void)__xrtTlsClientError(
			XERR_RANGE, XTLS_ERROR_LIMIT,
			"process-server-finished",
			"TLS send limit cannot hold the mandatory client Finished"
		);
		return XTLS_ERROR;
	}
	if ( (iQueued > pLimits->SendLimit) ||
		(iRecord > (pLimits->SendLimit - iQueued)) ) {
		return XTLS_AGAIN;
	}
	return XTLS_OK;
}



/* Both handshake and application epochs use the same proof encoding. */
#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
static bool __xrtTlsClientProof13(const xtlsclientstate* state, xtlstranscript* transcript,
	xbytesview context, bytes data, size_t capacity, uint8* digest, size_t* size)
{
	const xtlsclientauthstate* auth = state->Auth;
	size_t certificate = context.Size + (auth->Selected ? auth->Certificate13 : XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE);
	if (!__xrtTlsClientAuthCertificateEncode(state, context, data, capacity) ||
		!__xrtTlsTranscriptUpdate(transcript, (xbytesview){ data, certificate }) ||
		!__xrtTlsTranscriptDigest(transcript, digest, state->HashSize)) return false;
	*size = certificate;
	if (!auth->Selected) return true;
	uint8 content[160];
	size_t contentSize = xrtTls13CertificateVerifyContentSize(XTLS_CLIENT, state->HashSize);
	size_t proof = 0;
	bool ok = contentSize && contentSize <= sizeof(content) &&
		xrtTls13CertificateVerifyContentEncode(XTLS_CLIENT,
			(xbytesview){ digest, state->HashSize }, content, sizeof(content)) &&
		__xrtTlsClientAuthVerifyEncode(state, (xbytesview){ content, contentSize },
			data + certificate, capacity - certificate, &proof);
	xrtSecureZero(content, sizeof(content));
	if (!ok || !__xrtTlsTranscriptUpdate(transcript, (xbytesview){ data + certificate, proof }) ||
		!__xrtTlsTranscriptDigest(transcript, digest, state->HashSize)) return false;
	*size += proof;
	return true;
}
#endif

static bool __xrtTlsClientEncodeFinished13(xcryptohash hash, size_t size,
	const uint8* traffic, const uint8* digest, bytes data, size_t capacity)
{
	uint8 key[XTLS_CLIENT_SECRET_MAX_SIZE], verify[XTLS_CLIENT_SECRET_MAX_SIZE];
	bool ok = __xrtTls13ExpandLabel(hash, (xbytesview){ traffic, size },
		XRT_STR_LITERAL("finished"), (xbytesview){ NULL, 0 }, key, size) &&
		__xrtTls13Finished(hash, (xbytesview){ key, size }, (xbytesview){ digest, size }, verify, size) &&
		xrtTlsHandshakeEncode(XTLS_HANDSHAKE_FINISHED, (xbytesview){ verify, size }, data, capacity);
	xrtSecureZero(key, sizeof(key));
	xrtSecureZero(verify, sizeof(verify));
	return ok;
}

/* 从服务端 Finished 原子派生客户端响应和应用数据 epoch。 */
static bool __xrtTlsClientFinishedPrepare(
	const xtlsclientstate* pState,
	const xtlshandshake* pMessage,
	xtlsclientfinishedstate* pNext
)
{
	const xtlscipherinfo* pCipher = xrtTlsCipherInfo(pState->Cipher);
	uint8 BeforeHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 ServerHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 EmptyHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 FinishedKey[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Expected[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Derived[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Master[XTLS_CLIENT_SECRET_MAX_SIZE];
	uint8 Zero[XTLS_CLIENT_SECRET_MAX_SIZE];
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		uint8 ClientHash[XTLS_CLIENT_SECRET_MAX_SIZE];
	#endif
	xbytesview VerifyData;
	xbytesview Encoded;
	xbytesview Empty = { NULL, 0 };
	xcryptohash Hash;
	size_t iCertificate = 0;
	bytes message_data = pNext->Message;
	size_t message_capacity = sizeof(pNext->Message);
	bool bResult = false;

	memset(pNext, 0, sizeof(*pNext));
	memset(BeforeHash, 0, sizeof(BeforeHash));
	memset(ServerHash, 0, sizeof(ServerHash));
	memset(EmptyHash, 0, sizeof(EmptyHash));
	memset(FinishedKey, 0, sizeof(FinishedKey));
	memset(Expected, 0, sizeof(Expected));
	memset(Derived, 0, sizeof(Derived));
	memset(Master, 0, sizeof(Master));
	memset(Zero, 0, sizeof(Zero));
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		memset(ClientHash, 0, sizeof(ClientHash));
	#endif
	if ( (pCipher == NULL) ||
		(pCipher->HashSize != pState->HashSize) ||
		(pCipher->KeySize > XTLS_CLIENT_KEY_MAX_SIZE) ||
		(pCipher->IvSize > XTLS_CLIENT_IV_MAX_SIZE) ) {
		(void)__xrtTlsClientError(
			XERR_INTERNAL, XTLS_ERROR_INTERNAL,
			"process-server-finished",
			"TLS client negotiated key schedule is inconsistent"
		);
		goto cleanup;
	}
	Hash = __xrtTlsHash(pCipher->Hash);
	if ( !xrtTlsFinishedParse(
		pMessage->Body, pState->HashSize, &VerifyData
	) || !__xrtTlsTranscriptDigest(
		&pState->Transcript, BeforeHash, pState->HashSize
	) || !__xrtTls13ExpandLabel(
		Hash,
		(xbytesview) {
			pState->ServerHandshakeTraffic, pState->HashSize
		}, XRT_STR_LITERAL("finished"), Empty,
		FinishedKey, pState->HashSize
	) || !__xrtTls13Finished(
		Hash, (xbytesview) { FinishedKey, pState->HashSize },
		(xbytesview) { BeforeHash, pState->HashSize },
		Expected, pState->HashSize
	) ) {
		goto cleanup;
	}
	if ( !xrtConstTimeEqual(
		Expected, VerifyData.Data, pState->HashSize
	) ) {
		(void)__xrtTlsClientError(
			XERR_PROTOCOL, XTLS_ERROR_VERIFY,
			"process-server-finished",
			"TLS server Finished verification failed"
		);
		goto cleanup;
	}

	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (!__xrtTlsClientAuthRequire(pState)) goto cleanup;
	#endif

	/* 应用 traffic secret 绑定包含服务端 Finished 的 transcript。 */
	pNext->Transcript = pState->Transcript;
	Encoded.Data = pMessage->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE;
	Encoded.Size = pMessage->EncodedSize;
	if ( !__xrtTlsTranscriptUpdate(
		&pNext->Transcript, Encoded
	) || !__xrtTlsTranscriptDigest(
		&pNext->Transcript, ServerHash, pState->HashSize
	) || !__xrtTlsClientEmptyHash(
		Hash, EmptyHash, pState->HashSize
	) || !__xrtTls13DeriveSecret(
		Hash,
		(xbytesview) { pState->HandshakeSecret, pState->HashSize },
		XRT_STR_LITERAL("derived"),
		(xbytesview) { EmptyHash, pState->HashSize },
		Derived, pState->HashSize
	) || !__xrtTls13Extract(
		Hash, (xbytesview) { Derived, pState->HashSize },
		(xbytesview) { Zero, pState->HashSize },
		Master, pState->HashSize
	) || !__xrtTls13DeriveSecret(
		Hash, (xbytesview) { Master, pState->HashSize },
		XRT_STR_LITERAL("c ap traffic"),
		(xbytesview) { ServerHash, pState->HashSize },
		pNext->ClientTraffic, pState->HashSize
	) || !__xrtTls13DeriveSecret(
		Hash, (xbytesview) { Master, pState->HashSize },
		XRT_STR_LITERAL("s ap traffic"),
		(xbytesview) { ServerHash, pState->HashSize },
		pNext->ServerTraffic, pState->HashSize
	) ) {
		goto cleanup;
	}

	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (pState->Auth && pState->Auth->Selected) {
			pNext->AuthCapacity = __xrtTlsClientAuthCapacity13(pState, 0);
			pNext->AuthMessage = (bytes)xrtMalloc(pNext->AuthCapacity);
			if (!pNext->AuthMessage) {
				(void)__xrtTlsClientCause("build-tls13-client-auth", "TLS client authentication plaintext allocation failed");
				goto cleanup;
			}
			message_data = pNext->AuthMessage;
			message_capacity = pNext->AuthCapacity;
			if (!__xrtTlsClientProof13(pState, &pNext->Transcript, Empty, message_data,
				message_capacity, ServerHash, &iCertificate)) goto cleanup;
		} else
	#endif
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)
		if ( pState->CertificateRequested ) {
			static const uint8 EmptyCertificate[] = { 0, 0, 0, 0 };

			iCertificate = XTLS_CLIENT_EMPTY_CERTIFICATE13_SIZE;
			if ( !xrtTlsHandshakeEncode(
				XTLS_HANDSHAKE_CERTIFICATE,
				(xbytesview) { EmptyCertificate, sizeof(EmptyCertificate) },
				message_data, message_capacity
			) || !__xrtTlsTranscriptUpdate(
				&pNext->Transcript,
				(xbytesview) { message_data, iCertificate }
			) || !__xrtTlsTranscriptDigest(
				&pNext->Transcript, ServerHash, pState->HashSize
			) ) {
				goto cleanup;
			}
		}
	#endif
	/* Finished covers the local Certificate and optional proof. Application secrets above
	 * remain bound to server Finished; the resumption secret below covers both. */
	if (!__xrtTlsClientEncodeFinished13(Hash, pState->HashSize, pState->ClientHandshakeTraffic,
		ServerHash, message_data + iCertificate, message_capacity - iCertificate)) goto cleanup;
	pNext->MessageSize = iCertificate + xrtTlsHandshakeSize(pState->HashSize);

	/* 两向应用 record key 全部就绪后才允许排队客户端 Finished。 */
	if ( !__xrtTls13RecordKey(
		pState->Cipher,
		(xbytesview) { pNext->ServerTraffic, pState->HashSize },
		&pNext->ReadKey
	) || !__xrtTls13RecordKey(
		pState->Cipher,
		(xbytesview) { pNext->ClientTraffic, pState->HashSize },
		&pNext->WriteKey
	) || !__xrtTlsTranscriptUpdate(
		&pNext->Transcript,
		(xbytesview) {
			message_data + iCertificate, pNext->MessageSize - iCertificate
		}
	) ) {
		goto cleanup;
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		if ( !__xrtTlsTranscriptDigest(
			&pNext->Transcript, ClientHash, pState->HashSize
		) || !__xrtTls13DeriveSecret(
			Hash, (xbytesview) { Master, pState->HashSize },
			XRT_STR_LITERAL("res master"),
			(xbytesview) { ClientHash, pState->HashSize },
			pNext->ResumptionMaster, pState->HashSize
		) ) {
			goto cleanup;
		}
	#endif
	bResult = true;

cleanup:
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		xrtSecureZero(ClientHash, sizeof(ClientHash));
	#endif
	xrtSecureZero(Zero, sizeof(Zero));
	xrtSecureZero(Master, sizeof(Master));
	xrtSecureZero(Derived, sizeof(Derived));
	xrtSecureZero(Expected, sizeof(Expected));
	xrtSecureZero(FinishedKey, sizeof(FinishedKey));
	xrtSecureZero(EmptyHash, sizeof(EmptyHash));
	xrtSecureZero(ServerHash, sizeof(ServerHash));
	xrtSecureZero(BeforeHash, sizeof(BeforeHash));
	if ( !bResult ) {
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			if (pNext->AuthMessage) { xrtSecureZero(pNext->AuthMessage, pNext->AuthCapacity); xrtFree(pNext->AuthMessage); }
		#endif
		__xrtTlsRecordKeyClear(&pNext->WriteKey);
		__xrtTlsRecordKeyClear(&pNext->ReadKey);
		__xrtTlsTranscriptClear(&pNext->Transcript);
		xrtSecureZero(pNext, sizeof(*pNext));
	}
	return bResult;
}



/* 验证服务端 Finished，排队客户端响应，再一次提交应用 epoch。 */
static xtlsresult __xrtTlsClientFinishedCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlshandshake* pMessage
)
{
	xtlsclientfinishedstate Next;
	xtlsresult Result;
	uint32 iWait;

	memset(&Next, 0, sizeof(Next));
	if ( !__xrtTlsClientFinishedPrepare(pState, pMessage, &Next) ) {
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			return __xrtTlsClientAuthFailure(pSession);
		#else
			return __xrtTlsClientFailed(pSession);
		#endif
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (Next.AuthMessage) Result = __xrtTlsClientAuthQueue13(pSession,
			(xbytesview) { Next.AuthMessage, Next.MessageSize });
		else
	#endif
	Result = __xrtTlsSessionRecordProtect(pSession, XTLS_RECORD_HANDSHAKE,
		(xbytesview) { Next.Message, Next.MessageSize }, 0);
	if ( Result != XTLS_OK ) {
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			bool signed_flight = Next.AuthMessage != NULL;
			if (Next.AuthMessage) { xrtSecureZero(Next.AuthMessage, Next.AuthCapacity); xrtFree(Next.AuthMessage); }
		#endif
		__xrtTlsRecordKeyClear(&Next.WriteKey);
		__xrtTlsRecordKeyClear(&Next.ReadKey);
		__xrtTlsTranscriptClear(&Next.Transcript);
		xrtSecureZero(&Next, sizeof(Next));
		#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
			if (signed_flight && Result == XTLS_AGAIN) {
				(void)__xrtTlsClientError(XERR_STATE, XTLS_ERROR_STATE, "queue-tls13-client-auth",
					"TLS client output capacity changed during signing");
				return __xrtTlsClientAuthFailure(pSession);
			}
		#endif
		return Result == XTLS_AGAIN ?
			XTLS_AGAIN : __xrtTlsClientFailed(pSession);
	}

	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (Next.AuthMessage) { xrtSecureZero(Next.AuthMessage, Next.AuthCapacity); xrtFree(Next.AuthMessage); }
		if (pState->Auth) pState->Auth->Queued = pState->Auth->Selected;
	#endif
	/* 上方成功后不再执行可能失败的密码操作。 */
	__xrtTlsRecordKeyClear(&pSession->ReadKey);
	__xrtTlsRecordKeyClear(&pSession->WriteKey);
	pSession->ReadKey = Next.ReadKey;
	pSession->WriteKey = Next.WriteKey;
	xrtSecureZero(&Next.ReadKey, sizeof(Next.ReadKey));
	xrtSecureZero(&Next.WriteKey, sizeof(Next.WriteKey));
	__xrtTlsTranscriptClear(&pState->Transcript);
	pState->Transcript = Next.Transcript;
	memset(&Next.Transcript, 0, sizeof(Next.Transcript));
	memcpy(
		pState->ClientApplicationTraffic,
		Next.ClientTraffic, pState->HashSize
	);
	memcpy(
		pState->ServerApplicationTraffic,
		Next.ServerTraffic, pState->HashSize
	);
	#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
		memcpy(
			pState->ResumptionMaster,
			Next.ResumptionMaster, pState->HashSize
		);
		pState->ResumptionReady = true;
	#endif
	xrtSecureZero(pState->HandshakeSecret, pState->SecretCapacity);
	xrtSecureZero(
		pState->ClientHandshakeTraffic, pState->SecretCapacity
	);
	xrtSecureZero(
		pState->ServerHandshakeTraffic, pState->SecretCapacity
	);
	pState->Step = XTLS_CLIENT_READY;
	iWait = XTLS_WAIT_INPUT;
	if ( xrtTlsSessionSendSize(pSession) != 0 ) {
		iWait |= XTLS_WAIT_OUTPUT;
	}
	if ( !__xrtTlsSessionSetState(
		pSession, XTLS_STATE_READY
	) || !__xrtTlsSessionSetWait(pSession, iWait) ) {
		Result = __xrtTlsClientFailed(pSession);
	} else {
		Result = XTLS_OK;
	}
	xrtSecureZero(&Next, sizeof(Next));
	return Result;
}



/* 响应使用旧写 epoch 入队，然后一次提交下一代收发 epoch。 */
static xtlsresult __xrtTlsClientKeyUpdateCommit(
	xtlssession* pSession,
	xtlsclientstate* pState,
	xtlskeyupdate Request
)
{
	xtlssessionupdate Next;
	xtlsresult Result = XTLS_OK;

	memset(&Next, 0, sizeof(Next));
	if ( !__xrtTls13KeyUpdateReceive(
		pState->Cipher,
		(xbytesview) {
			pState->ServerApplicationTraffic, pState->HashSize
		},
		(xbytesview) {
			pState->ClientApplicationTraffic, pState->HashSize
		}, Request, &Next, "process-key-update"
	) ) {
		return __xrtTlsClientFailed(pSession);
	}
	if ( Request == XTLS_KEY_UPDATE_REQUESTED ) {
		Result = __xrtTlsSessionRecordProtect(
			pSession, XTLS_RECORD_HANDSHAKE,
			(xbytesview) { Next.Message, Next.MessageSize }, 0
		);
		if ( Result != XTLS_OK ) {
			__xrtTlsRecordKeyClear(&Next.WriteKey);
			__xrtTlsRecordKeyClear(&Next.ReadKey);
			xrtSecureZero(&Next, sizeof(Next));
			return Result == XTLS_AGAIN ?
				XTLS_AGAIN : __xrtTlsClientFailed(pSession);
		}
	}

	/* 上方成功后只执行无失败提交。 */
	__xrtTlsRecordKeyClear(&pSession->ReadKey);
	pSession->ReadKey = Next.ReadKey;
	pSession->ReadUpdateRequested = false;
	xrtSecureZero(&Next.ReadKey, sizeof(Next.ReadKey));
	memcpy(
		pState->ServerApplicationTraffic,
		Next.ReadTraffic, pState->HashSize
	);
	if ( Request == XTLS_KEY_UPDATE_REQUESTED ) {
		__xrtTlsRecordKeyClear(&pSession->WriteKey);
		pSession->WriteKey = Next.WriteKey;
		xrtSecureZero(&Next.WriteKey, sizeof(Next.WriteKey));
		memcpy(
			pState->ClientApplicationTraffic,
			Next.WriteTraffic, pState->HashSize
		);
	}
	xrtSecureZero(&Next, sizeof(Next));
	return XTLS_OK;
}



/* 主动消息使用旧写 epoch 入队，成功后才提交下一代客户端写 epoch。 */
XRT_API xtlsresult xrtTlsClientKeyUpdate(
	xtlssession* pSession,
	xtlskeyupdate Request
)
{
	xtlsclientstate* pState;
	xtlssessionupdate Next;
	xtlsresult Result;

	if ( pSession == NULL ) {
		(void)__xrtTlsClientError(
			XERR_ARGUMENT, XTLS_ERROR_ARGUMENT,
			"key-update-tls-client", "TLS client session is null"
		);
		return XTLS_ERROR;
	}
	if ( xrtTlsSessionRole(pSession) != XTLS_CLIENT ) {
		(void)__xrtTlsClientError(
			XERR_ARGUMENT, XTLS_ERROR_ARGUMENT,
			"key-update-tls-client", "TLS session is not a client"
		);
		return XTLS_ERROR;
	}
	if ( xrtTlsSessionState(pSession) != XTLS_STATE_READY ) {
		(void)__xrtTlsClientError(
			XERR_STATE, XTLS_ERROR_STATE,
			"key-update-tls-client",
			"TLS client KeyUpdate requires a ready session"
		);
		return XTLS_ERROR;
	}
	if ( xrtTlsSessionVersion(pSession) != XTLS_VERSION_13 ) {
		(void)__xrtTlsClientError(
			XERR_UNSUPPORTED, XTLS_ERROR_VERSION,
			"key-update-tls-client",
			"TLS KeyUpdate requires a TLS 1.3 session"
		);
		return XTLS_ERROR;
	}
	if ( (Request != XTLS_KEY_UPDATE_NOT_REQUESTED) &&
		(Request != XTLS_KEY_UPDATE_REQUESTED) ) {
		(void)__xrtTlsClientError(
			XERR_VALUE, XTLS_ERROR_HANDSHAKE,
			"key-update-tls-client",
			"TLS client KeyUpdate request value is invalid"
		);
		return XTLS_ERROR;
	}
	pState = (xtlsclientstate*)__xrtTlsSessionRoleData(pSession);
	if ( (pState == NULL) || (pState->Step != XTLS_CLIENT_READY) ) {
		(void)__xrtTlsClientError(
			XERR_INTERNAL, XTLS_ERROR_INTERNAL,
			"key-update-tls-client",
			"TLS client KeyUpdate role state is invalid"
		);
		return XTLS_ERROR;
	}
	Result = __xrtTlsSessionKeyUpdateWritable(
		pSession, "key-update-tls-client"
	);
	if ( Result != XTLS_OK ) {
		if ( (Result == XTLS_AGAIN) &&
			!__xrtTlsClientWait(pSession, true) ) {
			return __xrtTlsClientFailed(pSession);
		}
		return Result;
	}
	memset(&Next, 0, sizeof(Next));
	if ( !__xrtTls13KeyUpdateSend(
		pState->Cipher,
		(xbytesview) {
			pState->ClientApplicationTraffic, pState->HashSize
		}, Request, &Next, "key-update-tls-client"
	) ) {
		return XTLS_ERROR;
	}
	Result = __xrtTlsSessionRecordProtect(
		pSession, XTLS_RECORD_HANDSHAKE,
		(xbytesview) { Next.Message, Next.MessageSize }, 0
	);
	if ( Result != XTLS_OK ) {
		__xrtTlsRecordKeyClear(&Next.WriteKey);
		xrtSecureZero(&Next, sizeof(Next));
		if ( (Result == XTLS_AGAIN) &&
			!__xrtTlsClientWait(pSession, true) ) {
			return __xrtTlsClientFailed(pSession);
		}
		return Result;
	}
	__xrtTlsRecordKeyClear(&pSession->WriteKey);
	pSession->WriteKey = Next.WriteKey;
	xrtSecureZero(&Next.WriteKey, sizeof(Next.WriteKey));
	memcpy(
		pState->ClientApplicationTraffic,
		Next.WriteTraffic, pState->HashSize
	);
	if ( Request == XTLS_KEY_UPDATE_REQUESTED ) {
		pSession->ReadUpdateRequested = true;
	}
	xrtSecureZero(&Next, sizeof(Next));
	if ( !__xrtTlsClientWait(pSession, true) ) {
		return __xrtTlsClientFailed(pSession);
	}
	return XTLS_OK;
}



#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
/* RFC 8446 sections 4.4 and 4.6.2. Each request branches from the original
 * client Finished. Never append a response or KeyUpdate to that base. */
static xtlsresult __xrtTlsClientPostAuth(xtlssession* session, xtlsclientstate* state,
	const xtlshandshake* message, size_t consumed)
{
	xtlsclientpostauth* post = state->Auth ? state->Auth->Post : NULL;
	if (!post || xrtTlsSessionState(session) != XTLS_STATE_READY) {
		(void)__xrtTlsClientError(XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
			"post-handshake-auth", "Unexpected TLS post-handshake certificate request");
		return __xrtTlsSessionFailAlert(session, XTLS_ALERT_UNEXPECTED_MESSAGE);
	}
	if (!post->PendingConsumed) {
		xtls13certificaterequest request;
		if (!xrtTls13CertificateRequestParse(message->Body, &request))
			return __xrtTlsSessionFailAlert(session, __xrtTlsClientRequestParseAlert(message->Body));
		if (!__xrtTlsClientRequestExtensions(request.Extensions))
			return __xrtTlsSessionFailAlert(session, XTLS_ALERT_ILLEGAL_PARAMETER);
		if (post->Count >= XTLS_CLIENT_AUTH_POST_MAX) {
			(void)__xrtTlsClientError(XERR_RANGE, XTLS_ERROR_LIMIT,
				"post-handshake-auth", "TLS post-handshake request limit reached");
			return __xrtTlsSessionFailAlert(session, XTLS_ALERT_UNEXPECTED_MESSAGE);
		}
		uint8* hash = post->Contexts[post->Count];
		if (!xrtSha256(request.RequestContext.Data, request.RequestContext.Size, hash))
			return __xrtTlsClientFailed(session);
		bool unique = request.RequestContext.Size != 0;
		for (size_t i = 0; unique && i < post->Count; i++)
			unique = memcmp(post->Contexts[i], hash, 32) != 0;
		if (!unique) {
			(void)__xrtTlsClientError(XERR_PROTOCOL, XTLS_ERROR_CERTIFICATE,
				"post-handshake-auth", "TLS certificate request context is empty or repeated");
			return __xrtTlsSessionFailAlert(session, XTLS_ALERT_ILLEGAL_PARAMETER);
		}
		if (!__xrtTlsClientAuthSelect13(state, &request)) return __xrtTlsClientAuthFailure(session);
		post->PendingConsumed = consumed;
	}

	/* The input is still pinned by the record or its completed reader. */
	xbytesview context = { message->Body.Data + 1u, message->Body.Data[0] };
	xtlsresult result = __xrtTlsClientFinishedWritable(session, state, context.Size);
	if (result == XTLS_AGAIN) return result;
	if (result != XTLS_OK) return __xrtTlsClientAuthFailure(session);
	size_t capacity = __xrtTlsClientAuthCapacity13(state, context.Size);
	bytes data = (bytes)xrtMalloc(capacity);
	if (!data) {
		(void)__xrtTlsClientCause("post-handshake-auth", "TLS post-handshake response allocation failed");
		return __xrtTlsClientAuthFailure(session);
	}
	xtlstranscript transcript = state->Transcript;
	xbytesview encoded = { message->Body.Data - XTLS_HANDSHAKE_HEADER_SIZE, message->EncodedSize };
	uint8 digest[XTLS_CLIENT_SECRET_MAX_SIZE];
	size_t size;
	const xtlscipherinfo* cipher = xrtTlsCipherInfo(state->Cipher);
	result = XTLS_ERROR;
	if (cipher && __xrtTlsTranscriptUpdate(&transcript, encoded) &&
		__xrtTlsClientProof13(state, &transcript, context, data, capacity, digest, &size) &&
		__xrtTlsClientEncodeFinished13(__xrtTlsHash(cipher->Hash), state->HashSize,
			state->ClientApplicationTraffic, digest, data + size, capacity - size)) {
		result = __xrtTlsClientAuthQueue13(session,
			(xbytesview){ data, size + xrtTlsHandshakeSize(state->HashSize) });
		if (result == XTLS_AGAIN)
			(void)__xrtTlsClientError(XERR_STATE, XTLS_ERROR_STATE,
				"post-handshake-auth", "TLS output capacity changed during signing");
	}
	xrtSecureZero(digest, sizeof(digest));
	__xrtTlsTranscriptClear(&transcript);
	xrtSecureZero(data, capacity);
	xrtFree(data);
	if (result != XTLS_OK) return __xrtTlsClientAuthFailure(session);
	post->Proof |= state->Auth->Selected;
	post->Count++;
	post->PendingConsumed = 0;
	return XTLS_OK;
}
#endif

/* 严格处理 READY 状态下的票据与 KeyUpdate 握手消息。 */
static xtlsresult __xrtTlsClientPostHandshakeRecord(
	xtlssession* pSession,
	xtlsclientstate* pState,
	xbytesview Input,
	size_t* pConsumed,
	bool* pComplete
)
{
	xtlshandshake Message;
	xtlssessionticket Ticket;
	xtlskeyupdate Request;
	xtlsresult Result;
	bool bContinued = (pState->Reader.Size != 0) ||
		(pState->Reader.HeaderSize != 0);

	*pConsumed = 0;
	*pComplete = false;
	if ( pState->Version != XTLS_VERSION_13 ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_VERSION, "drive-tls-client",
			"TLS 1.2 does not permit post-handshake messages"
		);
	}
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		/* A reassembled request cannot be read again from its last fragment.
		 * Keep the completed reader intact until the response is committed. */
		xtlsclientpostauth* post = pState->Auth ? pState->Auth->Post : NULL;
		if (post && post->PendingConsumed) {
			xbytesview encoded = pState->Reader.Ready ?
				(xbytesview){ pState->Reader.Data, pState->Reader.Size } : Input;
			*pConsumed = post->PendingConsumed;
			Result = xrtTlsHandshakeParse(encoded, &Message, NULL);
			if (Result != XTLS_OK) return __xrtTlsClientFailed(pSession);
		} else
	#endif
	{
		Result = xrtTlsHandshakeReaderRead(&pState->Reader, Input, pConsumed, &Message);
	}
	if ( Result == XTLS_ERROR ) {
		return __xrtTlsClientFailed(pSession);
	}
	if ( Result == XTLS_AGAIN ) {
		if ( *pConsumed != Input.Size ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS post-handshake reader left an incomplete record suffix"
			);
		}
		return XTLS_OK;
	}
	*pComplete = true;
	#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
		if (Message.Type == XTLS_HANDSHAKE_CERTIFICATE_REQUEST) {
			Result = __xrtTlsClientPostAuth(pSession, pState, &Message, *pConsumed);
			if (Result != XTLS_OK) return Result;
		} else
	#endif
	if ( Message.Type == XTLS_HANDSHAKE_NEW_SESSION_TICKET ) {
		if ( !xrtTlsSessionTicketParse(
			XTLS_VERSION_13, Message.Body, &Ticket
		) ) {
			return __xrtTlsClientFailed(pSession);
		}
		#if defined(XRT_FEATURE_TLS_CLIENT_RESUME)
			if ( !__xrtTlsClientResumePublish(
				pSession, pState, &Ticket
			) ) {
				return __xrtTlsClientFailed(pSession);
			}
		#endif
	} else if ( Message.Type == XTLS_HANDSHAKE_KEY_UPDATE ) {
		if ( bContinued || (pState->RecordOffset != 0) ||
			(*pConsumed != Input.Size) ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"process-key-update",
				"TLS KeyUpdate is not aligned to a record boundary"
			);
		}
		if ( !xrtTlsKeyUpdateParse(Message.Body, &Request) ) {
			return __xrtTlsClientFailed(pSession);
		}
		if ( Request == XTLS_KEY_UPDATE_REQUESTED ) {
			Result = __xrtTlsSessionKeyUpdateWritable(
				pSession, "process-key-update"
			);
			if ( Result != XTLS_OK ) {
				return Result == XTLS_AGAIN ?
					XTLS_AGAIN : __xrtTlsClientFailed(pSession);
			}
		}
		Result = __xrtTlsClientKeyUpdateCommit(
			pSession, pState, Request
		);
		if ( Result != XTLS_OK ) {
			return Result;
		}
	} else {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_HANDSHAKE,
			"drive-tls-client",
			"TLS client received an unsupported post-handshake message"
		);
	}
	if ( !xrtTlsHandshakeReaderReset(&pState->Reader) ) {
		return __xrtTlsClientFailed(pSession);
	}
	return XTLS_OK;
}



/* 处理一段握手记录，并支持跨记录重组及记录内多消息。 */
static xtlsresult __xrtTlsClientHandshakeRecord(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlssessionrecord* pRecord,
	xbytesview Input,
	size_t* pConsumed,
	bool* pComplete
)
{
	xtlshandshake Message;
	xtlsresult Result;

	*pConsumed = 0;
	*pComplete = false;
	if ( (pState->Step == XTLS_CLIENT_WAIT_SERVER_HELLO) &&
		pRecord->Protected ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_RECORD_TYPE,
			"drive-tls-client",
			"TLS ServerHello arrived in a protected record"
		);
	}
	if ( (pState->Version == XTLS_VERSION_13) &&
		(pState->Step != XTLS_CLIENT_WAIT_SERVER_HELLO) &&
		!pRecord->Protected ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_RECORD_TYPE,
			"drive-tls-client",
			"TLS protected handshake message arrived in a plaintext record"
		);
	}
	if ( (pState->Version == XTLS_VERSION_12) &&
		(pState->Step != XTLS_CLIENT_WAIT_FINISHED) &&
		pRecord->Protected ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_RECORD_TYPE,
			"drive-tls-client",
			"TLS 1.2 plaintext handshake arrived in a protected record"
		);
	}
	if ( (pState->Version == XTLS_VERSION_12) &&
		(pState->Step == XTLS_CLIENT_WAIT_FINISHED) &&
		!pRecord->Protected ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_RECORD_TYPE,
			"drive-tls-client",
			"TLS 1.2 Finished arrived in a plaintext record"
		);
	}
	Result = xrtTlsHandshakeReaderRead(
		&pState->Reader, Input, pConsumed, &Message
	);
	if ( Result == XTLS_ERROR ) {
		return __xrtTlsClientFailed(pSession);
	}
	if ( Result == XTLS_AGAIN ) {
		if ( *pConsumed != Input.Size ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS handshake reader left an incomplete record suffix"
			);
		}
		return XTLS_OK;
	}
	*pComplete = true;
	if ( pState->Step == XTLS_CLIENT_WAIT_SERVER_HELLO ) {
		if ( Message.Type != XTLS_HANDSHAKE_SERVER_HELLO ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS client expected ServerHello as the first server message"
			);
		}
		Result = __xrtTlsClientServerHelloCommit(
			pSession, pState, &Message
		);
	} else if ( pState->Step == XTLS_CLIENT_WAIT_ENCRYPTED_EXTENSIONS ) {
		if ( Message.Type != XTLS_HANDSHAKE_ENCRYPTED_EXTENSIONS ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS client expected EncryptedExtensions after ServerHello"
			);
		}
		Result = __xrtTlsClientEncryptedExtensionsCommit(
			pSession, pState, &Message
		);
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY)
	} else if ( pState->Step == XTLS_CLIENT_WAIT_CERTIFICATE ) {
		if ( (pState->Version == XTLS_VERSION_13) &&
			(Message.Type == XTLS_HANDSHAKE_CERTIFICATE_REQUEST) ) {
			Result = __xrtTlsClientCertificateRequestCommit(
				pSession, pState, &Message
			);
		} else if ( Message.Type != XTLS_HANDSHAKE_CERTIFICATE ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS client expected Certificate after EncryptedExtensions"
			);
		} else {
			Result = __xrtTlsClientCertificateCommit(
				pSession, pState, &Message
			);
		}
	} else if ( pState->Step == XTLS_CLIENT_WAIT_CERTIFICATE_VERIFY ) {
		if ( Message.Type != XTLS_HANDSHAKE_CERTIFICATE_VERIFY ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS client expected CertificateVerify after Certificate"
			);
		}
		Result = __xrtTlsClientCertificateVerifyCommit(
			pSession, pState, &Message
		);
	#endif
	} else if ( pState->Step == XTLS_CLIENT_WAIT_FINISHED ) {
		if ( pState->Version == XTLS_VERSION_12 ) {
			#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY) && \
				defined(XRT_FEATURE_TLS_AUTH_MESSAGES) && \
				defined(XRT_FEATURE_TLS_AUTH_MESSAGES_WRITE)
				Result = __xrtTlsClient12Handshake(
					pSession, pState, &Message
				);
			#else
				Result = __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_INTERNAL, "drive-tls-client",
					"TLS 1.2 client state is unavailable"
				);
			#endif
		} else if ( Message.Type != XTLS_HANDSHAKE_FINISHED ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_HANDSHAKE,
				"drive-tls-client",
				"TLS client expected Finished after server authentication"
			);
		} else {
			Result = __xrtTlsClientFinishedCommit(
				pSession, pState, &Message
			);
		}
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES_WRITE)
	} else if ( (pState->Version == XTLS_VERSION_12) &&
		((pState->Step == XTLS_CLIENT_WAIT_SERVER_KEY_EXCHANGE) ||
		 (pState->Step == XTLS_CLIENT_WAIT_SERVER_HELLO_DONE)) ) {
		Result = __xrtTlsClient12Handshake(
			pSession, pState, &Message
		);
	#endif
	} else {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_INTERNAL, "drive-tls-client",
			"TLS client handshake step is not implemented"
		);
	}
	if ( (Result == XTLS_OK) &&
		!xrtTlsHandshakeReaderReset(&pState->Reader) ) {
		return __xrtTlsClientFailed(pSession);
	}
	return Result;
}



/* 严格忽略 RFC 8446 兼容 CCS，不让任意明文穿过握手状态机。 */
static xtlsresult __xrtTlsClientChangeCipherSpec(
	xtlssession* pSession,
	xtlsclientstate* pState,
	const xtlssessionrecord* pRecord
)
{
	#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES) && \
		defined(XRT_FEATURE_TLS_AUTH_MESSAGES_WRITE)
		if ( pState->Version == XTLS_VERSION_12 ) {
			return __xrtTlsClient12ChangeCipherSpec(
				pSession, pState, pRecord
			);
		}
	#endif
	/* RFC 8446 5：首个 ClientHello 发出后（包括 HRR 前后）允许重复空操作 CCS。 */
	if ( !pState->Offer13 ||
		(pState->Step < XTLS_CLIENT_WAIT_SERVER_HELLO) ||
		(pState->Step > XTLS_CLIENT_WAIT_FINISHED) ||
		pRecord->Protected ||
		(pRecord->Data.Size != 1u) ||
		(pRecord->Data.Data[0] != 1u) ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_HANDSHAKE,
			"drive-tls-client",
			"TLS compatibility ChangeCipherSpec is malformed"
		);
	}
	if ( __xrtTlsSessionRecordFinish(pSession, false) != XTLS_OK ) {
		return __xrtTlsClientFailed(pSession);
	}
	return XTLS_OK;
}



/* 在上下文公平性预算内推进客户端握手。 */
XRT_API xtlsresult xrtTlsClientDrive(xtlssession* pSession)
{
	xtlsclientstate* pState;
	const xtlslimits* pLimits;
	xtlsstate State;
	uint32 iRecords = 0;
	uint32 iHandshakes = 0;
	bool bProgress = false;

	if ( pSession == NULL ) {
		(void)__xrtTlsClientError(
			XERR_ARGUMENT, XTLS_ERROR_ARGUMENT,
			"drive-tls-client", "TLS client session is null"
		);
		return XTLS_ERROR;
	}
	if ( xrtTlsSessionRole(pSession) != XTLS_CLIENT ) {
		(void)__xrtTlsClientError(
			XERR_ARGUMENT, XTLS_ERROR_ARGUMENT,
			"drive-tls-client", "TLS session is not a client"
		);
		return XTLS_ERROR;
	}
	State = xrtTlsSessionState(pSession);
	if ( State == XTLS_STATE_CLOSED ) {
		return XTLS_CLOSED;
	}
	if ( State == XTLS_STATE_FAILED ) {
		(void)__xrtTlsClientError(
			XERR_STATE, XTLS_ERROR_STATE,
			"drive-tls-client", "TLS client has failed"
		);
		return XTLS_ERROR;
	}
	if ( (State != XTLS_STATE_HANDSHAKE) &&
		(State != XTLS_STATE_READY) &&
		(State != XTLS_STATE_CLOSING) ) {
		(void)__xrtTlsClientError(
			XERR_STATE, XTLS_ERROR_STATE,
			"drive-tls-client", "TLS client cannot be driven in this state"
		);
		return XTLS_ERROR;
	}
	pState = (xtlsclientstate*)__xrtTlsSessionRoleData(pSession);
	pLimits = xrtTlsContextLimits(pSession->Context);
	if ( (pState == NULL) || (pLimits == NULL) ||
		(pLimits->RecordBudget == 0) ||
		(pLimits->HandshakeBudget == 0) ) {
		return __xrtTlsClientProtocol(
			pSession, XTLS_ERROR_INTERNAL,
			"drive-tls-client", "TLS client role state is invalid"
		);
	}
	while ( iRecords < pLimits->RecordBudget ) {
		xtlssessionrecord Record;
		bool bHandshake = xrtTlsSessionState(pSession) ==
			XTLS_STATE_HANDSHAKE;
		xtlsresult Result = __xrtTlsSessionRecordNext(
			pSession, &Record
		);

		if ( Result == XTLS_AGAIN ) {
			if ( !__xrtTlsClientWait(pSession, true) ) {
				return __xrtTlsClientFailed(pSession);
			}
			return bProgress ? XTLS_OK : XTLS_AGAIN;
		}
		if ( Result != XTLS_OK ) {
			return __xrtTlsClientFailed(pSession);
		}
		if ( pState->RecordOffset > Record.Data.Size ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_INTERNAL,
				"drive-tls-client",
				"TLS client record offset exceeds the pending record"
			);
		}
		if ( Record.Type == XTLS_RECORD_ALERT ) {
			if ( pState->RecordOffset != 0 ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_INTERNAL,
					"drive-tls-client",
					"TLS client changed record type while a record was pending"
				);
			}
			Result = __xrtTlsSessionRecordAlert(pSession, &Record);
			if ( Result == XTLS_ERROR ) {
				return Result;
			}
			iRecords++;
			bProgress = true;
			if ( bHandshake ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_CLOSED,
					"drive-tls-client",
					"TLS peer closed during the client handshake"
				);
			}
			if ( (Result == XTLS_CLOSED) ||
				(xrtTlsSessionState(pSession) == XTLS_STATE_CLOSED) ) {
				return XTLS_CLOSED;
			}
			continue;
		}
		if ( !bHandshake &&
			(Record.Type == XTLS_RECORD_APPLICATION_DATA) ) {
			if (pState->Reader.Size || pState->Reader.HeaderSize) {
				(void)__xrtTlsClientError(XERR_PROTOCOL, XTLS_ERROR_HANDSHAKE,
					"drive-tls-client", "TLS application data interrupted a fragmented handshake message");
				return __xrtTlsSessionFailAlert(pSession, XTLS_ALERT_UNEXPECTED_MESSAGE);
			}
			if ( pState->RecordOffset != 0 ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_INTERNAL,
					"drive-tls-client",
					"TLS client has a partial application record"
				);
			}
			Result = __xrtTlsSessionRecordFinish(
				pSession, !pSession->CloseReceived
			);
			if ( Result == XTLS_AGAIN ) {
				if ( !__xrtTlsClientApplicationWait(pSession) ) {
					return __xrtTlsClientFailed(pSession);
				}
				return bProgress ? XTLS_OK : XTLS_AGAIN;
			}
			if ( Result != XTLS_OK ) {
				return __xrtTlsClientFailed(pSession);
			}
			iRecords++;
			bProgress = true;
			continue;
		}
		if ( !bHandshake && (Record.Type != XTLS_RECORD_HANDSHAKE) ) {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_RECORD_TYPE,
				"drive-tls-client",
				"TLS client received an unexpected record after the handshake"
			);
		}
		if ( bHandshake &&
			(Record.Type == XTLS_RECORD_CHANGE_CIPHER_SPEC) ) {
			if ( pState->RecordOffset != 0 ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_INTERNAL,
					"drive-tls-client",
					"TLS client has a partial ChangeCipherSpec record"
				);
			}
			Result = __xrtTlsClientChangeCipherSpec(
				pSession, pState, &Record
			);
			if ( Result == XTLS_OK ) {
				iRecords++;
			}
		} else if ( Record.Type == XTLS_RECORD_HANDSHAKE ) {
			xbytesview Remaining;
			size_t iConsumed;
			bool bComplete;

			if ( iHandshakes >= pLimits->HandshakeBudget ) {
				break;
			}
			if ( bHandshake && (pState->Version == XTLS_VERSION_13) &&
				(pState->Step == XTLS_CLIENT_WAIT_FINISHED) ) {
				Result = __xrtTlsClientFinishedWritable(
					pSession, pState, 0
				);
				if ( Result == XTLS_AGAIN ) {
					if ( !__xrtTlsClientWait(pSession, false) ) {
						return __xrtTlsClientFailed(pSession);
					}
					return bProgress ? XTLS_OK : XTLS_AGAIN;
				}
				if ( Result != XTLS_OK ) {
					#if defined(XRT_FEATURE_TLS_CLIENT_AUTH)
						return __xrtTlsClientAuthFailure(pSession);
					#else
						return __xrtTlsClientFailed(pSession);
					#endif
				}
			}
			#if defined(XRT_FEATURE_TLS_CLIENT_VERIFY) && \
				defined(XRT_FEATURE_TLS_AUTH_MESSAGES) && \
				defined(XRT_FEATURE_TLS_AUTH_MESSAGES_WRITE)
				if ( bHandshake &&
					(pState->Version == XTLS_VERSION_12) &&
					(pState->Step == XTLS_CLIENT_WAIT_SERVER_HELLO_DONE) ) {
					Result = __xrtTlsClient12FlightWritable(
						pSession, pState
					);
					if ( Result == XTLS_AGAIN ) {
						if ( !__xrtTlsClientWait(pSession, false) ) {
							return __xrtTlsClientFailed(pSession);
						}
						return bProgress ? XTLS_OK : XTLS_AGAIN;
					}
					if ( Result != XTLS_OK ) {
						return __xrtTlsClientFailed(pSession);
					}
				}
			#endif
			if ( bHandshake && __xrtTlsClientPaused(pState) ) {
				if ( !__xrtTlsClientWait(pSession, false) ) {
					return __xrtTlsClientFailed(pSession);
				}
				return bProgress ? XTLS_OK : XTLS_AGAIN;
			}
			Remaining.Data = Record.Data.Data + pState->RecordOffset;
			Remaining.Size = Record.Data.Size - pState->RecordOffset;
			if ( bHandshake ) {
				Result = __xrtTlsClientHandshakeRecord(
					pSession, pState, &Record, Remaining,
					&iConsumed, &bComplete
				);
			} else {
				Result = __xrtTlsClientPostHandshakeRecord(
					pSession, pState, Remaining,
					&iConsumed, &bComplete
				);
			}
			if ( !bHandshake && (Result == XTLS_AGAIN) ) {
				if ( !__xrtTlsClientWait(pSession, false) ) {
					return __xrtTlsClientFailed(pSession);
				}
				return bProgress ? XTLS_OK : XTLS_AGAIN;
			}
			if ( Result != XTLS_OK ) {
				return Result;
			}
			pState->RecordOffset += iConsumed;
			bProgress = bProgress || (iConsumed != 0);
			if ( bComplete ) {
				iHandshakes++;
			}
			if ( bHandshake &&
				(xrtTlsSessionState(pSession) == XTLS_STATE_READY) &&
				(pState->RecordOffset != Record.Data.Size) ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_HANDSHAKE,
					"drive-tls-client",
					"TLS server Finished record contains trailing handshake data"
				);
			}
			if ( pState->RecordOffset == Record.Data.Size ) {
				if ( __xrtTlsSessionRecordFinish(
					pSession, false
				) != XTLS_OK ) {
					return __xrtTlsClientFailed(pSession);
				}
				pState->RecordOffset = 0;
				iRecords++;
			} else if ( !bComplete ) {
				return __xrtTlsClientProtocol(
					pSession, XTLS_ERROR_INTERNAL,
					"drive-tls-client",
					"TLS client did not consume an incomplete record"
				);
			}
			if ( bHandshake &&
				(xrtTlsSessionState(pSession) == XTLS_STATE_READY) ) {
				return XTLS_OK;
			}
			if ( bHandshake && __xrtTlsClientPaused(pState) ) {
				if ( !__xrtTlsClientWait(
					pSession, pState->RecordOffset == 0
				) ) {
					return __xrtTlsClientFailed(pSession);
				}
				return XTLS_OK;
			}
			continue;
		} else {
			return __xrtTlsClientProtocol(
				pSession, XTLS_ERROR_RECORD_TYPE,
				"drive-tls-client",
				bHandshake ?
					"TLS client received an unexpected record during the handshake" :
					"TLS client received an unexpected record after the handshake"
			);
		}
		if ( Result != XTLS_OK ) {
			return Result;
		}
		bProgress = true;
	}
	if ( !__xrtTlsClientWait(pSession, false) ) {
		return __xrtTlsClientFailed(pSession);
	}
	return XTLS_OK;
}

#endif
