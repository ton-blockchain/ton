# Reserve 500 consecutive ports per group for ADNL and raw endpoints, plus
# the matching range 1000 ports higher for QUIC. Keep both ranges disjoint.
ton_stress_group(test-quic-sender repeated-restart
  Test_QuicSender_RestartResponderRepeatedly
  ARGS --port 21500)

ton_stress_group(test-quic-sender restart
  Test_QuicSender_RestartSender
  Test_QuicSender_RestartResponder
  Test_QuicSender_RestartSenderNewPort
  Test_QuicSender_RestartResponderNewPort
  ARGS --port 23000)

ton_stress_group(test-quic-sender memory
  Test_QuicMemory_InFlightQueryHoldsInflightBudget
  Test_QuicMemory_InflightChargeSurvivesPeerStreamTeardown
  Test_QuicMemory_InflightChargeSurvivesConnectionClose
  Test_QuicMemory_TinyMessagesHoldRequestOverheadUntilDelivered
  Test_QuicMemory_InFlightMessageHeldUntilDelivered
  Test_QuicMemory_TrustedInflightReserveAdmitsTrustedUnderUntrustedSaturation
  Test_QuicMemory_TrustedInflightPoolIsFinite
  Test_QuicMemory_ZeroUntrustedBufferedPoolIsUnlimited
  Test_QuicMemory_EvictsLeastRecentlyActiveOverConnectionCap
  Test_QuicMemory_RunningQuerySurvivesStreamTimeout
  ARGS --port 23500)

ton_stress_group(test-quic-sender flood
  Test_QuicFlood_ChurnCloseDiscouragesThenThrottlesReconnect
  Test_QuicFlood_UntrustedInactivityClose
  Test_QuicFlood_DeadlineKilledStreamsDoNotChurn
  Test_QuicFlood_PendingStreamDeadlineHonorsTrustClass
  Test_QuicFlood_ReservedOnlyKeepsTrustedShedsUntrusted
  Test_QuicFlood_TrustedPeerKeepsWorkingUnderUntrustedFlood
  ARGS --port 25000)

ton_stress_group(test-quic-sender handshake
  Test_QuicHandshake_DeadlineClosesStuckHalfOpen
  Test_QuicHandshake_GlobalCapDoesNotLockOutHonestPeers
  Test_QuicSniDispatch_UnknownSniFailsHandshake
  Test_QuicSender_WrongPublicKey
  Test_QuicSender_TlsKeyMismatchDoesNotPoisonOutboundPath
  ARGS --port 29000)

ton_stress_group(test-quic-sender deadlines
  Test_QuicSender_ResponseTimeout
  Test_QuicSender_NoResponseTimeout
  Test_QuicSender_ConnectionWaiterDeadlines
  Test_QuicSender_ConnectionWaiterLimitCountsLiveCallers
  ARGS --port 25500)

ton_stress_group(test-quic-sender streams
  Test_QuicSender_ManyNodes
  Test_QuicSender_ManyStreams
  Test_QuicSender_MoreThan1024SequentialQueries
  Test_QuicStreamLimits_MoreThan1024SequentialStreamsWorkWithSmallLimit
  ARGS --port 27000)

# Keep the large transfers together so they cannot skew each other's
# bandwidth and fairness assertions when CTest schedules groups in parallel.
ton_stress_group(test-quic-sender bandwidth
  Test_QuicIngressShaper_SustainedRateBoundedWithoutWindowPin
  Test_QuicIngressShaper_ShapedUploadsConvergeWhileTrustedRacesAhead
  Test_QuicStreamLimits_BareSendQueryHasDefaultAnswerCap
  Test_QuicSender_LargeScale
  Test_QuicFairness_TwoConnectionsFairBandwidth
  Test_QuicFairness_MultipleStreamsFairBandwidth
  Test_QuicFairness_ManyConnectionsNoStarvation
  ARGS --port 27500)

ton_correctness_group(test-quic-sender ARGS --port 21000)
