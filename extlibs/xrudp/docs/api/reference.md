# xrudp public API reference

此文件由 `tools/generate_api_reference.py` 从 `extlibs/xrudp/config/modules.json` 与公共头生成。
不要手工维护第二份符号清单。主题语义、状态机、所有权、错误和示例见
[../../README.md](../../README.md)；每个声明的精确契约以链接的公共头中文注释为准。

当前登记 `220` 个函数、`198` 个常量或宏、
`81` 个公共类型。

## `extlibs/xrudp/include/xrudp/ack.h`

[查看带契约注释的公共头](../../include/xrudp/ack.h)

### 函数 (5)

- `xrtRudpAckDecode`
- `xrtRudpAckSetContains`
- `xrtRudpAckSetEncode`
- `xrtRudpAckSetInit`
- `xrtRudpAckSetRecord`

### 常量与宏 (3)

- `XRUDP_ACK_RANGES_MAX`
- `XRUDP_FEATURE_RUDP_ACK`
- `XRUDP_FEATURE_RUDP_WIRE`

### 类型 (4)

- `xrudpack`
- `xrudpackrange`
- `xrudpackset`
- `xrudpresult`

## `extlibs/xrudp/include/xrudp/congestion.h`

[查看带契约注释的公共头](../../include/xrudp/congestion.h)

### 函数 (6)

- `xrtRudpCongestionApply`
- `xrtRudpCongestionCanSend`
- `xrtRudpCongestionCollapse`
- `xrtRudpCongestionInit`
- `xrtRudpCongestionInitAlgorithm`
- `xrtRudpCongestionOnSent`

### 常量与宏 (10)

- `XRUDP_CC_BURST_BYTES`
- `XRUDP_CC_CUBIC`
- `XRUDP_CC_DEFAULT_MAXIMUM`
- `XRUDP_CC_INITIAL_WINDOW`
- `XRUDP_CC_MAXIMUM_LIMIT`
- `XRUDP_CC_MINIMUM_WINDOW`
- `XRUDP_CC_NEW_RENO`
- `XRUDP_FEATURE_RUDP_CONGESTION`
- `XRUDP_FEATURE_RUDP_SENT`
- `XRUDP_PACKET_MAX`

### 类型 (3)

- `xrudpcongestion`
- `xrudpcongestionalgorithm`
- `xrudpsentevent`

## `extlibs/xrudp/include/xrudp/cookie.h`

[查看带契约注释的公共头](../../include/xrudp/cookie.h)

### 函数 (2)

- `xrtRudpCookieCreate`
- `xrtRudpCookieVerify`

### 常量与宏 (3)

- `XRUDP_COOKIE_MAX_AGE_US`
- `XRUDP_COOKIE_SIZE`
- `XRUDP_FEATURE_RUDP_COOKIE`

### 类型 (1)

- `xrudpaddress`

## `extlibs/xrudp/include/xrudp/crypto.h`

[查看带契约注释的公共头](../../include/xrudp/crypto.h)

### 函数 (9)

- `xrtRudpCipherAllocationSize`
- `xrtRudpCipherCreate`
- `xrtRudpCipherDestroy`
- `xrtRudpCipherInspect`
- `xrtRudpCipherOpen`
- `xrtRudpCipherRetirePrevious`
- `xrtRudpCipherSeal`
- `xrtRudpCipherState`
- `xrtRudpCipherUpdateKey`

### 常量与宏 (3)

- `XRUDP_FEATURE_RUDP_CRYPTO`
- `XRUDP_KEY_PACKETS_MAX`
- `XRUDP_KEY_SIZE`

### 类型 (2)

- `xrudpcipher`
- `xrudpcipherstate`

## `extlibs/xrudp/include/xrudp/datagram.h`

[查看带契约注释的公共头](../../include/xrudp/datagram.h)

### 函数 (17)

- `xrtRudpDatagramAbort`
- `xrtRudpDatagramAllocationSize`
- `xrtRudpDatagramChannelInit`
- `xrtRudpDatagramChannelState`
- `xrtRudpDatagramConfigInit`
- `xrtRudpDatagramConfigure`
- `xrtRudpDatagramCreate`
- `xrtRudpDatagramDestroy`
- `xrtRudpDatagramInput`
- `xrtRudpDatagramMaintain`
- `xrtRudpDatagramPeek`
- `xrtRudpDatagramPeekSend`
- `xrtRudpDatagramRead`
- `xrtRudpDatagramSent`
- `xrtRudpDatagramState`
- `xrtRudpDatagramTrimSend`
- `xrtRudpDatagramWrite`

### 常量与宏 (11)

- `XRUDP_DATAGRAM_CHANNELS_MAX`
- `XRUDP_DATAGRAM_INDEPENDENT`
- `XRUDP_DATAGRAM_LATEST`
- `XRUDP_DATAGRAM_LIFETIME_MAX_US`
- `XRUDP_DATAGRAM_ORDERED`
- `XRUDP_DATAGRAM_OVERHEAD`
- `XRUDP_DATAGRAM_PAYLOAD_MAX`
- `XRUDP_DATAGRAM_QUEUE_MAX`
- `XRUDP_FEATURE_RUDP_DATAGRAM`
- `XRUDP_HEADER_SIZE`
- `XRUDP_TAG_SIZE`

### 类型 (7)

- `xrudpdatagramchannel`
- `xrudpdatagramchannelstate`
- `xrudpdatagramconfig`
- `xrudpdatagraminfo`
- `xrudpdatagrams`
- `xrudpdatagramstate`
- `xrudpdatagramview`

## `extlibs/xrudp/include/xrudp/discovery.h`

[查看带契约注释的公共头](../../include/xrudp/discovery.h)

### 函数 (6)

- `xrtRudpDiscoveryCancel`
- `xrtRudpDiscoveryInit`
- `xrtRudpDiscoveryInput`
- `xrtRudpDiscoveryNext`
- `xrtRudpDiscoverySent`
- `xrtRudpDiscoveryState`

### 常量与宏 (5)

- `XRUDP_DISCOVERY_ATTEMPTS_MAX`
- `XRUDP_DISCOVERY_DEFAULT_TIMEOUT_MS`
- `XRUDP_FEATURE_RUDP_DISCOVERY`
- `XRUDP_FEATURE_RUDP_STUN`
- `XRUDP_STUN_TRANSACTION_SIZE`

### 类型 (2)

- `xrudpdiscovery`
- `xrudpdiscoverystate`

## `extlibs/xrudp/include/xrudp/endpoint.h`

[查看带契约注释的公共头](../../include/xrudp/endpoint.h)

### 函数 (43)

- `xrtRudpEndpointBind`
- `xrtRudpEndpointCheck`
- `xrtRudpEndpointCheckCancel`
- `xrtRudpEndpointCheckInfo`
- `xrtRudpEndpointClose`
- `xrtRudpEndpointConfigInit`
- `xrtRudpEndpointConnect`
- `xrtRudpEndpointDestroy`
- `xrtRudpEndpointDiscover`
- `xrtRudpEndpointDiscoveryCancel`
- `xrtRudpEndpointInfo`
- `xrtRudpEndpointPunch`
- `xrtRudpEndpointPunchCancel`
- `xrtRudpEndpointRef`
- `xrtRudpEndpointState`
- `xrtRudpPeerAbort`
- `xrtRudpPeerDatagramChannelState`
- `xrtRudpPeerDatagramConfigure`
- `xrtRudpPeerDatagramPeek`
- `xrtRudpPeerDatagramRead`
- `xrtRudpPeerDatagramWrite`
- `xrtRudpPeerDestroy`
- `xrtRudpPeerFinish`
- `xrtRudpPeerInfo`
- `xrtRudpPeerMessagePeek`
- `xrtRudpPeerMessageRead`
- `xrtRudpPeerMessageWrite`
- `xrtRudpPeerProbePath`
- `xrtRudpPeerRead`
- `xrtRudpPeerRef`
- `xrtRudpPeerSessionState`
- `xrtRudpPeerShutdown`
- `xrtRudpPeerState`
- `xrtRudpPeerStop`
- `xrtRudpPeerStreamFinish`
- `xrtRudpPeerStreamOpen`
- `xrtRudpPeerStreamRead`
- `xrtRudpPeerStreamReset`
- `xrtRudpPeerStreamRetire`
- `xrtRudpPeerStreamState`
- `xrtRudpPeerStreamStop`
- `xrtRudpPeerStreamWrite`
- `xrtRudpPeerWrite`

### 常量与宏 (29)

- `XRUDP_ENDPOINT_ADDRESS_BUCKETS`
- `XRUDP_ENDPOINT_CHECK_CANDIDATES_MAX`
- `XRUDP_ENDPOINT_CLOSED`
- `XRUDP_ENDPOINT_CLOSING`
- `XRUDP_ENDPOINT_DISCOVERIES_MAX`
- `XRUDP_ENDPOINT_OPEN`
- `XRUDP_ENDPOINT_OPENING`
- `XRUDP_ENDPOINT_PEERS_MAX`
- `XRUDP_ENDPOINT_PUNCHES_MAX`
- `XRUDP_FEATURE_RUDP_ENDPOINT`
- `XRUDP_FEATURE_RUDP_PUNCH`
- `XRUDP_FEATURE_RUDP_SESSION`
- `XRUDP_PEER_CLOSED`
- `XRUDP_PEER_CONFIRMED`
- `XRUDP_PEER_DATAGRAM_READ_READY`
- `XRUDP_PEER_DATAGRAM_WRITE_READY`
- `XRUDP_PEER_MTU_CHANGED`
- `XRUDP_PEER_NEGOTIATING`
- `XRUDP_PEER_PATH_CHANGED`
- `XRUDP_PEER_PATH_FAILED`
- `XRUDP_PEER_READ_DONE`
- `XRUDP_PEER_READ_EOF`
- `XRUDP_PEER_READ_READY`
- `XRUDP_PEER_SHUTDOWN_REQUESTED`
- `XRUDP_PEER_STREAMS_READY`
- `XRUDP_PEER_STREAM_EVENT_BURST`
- `XRUDP_PEER_WRITE_DONE`
- `XRUDP_PEER_WRITE_READY`
- `XRUDP_PEER_WRITE_STOPPED`

### 类型 (19)

- `xrudpcheckstate`
- `xrudpconnectconfig`
- `xrudpdiscoveryproc`
- `xrudpendpoint`
- `xrudpendpointconfig`
- `xrudpendpointevents`
- `xrudpendpointinfo`
- `xrudpendpointstate`
- `xrudphandshakeinfo`
- `xrudpnoisetrustproc`
- `xrudppeer`
- `xrudppeerstate`
- `xrudppunchproc`
- `xrudppunchstate`
- `xrudpsessionconfig`
- `xrudpsessionstate`
- `xrudpstreamconfig`
- `xrudpstreamevent`
- `xrudpstreamstate`

## `extlibs/xrudp/include/xrudp/export.h`

[查看带契约注释的公共头](../../include/xrudp/export.h)

### 常量与宏 (2)

- `XRUDP_BUILD_SHARED`
- `XRUDP_USE_SHARED`

## `extlibs/xrudp/include/xrudp/future.h`

[查看带契约注释的公共头](../../include/xrudp/future.h)

### 函数 (3)

- `xrtRudpEndpointAsyncState`
- `xrtRudpOperationInit`
- `xrtRudpPeerSubmitAsync`

### 常量与宏 (19)

- `XRUDP_ASYNC_BYTES_MAX`
- `XRUDP_ASYNC_COMPLETION_BURST`
- `XRUDP_ASYNC_OPERATIONS_MAX`
- `XRUDP_FEATURE_RUDP_ENDPOINT_FUTURE`
- `XRUDP_OPERATION_ABORT`
- `XRUDP_OPERATION_DATAGRAM_CONFIGURE`
- `XRUDP_OPERATION_DATAGRAM_READ`
- `XRUDP_OPERATION_DATAGRAM_WRITE`
- `XRUDP_OPERATION_MESSAGE_READ`
- `XRUDP_OPERATION_MESSAGE_WRITE`
- `XRUDP_OPERATION_READ`
- `XRUDP_OPERATION_SHUTDOWN`
- `XRUDP_OPERATION_STREAM_FINISH`
- `XRUDP_OPERATION_STREAM_OPEN`
- `XRUDP_OPERATION_STREAM_RESET`
- `XRUDP_OPERATION_STREAM_RETIRE`
- `XRUDP_OPERATION_STREAM_STOP`
- `XRUDP_OPERATION_WAIT_WRITE_DONE`
- `XRUDP_OPERATION_WRITE`

### 类型 (4)

- `xrudpasyncstate`
- `xrudpoperation`
- `xrudpoperationkind`
- `xrudpoperationresult`

## `extlibs/xrudp/include/xrudp/handshake.h`

[查看带契约注释的公共头](../../include/xrudp/handshake.h)

### 函数 (12)

- `xrtRudpHandshakeAccept`
- `xrtRudpHandshakeAllocationSize`
- `xrtRudpHandshakeCreate`
- `xrtRudpHandshakeDestroy`
- `xrtRudpHandshakeInfo`
- `xrtRudpHandshakeInput`
- `xrtRudpHandshakeNext`
- `xrtRudpHandshakeRetry`
- `xrtRudpHandshakeTakeCipher`
- `xrtRudpParametersDecode`
- `xrtRudpParametersDefault`
- `xrtRudpParametersEncode`

### 常量与宏 (12)

- `XRUDP_FEATURE_RUDP_HANDSHAKE`
- `XRUDP_FEATURE_RUDP_NOISE`
- `XRUDP_HANDSHAKE_DEFAULT_TIMEOUT_US`
- `XRUDP_HANDSHAKE_ESTABLISHED`
- `XRUDP_HANDSHAKE_FAILED`
- `XRUDP_HANDSHAKE_MAX_TIMEOUT_US`
- `XRUDP_HANDSHAKE_NOISE`
- `XRUDP_HANDSHAKE_PACKET_MAX`
- `XRUDP_HANDSHAKE_PROOF`
- `XRUDP_HANDSHAKE_RETRY`
- `XRUDP_HELLO_SIZE`
- `XRUDP_PARAMETERS_SIZE`

### 类型 (5)

- `xrudphandshake`
- `xrudphandshakeconfig`
- `xrudphandshakephase`
- `xrudpparameters`
- `xrudprole`

## `extlibs/xrudp/include/xrudp/message.h`

[查看带契约注释的公共头](../../include/xrudp/message.h)

### 函数 (10)

- `xrtRudpMessageAllocationSize`
- `xrtRudpMessageCreate`
- `xrtRudpMessageDestroy`
- `xrtRudpMessageFinish`
- `xrtRudpMessagePeek`
- `xrtRudpMessagePush`
- `xrtRudpMessageRead`
- `xrtRudpMessageReset`
- `xrtRudpMessageRestart`
- `xrtRudpMessageState`

### 常量与宏 (2)

- `XRUDP_FEATURE_RUDP_MESSAGE`
- `XRUDP_FEATURE_RUDP_TRANSMIT`

### 类型 (2)

- `xrudpmessage`
- `xrudpmessagestate`

## `extlibs/xrudp/include/xrudp/noise.h`

[查看带契约注释的公共头](../../include/xrudp/noise.h)

### 函数 (8)

- `xrtRudpNoiseAllocationSize`
- `xrtRudpNoiseCreate`
- `xrtRudpNoiseCreateCipher`
- `xrtRudpNoiseDestroy`
- `xrtRudpNoiseInfo`
- `xrtRudpNoisePeerParameters`
- `xrtRudpNoiseRead`
- `xrtRudpNoiseWrite`

### 常量与宏 (4)

- `XRUDP_INITIATOR`
- `XRUDP_NOISE_MESSAGE_MAX`
- `XRUDP_NOISE_PARAMETERS_MAX`
- `XRUDP_RESPONDER`

### 类型 (3)

- `xrudpnoise`
- `xrudpnoiseconfig`
- `xrudpnoiseinfo`

## `extlibs/xrudp/include/xrudp/punch.h`

[查看带契约注释的公共头](../../include/xrudp/punch.h)

### 函数 (6)

- `xrtRudpPunchCancel`
- `xrtRudpPunchInit`
- `xrtRudpPunchNext`
- `xrtRudpPunchReject`
- `xrtRudpPunchSent`
- `xrtRudpPunchState`

### 常量与宏 (4)

- `XRUDP_PUNCH_CANDIDATES_MAX`
- `XRUDP_PUNCH_DEFAULT_TIMEOUT_MS`
- `XRUDP_PUNCH_INDICATIONS_MAX`
- `XRUDP_PUNCH_INTERVAL_US`

### 类型 (2)

- `xrudppunch`
- `xrudppunchcandidate`

## `extlibs/xrudp/include/xrudp/receive.h`

[查看带契约注释的公共头](../../include/xrudp/receive.h)

### 函数 (15)

- `xrtRudpReceiveAllocationSize`
- `xrtRudpReceiveCheck`
- `xrtRudpReceiveCheckBatch`
- `xrtRudpReceiveCreate`
- `xrtRudpReceiveDestroy`
- `xrtRudpReceiveExtend`
- `xrtRudpReceivePeek`
- `xrtRudpReceivePush`
- `xrtRudpReceivePushBatch`
- `xrtRudpReceiveRead`
- `xrtRudpReceiveReady`
- `xrtRudpReceiveReset`
- `xrtRudpReceiveRestart`
- `xrtRudpReceiveState`
- `xrtRudpReceiveStop`

### 常量与宏 (4)

- `XRUDP_FEATURE_RUDP_RECEIVE`
- `XRUDP_RECEIVE_CAPACITY_DEFAULT`
- `XRUDP_RECEIVE_CAPACITY_MAX`
- `XRUDP_RECEIVE_CAPACITY_MIN`

### 类型 (5)

- `xrudpreceive`
- `xrudpreceivebatchchange`
- `xrudpreceivechange`
- `xrudpreceiveframe`
- `xrudpreceivestate`

## `extlibs/xrudp/include/xrudp/sent.h`

[查看带契约注释的公共头](../../include/xrudp/sent.h)

### 函数 (14)

- `xrtRudpSentAbort`
- `xrtRudpSentAcknowledge`
- `xrtRudpSentAllocationSize`
- `xrtRudpSentCanRecord`
- `xrtRudpSentCanRecordAck`
- `xrtRudpSentCheckAcknowledge`
- `xrtRudpSentCreate`
- `xrtRudpSentCreateAfter`
- `xrtRudpSentDestroy`
- `xrtRudpSentDetectLoss`
- `xrtRudpSentDiscardPacket`
- `xrtRudpSentDiscardPath`
- `xrtRudpSentRecord`
- `xrtRudpSentState`

### 常量与宏 (12)

- `XRUDP_SENT_ACKED`
- `XRUDP_SENT_ACK_ELICITING`
- `XRUDP_SENT_ACK_ONLY`
- `XRUDP_SENT_CANCELLED`
- `XRUDP_SENT_CAPACITY_DEFAULT`
- `XRUDP_SENT_CAPACITY_MAX`
- `XRUDP_SENT_EXPIRED`
- `XRUDP_SENT_LOST`
- `XRUDP_SENT_MTU`
- `XRUDP_SENT_PADDING`
- `XRUDP_SENT_PROBE`
- `XRUDP_SENT_PROBE_RESERVE`

### 类型 (4)

- `xrudpackchange`
- `xrudpsenteventkind`
- `xrudpsentstate`
- `xrudpsentwindow`

## `extlibs/xrudp/include/xrudp/session.h`

[查看带契约注释的公共头](../../include/xrudp/session.h)

### 函数 (34)

- `xrtRudpSessionAbort`
- `xrtRudpSessionAllocationSize`
- `xrtRudpSessionConfigInit`
- `xrtRudpSessionCreate`
- `xrtRudpSessionDatagramChannelState`
- `xrtRudpSessionDatagramConfigure`
- `xrtRudpSessionDatagramPeek`
- `xrtRudpSessionDatagramRead`
- `xrtRudpSessionDatagramWrite`
- `xrtRudpSessionDestroy`
- `xrtRudpSessionEnablePaths`
- `xrtRudpSessionFinish`
- `xrtRudpSessionInput`
- `xrtRudpSessionMessagePeek`
- `xrtRudpSessionMessageRead`
- `xrtRudpSessionMessageWrite`
- `xrtRudpSessionPathInput`
- `xrtRudpSessionPoll`
- `xrtRudpSessionProbePath`
- `xrtRudpSessionRead`
- `xrtRudpSessionShutdown`
- `xrtRudpSessionState`
- `xrtRudpSessionStop`
- `xrtRudpSessionStreamFinish`
- `xrtRudpSessionStreamNextEvent`
- `xrtRudpSessionStreamOpen`
- `xrtRudpSessionStreamRead`
- `xrtRudpSessionStreamReset`
- `xrtRudpSessionStreamRetire`
- `xrtRudpSessionStreamState`
- `xrtRudpSessionStreamStop`
- `xrtRudpSessionStreamWrite`
- `xrtRudpSessionWrite`
- `xrtRudpStreamConfigInit`

### 常量与宏 (16)

- `XRUDP_FEATURE_RUDP_TIMING`
- `XRUDP_REPLAY_BITS`
- `XRUDP_SESSION_MESSAGE_STAGE_BYTES`
- `XRUDP_SESSION_PACKETS_MAX`
- `XRUDP_SESSION_POLL_BURST`
- `XRUDP_SESSION_STREAM_CAPACITY_MAX`
- `XRUDP_STREAM_BYTES`
- `XRUDP_STREAM_MESSAGES`
- `XRUDP_STREAM_OPENED`
- `XRUDP_STREAM_READ_DONE`
- `XRUDP_STREAM_READ_EOF`
- `XRUDP_STREAM_READ_READY`
- `XRUDP_STREAM_RETIRE_READY`
- `XRUDP_STREAM_WRITE_DONE`
- `XRUDP_STREAM_WRITE_READY`
- `XRUDP_STREAM_WRITE_STOPPED`

### 类型 (8)

- `xrudpmtustate`
- `xrudppathsendproc`
- `xrudppathstate`
- `xrudprtt`
- `xrudpsession`
- `xrudpsessionsendproc`
- `xrudpshutdownstate`
- `xrudptransmitstate`

## `extlibs/xrudp/include/xrudp/stun.h`

[查看带契约注释的公共头](../../include/xrudp/stun.h)

### 函数 (5)

- `xrtRudpStunDecode`
- `xrtRudpStunError`
- `xrtRudpStunIndication`
- `xrtRudpStunRequest`
- `xrtRudpStunResponse`

### 常量与宏 (8)

- `XRUDP_STUN_ATTRIBUTES_MAX`
- `XRUDP_STUN_BINDING_ERROR`
- `XRUDP_STUN_BINDING_INDICATION`
- `XRUDP_STUN_BINDING_REQUEST`
- `XRUDP_STUN_BINDING_SUCCESS`
- `XRUDP_STUN_HEADER_SIZE`
- `XRUDP_STUN_PACKET_MAX`
- `XRUDP_STUN_UNKNOWN_MAX`

### 类型 (1)

- `xrudpstunmessage`

## `extlibs/xrudp/include/xrudp/timing.h`

[查看带契约注释的公共头](../../include/xrudp/timing.h)

### 函数 (4)

- `xrtRudpRttInit`
- `xrtRudpRttLossDelay`
- `xrtRudpRttPto`
- `xrtRudpRttSample`

### 常量与宏 (3)

- `XRUDP_ACK_DELAY_MAX_US`
- `XRUDP_INITIAL_RTT_US`
- `XRUDP_TIMER_GRANULARITY_US`

## `extlibs/xrudp/include/xrudp/transmit.h`

[查看带契约注释的公共头](../../include/xrudp/transmit.h)

### 函数 (13)

- `xrtRudpTransmitAllocationSize`
- `xrtRudpTransmitCancel`
- `xrtRudpTransmitCreate`
- `xrtRudpTransmitDestroy`
- `xrtRudpTransmitFinish`
- `xrtRudpTransmitMarkSent`
- `xrtRudpTransmitMessageWrite`
- `xrtRudpTransmitPeek`
- `xrtRudpTransmitResolve`
- `xrtRudpTransmitRestart`
- `xrtRudpTransmitSetLimit`
- `xrtRudpTransmitState`
- `xrtRudpTransmitWrite`

### 常量与宏 (3)

- `XRUDP_TRANSMIT_CAPACITY_DEFAULT`
- `XRUDP_TRANSMIT_CAPACITY_MAX`
- `XRUDP_TRANSMIT_CAPACITY_MIN`

### 类型 (3)

- `xrudptransmit`
- `xrudptransmitchange`
- `xrudptransmitframe`

## `extlibs/xrudp/include/xrudp/wire.h`

[查看带契约注释的公共头](../../include/xrudp/wire.h)

### 函数 (8)

- `xrtRudpFrameAppend`
- `xrtRudpFrameNext`
- `xrtRudpFramesValidate`
- `xrtRudpPacketDecode`
- `xrtRudpPacketEncode`
- `xrtRudpReplayAccept`
- `xrtRudpReplayCheck`
- `xrtRudpReplayInit`

### 常量与宏 (45)

- `XRUDP_ARGUMENT`
- `XRUDP_AUTH_FAILED`
- `XRUDP_BACKPRESSURE`
- `XRUDP_CANCELLED`
- `XRUDP_CLOSED`
- `XRUDP_DATAGRAM_SEQUENCED`
- `XRUDP_DONE`
- `XRUDP_DUPLICATE`
- `XRUDP_FRAMES_MAX`
- `XRUDP_FRAME_ACK`
- `XRUDP_FRAME_CLOSE`
- `XRUDP_FRAME_DATAGRAM`
- `XRUDP_FRAME_DRAINED`
- `XRUDP_FRAME_HEADER_SIZE`
- `XRUDP_FRAME_KEY_CONFIRM`
- `XRUDP_FRAME_MAX_DATA`
- `XRUDP_FRAME_MAX_STREAMS`
- `XRUDP_FRAME_MAX_STREAM_DATA`
- `XRUDP_FRAME_OPEN`
- `XRUDP_FRAME_PADDING`
- `XRUDP_FRAME_PATH_CHALLENGE`
- `XRUDP_FRAME_PATH_RESPONSE`
- `XRUDP_FRAME_PING`
- `XRUDP_FRAME_RESET`
- `XRUDP_FRAME_SHUTDOWN`
- `XRUDP_FRAME_STOP_SENDING`
- `XRUDP_FRAME_STREAM`
- `XRUDP_IO_ERROR`
- `XRUDP_LIMIT`
- `XRUDP_MALFORMED`
- `XRUDP_MESSAGE_SIZE_MAX`
- `XRUDP_NO_MEMORY`
- `XRUDP_OK`
- `XRUDP_PACKET_DATA`
- `XRUDP_PACKET_HANDSHAKE`
- `XRUDP_PACKET_HELLO`
- `XRUDP_PACKET_PATH`
- `XRUDP_PACKET_RETRY`
- `XRUDP_PROTOCOL_MISMATCH`
- `XRUDP_REPLAY_WORDS`
- `XRUDP_STREAM_CHUNK_MAX`
- `XRUDP_STREAM_FIN`
- `XRUDP_TIMEOUT`
- `XRUDP_TOO_OLD`
- `XRUDP_TRUNCATED`

### 类型 (6)

- `xrudpframetype`
- `xrudppackettype`
- `xrudpreplay`
- `xrudpwireframe`
- `xrudpwireheader`
- `xrudpwirepacket`
