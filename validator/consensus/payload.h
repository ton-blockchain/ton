/*
 * Copyright (c) 2024-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */

#pragma once

#include "auto/tl/ton_api.h"
#include "td/utils/Status.h"
#include "validator/candidate-roots.h"

namespace ton::validator::consensus {

struct DeserializedPayload {
  BlockSeqno block_seqno;
  td::Bits256 root_hash;
  block::BlockDataWithHashes data;
  td::BufferSlice collated_data;
  CandidateRootsRef roots;
};

td::Result<td::BufferSlice> serialize_payload(const DeserializedPayload& payload);
td::Result<DeserializedPayload> deserialize_payload(td::Slice data, int max_decompressed_data_size);

}  // namespace ton::validator::consensus
