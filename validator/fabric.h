/*
    This file is part of TON Blockchain Library.

    TON Blockchain Library is free software: you can redistribute it and/or modify
    it under the terms of the GNU Lesser General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    TON Blockchain Library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public License
    along with TON Blockchain Library.  If not, see <http://www.gnu.org/licenses/>.

    Copyright 2017-2020 Telegram Systems LLP
*/
#pragma once

#include "interfaces/db.h"
#include "interfaces/validator-manager.h"
#include "td/actor/coro_utils.h"
#include "td/utils/CancellationToken.h"
#include "td/utils/PersistentTreap.h"
#include "td/utils/optional.h"

#include "candidate-roots.h"
#include "validator.h"
namespace ton {

namespace validator {

struct GeneratedCandidate {
  BlockCandidate candidate;
  // Monotonic completion time captured by the collator.
  // Zero means an older or synthetic producer did not provide the timestamp.
  double collated_at_monotonic = 0.0;
  td::PersistentTreap<td::Bits256, td::Unit> processed_external_messages = {};
  td::optional<td::BufferSlice> boc_hashes = {};
  CandidateRootsRef roots = {};

  GeneratedCandidate clone() const {
    return GeneratedCandidate{
        .candidate = candidate.clone(),
        .collated_at_monotonic = collated_at_monotonic,
        .processed_external_messages = processed_external_messages,
        .boc_hashes = boc_hashes.clone(),
        .roots = roots,
    };
  }
};

struct CollateParams {
  ShardIdFull shard;
  BlockIdExt min_masterchain_block_id = {};
  std::vector<BlockIdExt> prev;
  bool is_hardfork = false;
  bool is_fake = false;
  Ed25519_PublicKey creator{td::Bits256::zero()};
  td::Ref<block::ValidatorSet> validator_set = {};
  td::Ref<CollatorOptions> collator_opts = {};
  adnl::AdnlNodeIdShort collator_node_id = adnl::AdnlNodeIdShort::zero();
  // First slot of the producer's leader window: no head start over the previous producer's handoff.
  bool first_in_window = false;
  int attempt_idx = 0;
  td::optional<double> utime = {};
  td::Timestamp hard_timeout = td::Timestamp::in(10.0);
  td::Timestamp soft_timeout = {};
  td::Timestamp wait_externals_until = {};

  // Optional - if empty, blocks and states are taken from manager
  // If not empty, should be the same size as prev
  std::vector<Ref<BlockData>> prev_block_data = {};
  std::vector<Ref<vm::Cell>> prev_block_state_roots = {};

  // Optional deterministic block seed for replay/benchmark tooling. Normal
  // production callers leave it empty and retain the collator's random seed.
  td::optional<td::Bits256> rand_seed = {};

  // External messages from this set will be dropped
  // Collator adds new processed messages and returns the new set
  td::PersistentTreap<td::Bits256, td::Unit> processed_external_messages = {};
};

struct ValidateParams {
  ShardIdFull shard;
  BlockIdExt min_masterchain_block_id = {};
  std::vector<BlockIdExt> prev;
  td::Ref<block::ValidatorSet> validator_set = {};
  PublicKeyHash local_validator_id = PublicKeyHash::zero();

  bool is_fake = false;
  bool require_full_collated_data = false;
  bool parallel_validation = false;

  // Optional - if empty, states are taken from manager
  // If not empty, should be the same size as prev
  std::vector<Ref<vm::Cell>> prev_block_state_roots = {};

  // Optional roots retained from candidate deserialization
  CandidateRootsRef candidate_roots = {};

  td::CancellationToken cancellation_token = {};
};

td::actor::ActorOwn<Db> create_db_actor(td::actor::ActorId<ValidatorManager> manager, std::string db_root_,
                                        td::Ref<ValidatorManagerOptions> opts);
td::actor::ActorOwn<LiteServerCache> create_liteserver_cache_actor(td::actor::ActorId<ValidatorManager> manager,
                                                                   std::string db_root);

td::Result<td::Ref<BlockData>> create_block(BlockIdExt block_id, td::BufferSlice data, td::Ref<vm::Cell> root = {});
td::Result<td::Ref<BlockData>> create_block(BlockIdExt block_id, block::BlockDataWithHashes data,
                                            td::Ref<vm::Cell> root = {});
td::Result<td::Ref<Proof>> create_proof(BlockIdExt masterchain_block_id, td::BufferSlice proof);
td::Result<td::Ref<ProofLink>> create_proof_link(BlockIdExt block_id, td::BufferSlice proof);
td::Result<td::Ref<ShardState>> create_shard_state(BlockIdExt block_id, td::BufferSlice data);
td::Result<td::Ref<ShardState>> create_shard_state(BlockIdExt block_id, td::Ref<vm::Cell> root_cell);
td::Result<BlockHandle> create_block_handle(td::BufferSlice data);
td::Result<BlockHandle> create_block_handle(td::Slice data);
td::Result<ConstBlockHandle> create_temp_block_handle(td::BufferSlice data);
BlockHandle create_empty_block_handle(BlockIdExt id);
td::Result<td::Ref<ExtMessage>> create_ext_message(td::BufferSlice data, block::SizeLimitsConfig::ExtMsgLimits limits);
td::Result<std::vector<td::Ref<ShardTopBlockDescription>>> create_new_shard_block_descriptions(td::BufferSlice data);

void run_accept_block_query(BlockIdExt id, td::Ref<BlockData> data, std::vector<BlockIdExt> prev,
                            td::Ref<block::ValidatorSet> validator_set, td::Ref<block::BlockSignatureSet> signatures,
                            bool apply, td::actor::ActorId<ValidatorManager> manager, td::Promise<td::Unit> promise);
void run_fake_accept_block_query(BlockIdExt id, td::Ref<BlockData> data, std::vector<BlockIdExt> prev,
                                 td::Ref<block::ValidatorSet> validator_set,
                                 td::actor::ActorId<ValidatorManager> manager, td::Promise<td::Unit> promise);
void run_hardfork_accept_block_query(BlockIdExt id, td::Ref<BlockData> data,
                                     td::actor::ActorId<ValidatorManager> manager, td::Promise<td::Unit> promise);
void run_broadcast_only_accept_block_query(BlockIdExt id, td::Ref<BlockData> data, std::vector<BlockIdExt> prev,
                                           td::Ref<block::ValidatorSet> validator_set,
                                           td::Ref<block::BlockSignatureSet> signatures,
                                           td::Ref<block::BlockSignatureSet> approve_signatures,
                                           bool send_block_broadcast, td::actor::ActorId<ValidatorManager> manager,
                                           td::Promise<td::Unit> promise);
void run_apply_block_query(BlockIdExt id, td::Ref<BlockData> block, BlockIdExt masterchain_block_id,
                           td::actor::ActorId<ValidatorManager> manager, td::Timestamp timeout,
                           td::Promise<td::Unit> promise);
void run_check_proof_query(BlockIdExt id, td::Ref<Proof> proof, td::actor::ActorId<ValidatorManager> manager,
                           td::Timestamp timeout, td::Promise<BlockHandle> promise, bool skip_check_signatures = false);
void run_check_proof_query(BlockIdExt id, td::Ref<Proof> proof, td::actor::ActorId<ValidatorManager> manager,
                           td::Timestamp timeout, td::Promise<BlockHandle> promise,
                           td::Ref<MasterchainState> rel_masterchain_state, bool skip_check_signatures = false);
void run_check_proof_query(BlockIdExt id, td::Ref<Proof> proof, td::actor::ActorId<ValidatorManager> manager,
                           td::Timestamp timeout, td::Promise<BlockHandle> promise,
                           td::Ref<ProofLink> rel_key_block_proof, bool skip_check_signatures = false);
void run_check_proof_link_query(BlockIdExt id, td::Ref<ProofLink> proof, td::actor::ActorId<ValidatorManager> manager,
                                td::Timestamp timeout, td::Promise<BlockHandle> promise);
void run_validate_query(BlockCandidate candidate, ValidateParams params, td::actor::ActorId<ValidatorManager> manager,
                        td::Timestamp timeout, td::Promise<ValidateCandidateResult> promise);
void run_collate_query(CollateParams params, td::actor::ActorId<ValidatorManager> manager,
                       td::CancellationToken cancellation_token, td::Promise<GeneratedCandidate> promise);
void run_liteserver_query(td::BufferSlice data, td::actor::ActorId<ValidatorManager> manager,
                          td::actor::ActorId<LiteServerCache> cache, td::Promise<td::BufferSlice> promise);
void run_fetch_account_state(
    WorkchainId wc, StdSmcAddress addr, td::actor::ActorId<ValidatorManager> manager,
    td::Promise<std::tuple<td::Ref<vm::CellSlice>, UnixTime, LogicalTime, std::unique_ptr<block::ConfigInfo>>> promise);
td::actor::Task<std::tuple<td::Ref<vm::CellSlice>, UnixTime, LogicalTime, std::unique_ptr<block::ConfigInfo>>>
run_fetch_account_state(WorkchainId wc, StdSmcAddress addr, td::actor::ActorId<ValidatorManager> manager);
void run_validate_shard_block_description(td::BufferSlice data, BlockHandle masterchain_block,
                                          td::Ref<MasterchainState> masterchain_state,
                                          td::actor::ActorId<ValidatorManager> manager, td::Timestamp timeout,
                                          td::Promise<td::Ref<ShardTopBlockDescription>> promise, bool is_fake = false);

td::actor::Task<td::BufferSlice> generate_shard_block_description(BlockIdExt block_id,
                                                                  Ref<block::BlockSignatureSet> signatures,
                                                                  td::Timestamp timeout,
                                                                  td::actor::ActorId<ValidatorManager> manager);

}  // namespace validator

}  // namespace ton
