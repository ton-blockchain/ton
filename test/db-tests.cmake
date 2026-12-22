# The lowercase SHA benchmarks are part of the default suite despite the -Bench filter.
ton_stress_group(test-db sha Test_Cell_sha_benchmark)
ton_stress_group(test-db sha-threaded Test_Cell_sha_benchmark_threaded)

ton_stress_group(test-db dynamic-boc-random Test_TonDb_DynamicBocRandomCompression)
ton_stress_group(test-db dynamic-boc-fixed Test_TonDb_DynamicBocFixedCompression)
ton_stress_group(test-db dynamic-boc-threads Test_TonDb_DynamicBocUncompressedThreads)
ton_stress_group(test-db dynamic-boc-actors Test_TonDb_DynamicBocUncompressedActors)
ton_stress_group(test-db dynamic-boc2 Test_TonDb_DynamicBoc2)
ton_stress_group(test-db dynamic-boc-hint Test_TonDb_DynamicBocHint)
ton_stress_group(test-db deserialize-baseline Test_TonDb_BocDeserializerBaseline)
ton_stress_group(test-db deserialize-lazy
  Test_TonDb_BocDeserializerSimple
  Test_TonDb_BocDeserializerSimpleThreads)

ton_stress_group(test-db merkle
  Test_Cell_MerkleProof
  Test_Cell_MerkleProofCombine
  Test_Cell_MerkleProofCombineArray
  Test_Cell_MerkleUpdate
  Test_Cell_MerkleUpdateCombine
  Test_Cell_MerkleUpdateArray
  Test_Cell_MerkleUpdateCombineArray)
ton_stress_group(test-db large-cells
  Test_TonDb_CompactArray
  Test_TonDb_StackOverflow
  Test_TonDb_LargeBocSerializer
  Test_Ref_AtomicRef)

ton_correctness_group(test-db)
