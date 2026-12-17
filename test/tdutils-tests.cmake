# Each benchmark calibrates its own workload and can take tens of seconds.
ton_stress_group(test-tdutils hash-map-threaded Test_ConcurrentHashMap_BenchmarkThreaded)
ton_stress_group(test-tdutils hash-map-single Test_ConcurrentHashMap_BenchmarkSingleThread)
ton_stress_group(test-tdutils crc32c Test_Crypto_crc32c_benchmark)
ton_stress_group(test-tdutils sip-hash Test_Crypto_sip_hash13_benchmark)
ton_stress_group(test-tdutils logging Test_Log_TsLogger)
ton_stress_group(test-tdutils pq Test_CryptoPQ_generated_slow)

if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Both tests use the same file and wait for timestamp changes.
  ton_stress_group(test-tdutils file-times
    Test_Misc_update_atime_saves_mtime
    Test_Misc_update_atime_change_atime)
endif()

ton_stress_group(test-tdutils concurrency
  Test_HazardPointers_stress
  Test_Misc_TsListConcurrent
  Test_Misc_errno_tls_bug
  Test_Misc_Time
  Test_SeqlockCache_ConcurrentReplacement
  Test_SpscRing_WrapStress
  Test_SpscRing_Concurrent)
ton_stress_group(test-tdutils queues
  Test_OneValue_stress
  Test_MpmcQueue_multi_thread
  Test_MpmcEagerWaiter_stress_one_one
  Test_MpmcEagerWaiter_stress_multi
  Test_MpmcSleepyWaiter_stress_multi
  Test_MpscLinkQueue_multi_thread
  Test_StealingQueue_simple)

ton_correctness_group(test-tdutils)
