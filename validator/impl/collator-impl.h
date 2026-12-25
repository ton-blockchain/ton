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
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <utility>
#include <vector>

#include "block/block-db.h"
#include "block/block.h"
#include "block/mc-config.h"
#include "block/output-queue-merger.h"
#include "block/transaction.h"
#include "common/global-version.h"
#include "common/refcnt.hpp"
#include "interfaces/validator-manager.h"
#include "vm/cells.h"
#include "vm/cells/MerkleProof.h"
#include "vm/cells/MerkleUpdate.h"
#include "vm/dict.h"

#include "block-parse.h"
#include "fabric.h"
#include "shard.hpp"
#include "top-shard-descr.hpp"

namespace ton {

namespace validator {
using td::Ref;

// Each collator/worker owns its accounts, storage accounting and read tracking.
class CollatorBase {
  friend class Collator;

 protected:
  explicit CollatorBase(ShardIdFull shard) : shard_(shard) {
  }

  const ShardIdFull shard_;
  ton::LogicalTime start_lt = 0;
  ton::UnixTime now_ = 0;
  std::unique_ptr<vm::AugmentedDictionary> old_account_dict;
  std::map<ton::StdSmcAddress, std::unique_ptr<block::Account>> accounts;
  // Only each account's first state change is applied during processing for size estimation.
  // Remaining updates are applied in combine_account_transactions().
  std::unique_ptr<vm::AugmentedDictionary> account_dict;
  std::set<td::Bits256> account_dict_updated_accounts_;
  unsigned account_dict_ops_{0};

  std::vector<block::StoragePrices> storage_prices_;
  block::StoragePhaseConfig storage_phase_cfg_{&storage_prices_};
  block::ComputePhaseConfig compute_phase_cfg_;
  block::ActionPhaseConfig action_phase_cfg_;
  block::SerializeConfig serialize_cfg_;
  Ref<vm::Cell> shard_account_blocks_;  // ShardAccountBlocks
  int verbosity{3 * 0};
  bool full_collated_data_ = false;
  std::shared_ptr<vm::CellUsageTree> state_usage_tree_;  // used to construct Merkle update
  std::unique_ptr<block::BlockLimitStatus> block_limit_status_;
  vm::ProofStorageStat collated_data_stat;

  struct AccountStorageDict {
    bool inited = false;
    vm::MerkleProofBuilder mpb;
    vm::ProofStorageStat proof_stat;
    bool add_to_collated_data = false;
    std::vector<td::Ref<vm::Cell>> storage_stat_updates;
  };
  std::map<td::Bits256, AccountStorageDict> account_storage_dicts_;
  AccountStorageDict* current_tx_storage_dict_ = nullptr;
  // Called before its first account reads; the flag identifies a newly inserted context.
  std::function<void(const td::Bits256&, AccountStorageDict&, bool)> record_storage_dict_;

  std::function<td::Ref<vm::Cell>(const td::Bits256&)> storage_stat_cache_;
  std::vector<std::pair<td::Ref<vm::Cell>, td::uint32>> storage_stat_cache_update_;
  CollationStats stats_;
  td::ScopedRealCpuTimer work_timer_;

  block::Account* lookup_account(td::ConstBitPtr addr) const;
  td::Result<std::unique_ptr<block::Account>> make_account_from(td::ConstBitPtr addr, Ref<vm::CellSlice> account,
                                                                bool force_create, const block::Config* config);
  td::Result<block::Account*> make_account(td::ConstBitPtr addr, bool force_create, const block::Config* config);
  bool update_account_dict(const block::transaction::Transaction& trans);
  void update_account_storage_dict_info(const block::transaction::Transaction& trans);
  bool process_account_storage_dict(block::Account& account);
  td::Result<std::unique_ptr<block::transaction::Transaction>> create_ordinary_transaction(Ref<vm::Cell> msg_root,
                                                                                           block::Account* acc,
                                                                                           bool external,
                                                                                           LogicalTime after_lt);
  static td::Result<std::unique_ptr<block::transaction::Transaction>> impl_create_ordinary_transaction(
      Ref<vm::Cell> msg_root, block::Account* acc, UnixTime utime, LogicalTime lt,
      block::StoragePhaseConfig* storage_phase_cfg, block::ComputePhaseConfig* compute_phase_cfg,
      block::ActionPhaseConfig* action_phase_cfg, block::SerializeConfig* serialize_cfg, bool external,
      LogicalTime after_lt, CollationStats* stats = nullptr);
  td::Status commit_transaction(block::transaction::Transaction& trans, block::Account& acc, bool with_gas = true);
  td::Status combine_account_transactions();
  bool prepare_account_proof();
  void on_cell_loaded(const vm::LoadedCell& cell, bool& repeat_callback);
  void set_current_tx_storage_dict(const block::Account& account);
  td::Status init_account_storage_dict(block::Account& account);
};

class Collator final : public td::actor::Actor, private CollatorBase {
 public:
  static constexpr int supported_version() {
    return SUPPORTED_VERSION;
  }
  static constexpr long long supported_capabilities() {
    return ton::capCreateStatsEnabled | ton::capBounceMsgBody | ton::capReportVersion | ton::capShortDequeue |
           ton::capStoreOutMsgQueueSize | ton::capMsgMetadata | ton::capDeferMessages | ton::capFullCollatedData;
  }

 private:
  using LtCellRef = block::LtCellRef;
  using NewOutMsg = block::NewOutMsg;
  CollateParams params_;
  ton::BlockId new_id{workchainInvalid, 0, 0};
  bool busy_{false};
  bool before_split_{false};
  bool after_split_{false};
  bool after_merge_{false};
  bool want_split_{false};
  bool want_merge_{false};
  bool right_child_{false};
  bool preinit_complete{false};
  bool is_key_block_{false};
  bool block_full_{false};
  bool inbound_queues_empty_{false};
  bool libraries_changed_{false};
  bool prev_key_block_exists_{false};
  const std::vector<BlockIdExt>& prev_blocks;
  std::vector<Ref<ShardState>> prev_states;
  size_t pending_prev_states_{0};
  std::vector<Ref<BlockData>> prev_block_data;
  td::actor::ActorId<ValidatorManager> manager;
  td::Timestamp timeout_;
  td::Timestamp queue_cleanup_timeout_, external_msg_timeout_, internal_msg_timeout_;
  td::Promise<GeneratedCandidate> main_promise;
  bool allow_repeat_collation_ = false;
  ton::BlockSeqno last_block_seqno{0};
  ton::BlockSeqno prev_mc_block_seqno{0};
  ton::BlockSeqno new_block_seqno{0};
  ton::BlockSeqno prev_key_block_seqno_{0};
  int step{0};
  int pending{0};
  td::Timestamp collator_started_at_ = td::Timestamp::now();
  td::Timestamp do_collate_started_at_;
  double wait_externals_total_time_ = 0.0;
  static constexpr int max_ihr_msg_size = 65535;   // 64k
  static constexpr int max_ext_msg_size = 65535;   // 64k
  static constexpr int max_blk_sign_size = 65535;  // 64k
  static constexpr bool shard_splitting_enabled = true;
  static constexpr td::uint32 SKIP_EXTERNALS_QUEUE_SIZE = 8000;
  static constexpr int HIGH_PRIORITY_EXTERNAL = 10;  // don't skip high priority externals when queue is big

 public:
  Collator(CollateParams params, td::actor::ActorId<ValidatorManager> manager, td::CancellationToken cancellation_token,
           td::Promise<GeneratedCandidate> promise);
  ~Collator() override = default;
  bool is_busy() const {
    return busy_;
  }
  ShardId get_shard() const {
    return shard_.shard;
  }
  WorkchainId workchain() const {
    return shard_.workchain;
  }
  static constexpr td::uint32 priority() {
    return 2;
  }

  using CollatorBase::impl_create_ordinary_transaction;

 private:
  void start_up() override;
  void load_prev_states_blocks();
  void alarm() override;

  void tear_down() override;

  ton::LogicalTime max_lt;
  ton::UnixTime prev_now_;
  ton::UnixTime now_upper_limit_{~0U};
  ton::UnixTime now_lower_limit_{0};
  td::uint64 now_ms_;
  unsigned out_msg_queue_ops_{};
  Ref<MasterchainStateQ> mc_state_;
  Ref<BlockData> prev_mc_block;
  BlockIdExt mc_block_id_;
  Ref<vm::Cell> mc_state_root;
  Ref<vm::Cell> mc_block_root;
  td::BitArray<256> rand_seed_ = td::Bits256::zero();
  std::unique_ptr<block::ConfigInfo> config_;
  std::unique_ptr<block::ShardConfig> shard_conf_;
  std::map<BlockSeqno, Ref<MasterchainStateQ>> aux_mc_states_;
  std::map<ShardIdFull, td::int32> neighbor_msg_queues_limits_;
  std::vector<block::McShardDescr> neighbors_;
  std::unique_ptr<block::OutputQueueMerger> nb_out_msgs_;
  std::vector<ton::StdSmcAddress> special_smcs;
  Ref<vm::Cell> prev_block_root;
  Ref<vm::Cell> prev_state_root_, prev_state_root_pure_;
  Ref<vm::Cell> state_root;    // (new) shardchain state
  Ref<vm::Cell> state_update;  // Merkle update from prev_state_root to state_root
  Ref<vm::CellSlice> new_config_params_;
  Ref<vm::Cell> old_mparams_;
  ton::LogicalTime prev_state_lt_;
  ton::LogicalTime shards_max_end_lt_{0};
  ton::UnixTime prev_state_utime_;
  int global_id_{0};
  int global_version_{0};
  ton::BlockSeqno min_ref_mc_seqno_{~0U};
  ton::BlockSeqno vert_seqno_{~0U}, prev_vert_seqno_{~0U};
  ton::BlockIdExt prev_key_block_;
  ton::LogicalTime prev_key_block_lt_;
  bool accept_msgs_{true};
  bool shard_conf_adjusted_{false};
  bool ihr_enabled_{false};
  bool create_stats_enabled_{false};
  bool report_version_{false};
  bool skip_topmsgdescr_{false};
  bool skip_extmsg_{false};
  bool short_dequeue_records_{false};
  bool allow_same_timestamp_{false};
  bool store_dispatch_queue_balance_{false};
  bool compact_merkle_update_{false};
  bool serialize_mode_23_{false};
  td::uint64 overload_history_{0}, underload_history_{0};
  td::uint64 block_size_estimate_{};
  Ref<block::WorkchainInfo> wc_info_;
  std::vector<Ref<ShardTopBlockDescription>> shard_block_descr_;
  std::vector<Ref<ShardTopBlockDescrQ>> used_shard_block_descr_;
  std::unique_ptr<vm::Dictionary> shard_libraries_;
  Ref<vm::Cell> mc_state_extra_;
  td::RefInt256 masterchain_create_fee_, basechain_create_fee_;
  std::unique_ptr<block::BlockLimits> block_limits_;
  int block_limit_class_ = 0;
  ton::LogicalTime min_new_msg_lt{std::numeric_limits<td::uint64>::max()};
  block::CurrencyCollection total_balance_, old_total_balance_, total_validator_fees_;
  td::RefInt256 calculated_prev_global_balance_;
  block::CurrencyCollection global_balance_, old_global_balance_, import_created_{0};
  Ref<vm::Cell> recover_create_msg_, mint_msg_;
  Ref<vm::Cell> new_block;
  block::ValueFlow value_flow_{block::ValueFlow::SetZero()};
  std::unique_ptr<vm::AugmentedDictionary> fees_import_dict_;

  td::PersistentTreap<td::Bits256, td::Unit> processed_external_messages_;
  ExtMsgQueue ext_msg_queue_;
  std::optional<std::pair<td::Ref<ExtMessage>, int>> pending_ext_msg_;
  td::CancellationTokenSource ext_msg_cancellation_;

  std::priority_queue<NewOutMsg, std::vector<NewOutMsg>, std::greater<NewOutMsg>> new_msgs;
  size_t new_msgs_from_dispatch = 0;
  std::pair<ton::LogicalTime, ton::Bits256> last_proc_int_msg_, first_unproc_int_msg_;
  block::tlb::Aug_InMsgDescr aug_InMsgDescr{0};
  block::tlb::Aug_OutMsgDescr aug_OutMsgDescr{0};
  std::unique_ptr<vm::AugmentedDictionary> in_msg_dict, out_msg_dict, old_out_msg_queue_, out_msg_queue_,
      sibling_out_msg_queue_;
  std::vector<std::pair<td::Bits256, Ref<vm::CellBuilder>>> pending_in_msg_descriptors_;
  std::vector<std::pair<td::Bits256, Ref<vm::CellBuilder>>> pending_out_msg_descriptors_;
  std::map<StdSmcAddress, size_t> unprocessed_deferred_messages_;  // number of messages from dispatch queue in new_msgs
  td::uint64 out_msg_queue_size_ = 0;
  td::uint64 old_out_msg_queue_size_ = 0;
  td::uint64 out_msg_queue_size_hard_limit_ = std::numeric_limits<td::uint64>::max();
  bool have_out_msg_queue_size_in_state_ = false;
  std::unique_ptr<vm::Dictionary> ihr_pending;
  std::shared_ptr<block::MsgProcessedUptoCollection> processed_upto_, sibling_processed_upto_;
  std::unique_ptr<vm::Dictionary> block_create_stats_;
  std::map<td::Bits256, int> block_create_count_;
  unsigned block_create_total_{0};
  std::vector<ExtMessage::Hash> bad_ext_msgs_;

  std::map<td::Bits256, Ref<vm::Cell>> block_state_proofs_;
  std::vector<std::pair<BlockIdExt, vm::MerkleProofBuilder>> neighbor_proof_builders_;
  td::optional<td::BufferSlice> block_boc_hashes_;

  std::unique_ptr<ton::BlockCandidate> block_candidate;

  std::unique_ptr<vm::AugmentedDictionary> dispatch_queue_, old_dispatch_queue_;
  std::map<StdSmcAddress, td::uint32> sender_generated_messages_count_;
  unsigned dispatch_queue_ops_{0};
  std::map<StdSmcAddress, LogicalTime> last_dispatch_queue_emitted_lt_;
  bool have_unprocessed_account_dispatch_queue_ = false;
  bool dispatch_queue_total_limit_reached_ = false;
  td::uint64 defer_out_queue_size_limit_;
  td::uint64 hard_defer_out_queue_size_limit_;

  bool msg_metadata_enabled_ = false;
  bool deferring_messages_enabled_ = false;
  bool store_out_msg_queue_size_ = false;

  td::PerfWarningTimer perf_timer_;
  td::PerfLog perf_log_;
  //
  td::Result<block::Account*> make_account(td::ConstBitPtr addr, bool force_create = false);
  td::actor::ActorId<Collator> get_self() {
    return actor_id(this);
  }
  bool init_utime();
  bool init_lt();
  bool fetch_config_params();
  bool fatal_error(td::Status error);
  bool fatal_error(int err_code, std::string err_msg);
  bool fatal_error(std::string err_msg, int err_code = -666);
  void check_pending();
  void after_get_mc_state(td::Result<std::pair<Ref<MasterchainState>, BlockIdExt>> res, td::PerfLogAction token);
  void after_get_shard_state(int idx, td::Result<Ref<ShardState>> res, td::PerfLogAction token);
  void request_top_masterchain_state(BlockIdExt prev_mc_ref);
  void after_get_block_data(int idx, td::Result<Ref<BlockData>> res, td::PerfLogAction token);
  void after_get_shard_blocks(td::Result<std::vector<Ref<ShardTopBlockDescription>>> res, td::PerfLogAction token);
  void after_get_storage_stat_cache(td::Result<std::function<td::Ref<vm::Cell>(const td::Bits256&)>> res,
                                    td::PerfLogAction token);
  bool preprocess_prev_mc_state();
  bool register_mc_state(Ref<MasterchainStateQ> other_mc_state);
  bool request_aux_mc_state(BlockSeqno seqno, Ref<MasterchainStateQ>& state);
  Ref<MasterchainStateQ> get_aux_mc_state(BlockSeqno seqno) const;
  void after_get_aux_shard_state(ton::BlockIdExt blkid, td::Result<Ref<ShardState>> res, td::PerfLogAction token);
  bool fix_one_processed_upto(block::MsgProcessedUpto& proc, const ton::ShardIdFull& owner);
  bool fix_processed_upto(block::MsgProcessedUptoCollection& upto);
  void got_neighbor_msg_queues(td::Result<std::map<BlockIdExt, Ref<OutMsgQueueProof>>> R, td::PerfLogAction token);
  void got_neighbor_msg_queue(unsigned i, Ref<OutMsgQueueProof> res);
  void got_out_queue_size(size_t i, td::Result<td::uint64> res);
  void got_prev_global_balance(td::Result<td::RefInt256> res, td::PerfLogAction token);
  bool adjust_shard_config();
  bool store_shard_fees(ShardIdFull shard, const block::CurrencyCollection& fees,
                        const block::CurrencyCollection& created);
  bool store_shard_fees(Ref<block::McShardHash> descr);
  bool import_new_shard_top_blocks();
  bool register_shard_block_creators(std::vector<td::Bits256> creator_list);
  bool init_block_limits();
  bool compute_minted_amount(block::CurrencyCollection& to_mint);
  bool create_output_queue_merger();
  bool init_value_create();
  bool try_collate();
  bool do_preinit();

  td::actor::Task<> do_collate();
  td::actor::Task<> do_collate_inner();
  bool create_special_transactions();
  bool create_special_transaction(block::CurrencyCollection amount, Ref<vm::Cell> dest_addr_cell,
                                  Ref<vm::Cell>& in_msg);
  bool create_ticktock_transactions(int mask);
  bool create_ticktock_transaction(const ton::StdSmcAddress& smc_addr, ton::LogicalTime req_start_lt, int mask);
  Ref<vm::Cell> create_ordinary_transaction(Ref<vm::Cell> msg_root, td::optional<block::MsgMetadata> msg_metadata,
                                            LogicalTime after_lt, bool is_special_tx = false);
  bool check_cur_validator_set();
  bool unpack_last_mc_state();
  bool unpack_last_state();
  bool unpack_merge_last_state();
  bool unpack_one_last_state(block::ShardState& ss, BlockIdExt blkid, Ref<vm::Cell> prev_state_root);
  bool split_last_state(block::ShardState& ss);
  bool import_shard_state_data(block::ShardState& ss);
  bool add_trivial_neighbor();
  bool add_trivial_neighbor_after_merge();
  bool out_msg_queue_cleanup();
  bool dequeue_message(Ref<vm::Cell> msg_envelope, ton::LogicalTime delivered_lt);
  bool check_prev_block(const BlockIdExt& listed, const BlockIdExt& prev, bool chk_chain_len = true);
  bool check_prev_block_exact(const BlockIdExt& listed, const BlockIdExt& prev);
  bool check_this_shard_mc_info();
  bool request_neighbor_msg_queues();
  bool request_out_msg_queue_size();
  bool request_prev_global_balance();
  bool update_max_lt(ton::LogicalTime lt);
  bool is_masterchain() const {
    return shard_.is_masterchain();
  }
  int prev_block_idx(const BlockIdExt& id) const {
    for (size_t i = 0; i < prev_blocks.size(); ++i) {
      if (prev_blocks[i] == id) {
        return (int)i;
      }
    }
    return -1;
  }
  bool is_our_address(Ref<vm::CellSlice> addr_ref) const;
  bool is_our_address(ton::AccountIdPrefixFull addr_prefix) const;
  bool is_our_address(const ton::StdSmcAddress& addr) const;
  td::Status register_external_message(Ref<ExtMessage> ext_msg, int priority);
  td::actor::Task<> wait_for_external_message(td::Timestamp timeout);

  void register_new_msg(block::NewOutMsg msg);
  bool register_new_msgs(block::transaction::Transaction& trans, td::optional<block::MsgMetadata> msg_metadata);
  bool process_new_messages(bool& enqueue_only);
  const char* check_message_deferring(const block::NewOutMsg& msg, const StdSmcAddress& src_addr,
                                      std::map<StdSmcAddress, td::uint32>& sender_generated_messages_count,
                                      bool has_unprocessed_deferred_messages, td::uint64 out_msg_queue_size,
                                      size_t new_msgs_from_dispatch, bool is_special = false);
  int process_one_new_message(block::NewOutMsg msg, bool enqueue_only = false, Ref<vm::Cell>* is_special = nullptr);
  bool process_inbound_internal_messages();
  bool precheck_inbound_message(Ref<vm::CellSlice> msg, ton::LogicalTime lt);
  bool process_inbound_message(Ref<vm::CellSlice> msg, ton::LogicalTime lt, td::ConstBitPtr key, int src_nb_idx);
  td::actor::Task<> process_external_and_new_messages();
  td::actor::Task<bool> process_inbound_external_messages();
  int process_external_message(Ref<vm::Cell> msg);
  bool process_dispatch_queue();
  bool process_deferred_message(Ref<vm::CellSlice> enq_msg, StdSmcAddress src_addr, LogicalTime lt,
                                td::optional<block::MsgMetadata>& msg_metadata);
  bool enqueue_message(block::NewOutMsg msg, td::RefInt256 fwd_fees_remaining, StdSmcAddress src_addr,
                       bool defer = false);
  bool enqueue_transit_message(Ref<vm::Cell> msg, Ref<vm::Cell> old_msg_env, ton::AccountIdPrefixFull prev_prefix,
                               ton::AccountIdPrefixFull cur_prefix, ton::AccountIdPrefixFull dest_prefix,
                               td::RefInt256 fwd_fee_remaining, td::optional<block::MsgMetadata> msg_metadata,
                               td::optional<LogicalTime> emitted_lt, bool from_dispatch_queue);
  bool delete_out_msg_queue_msg(td::ConstBitPtr key);
  bool insert_in_msg(Ref<vm::Cell> in_msg);
  bool flush_in_msg_descriptors();
  bool insert_out_msg(Ref<vm::Cell> out_msg);
  bool insert_out_msg(Ref<vm::Cell> out_msg, td::ConstBitPtr msg_hash);
  bool flush_out_msg_descriptors();
  bool register_out_msg_queue_op(bool force = false);
  bool register_dispatch_queue_op(bool force = false);
  bool update_min_mc_seqno(ton::BlockSeqno some_mc_seqno);
  td::actor::Task<bool> combine_account_transactions();
  bool update_public_libraries();
  bool update_account_public_libraries(Ref<vm::Cell> orig_libs, Ref<vm::Cell> final_libs, const td::Bits256& addr);
  bool add_public_library(td::ConstBitPtr key, td::ConstBitPtr addr, Ref<vm::Cell> library);
  bool remove_public_library(td::ConstBitPtr key, td::ConstBitPtr addr);
  bool check_block_overload();
  bool update_block_creator_count(td::ConstBitPtr key, unsigned shard_incr, unsigned mc_incr);
  int creator_count_outdated(td::ConstBitPtr key, vm::CellSlice& cs);
  bool update_block_creator_stats();
  bool create_mc_state_extra();
  bool create_shard_state();
  td::Result<Ref<vm::Cell>> get_config_data_from_smc(const ton::StdSmcAddress& cfg_addr);
  bool try_fetch_new_config(const ton::StdSmcAddress& cfg_addr, Ref<vm::Cell>& new_config);
  bool update_processed_upto();
  bool compute_out_msg_queue_info(Ref<vm::Cell>& out_msg_queue_info);
  bool compute_total_balance();
  bool store_master_ref(vm::CellBuilder& cb);
  bool store_prev_blk_ref(vm::CellBuilder& cb, bool after_merge);
  bool store_zero_state_ref(vm::CellBuilder& cb);
  bool store_version(vm::CellBuilder& cb) const;
  bool create_block_info(Ref<vm::Cell>& block_info);
  bool check_value_flow();
  bool create_block_extra(Ref<vm::Cell>& block_extra);
  bool update_shard_config(const block::WorkchainSet& wc_set, const block::CatchainValidatorsConfig& ccvc,
                           bool update_cc);
  bool create_mc_block_extra(Ref<vm::Cell>& mc_block_extra);
  bool create_block();

  Ref<vm::Cell> collate_shard_block_descr_set();
  bool prepare_proofs();
  struct CollatedData;
  bool prepare_collated_data(CollatedData& data);
  td::actor::Task<bool> create_block_candidate();
  bool publish_block_candidate(td::BufferSlice blk_slice, td::BufferSlice cdata_slice);
  void return_block_candidate();
  bool update_last_proc_int_msg(const std::pair<ton::LogicalTime, ton::Bits256>& new_lt_hash);

  td::CancellationToken cancellation_token_;
  bool check_cancelled();

 public:
  static td::uint32 get_skip_externals_queue_size();
  static int history_weight(td::uint64 history);

 private:
  td::ScopedRealCpuTimer work_timer_total_;
  // Set by fatal_error(); tear_down() reports the failed attempt from it, so the stats emission
  // does not have to happen inside the error path itself.
  std::optional<td::Status> failed_with_;

  void finalize_stats();

  struct VirtualShards;
  std::shared_ptr<VirtualShards> virtual_shards_;
  td::Status init_virtual_shards();
  td::actor::Task<bool> process_virtual_externals();
  td::actor::Task<bool> process_virtual_internals();
  td::actor::Task<bool> process_virtual_messages(bool& enqueue_only);
  bool virtual_shard_budget_exhausted(unsigned cls, bool need_stop = true);
  td::Result<std::unique_ptr<block::transaction::Transaction>> create_virtual_transaction(Ref<vm::Cell> msg_root,
                                                                                          const StdSmcAddress& addr,
                                                                                          bool external,
                                                                                          LogicalTime after_lt);
  td::actor::Task<> finalize_virtual_accounts();
  td::Result<Ref<vm::DataCell>> generate_virtual_update();
  void collect_virtual_proofs(std::vector<Ref<vm::Cell>>& storage_roots);
};

}  // namespace validator

}  // namespace ton
