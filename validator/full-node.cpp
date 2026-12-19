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
#include <algorithm>
#include <cstdio>
#include <memory>
#include <utility>

#include "auto/tl/ton_api_json.h"
#include "common/delay.h"
#include "impl/out-msg-queue-proof.hpp"
#include "interfaces/validator-full-id.h"
#include "net/download-archive-slice.hpp"
#include "net/download-block-new.hpp"
#include "net/download-next-blocks.hpp"
#include "net/download-proof.hpp"
#include "net/download-state.hpp"
#include "net/get-next-key-blocks.hpp"
#include "td/actor/MultiPromise.h"
#include "td/actor/coro_utils.h"
#include "td/utils/JsonBuilder.h"
#include "td/utils/Random.h"
#include "tl/tl_json.h"
#include "ton/ton-io.hpp"
#include "ton/ton-tl.hpp"

#include "full-node.h"
#include "full-node.hpp"

DEFINE_LOG_CATEGORY(full_node, VERBOSITY_NAME(INFO))

namespace ton {

namespace validator {

namespace fullnode {

namespace {

constexpr td::uint64 k_plumtree_stats_file_limit = 128 << 20;

const char *broadcast_overlay_name(BroadcastSource source) {
  switch (source) {
    case BroadcastSource::public_overlay:
      return "public";
    case BroadcastSource::protected_overlay:
      return "protected";
    case BroadcastSource::consensus_overlay:
      return "private";
    case BroadcastSource::custom_overlay:
      return "custom";
  }
  UNREACHABLE();
}

template <class T>
bool write_jsonl(std::ofstream &file, const T &value, const char *name) {
  auto s = td::json_encode<std::string>(td::ToJson(value), false);
  std::erase_if(s, [](char c) { return c == '\n' || c == '\r'; });
  file << s << "\n";
  file.flush();
  if (file.fail()) {
    VLOG(full_node, WARNING) << "Failed to write " << name << " to file";
    return false;
  }
  return true;
}

}  // namespace

static const double INACTIVE_SHARD_TTL = (double)overlay::Overlays::overlay_peer_ttl() + 60.0;
static constexpr double MAX_PUBLIC_OVERLAY_WARMUP_PERIOD = 600.0;
static constexpr double PUBLIC_OVERLAY_WARMUP_ELECTION_FRACTION = 0.8;

static constexpr double public_overlay_warmup_period(double elections_end_before) {
  double election_aware_period = elections_end_before * PUBLIC_OVERLAY_WARMUP_ELECTION_FRACTION;
  return std::min(MAX_PUBLIC_OVERLAY_WARMUP_PERIOD, election_aware_period);
}

void FullNodeImpl::add_permanent_key(PublicKeyHash key, td::Promise<td::Unit> promise) {
  if (local_keys_.count(key)) {
    promise.set_value(td::Unit());
    return;
  }

  local_keys_.insert(key);
  update_custom_overlays();

  if (sign_cert_by_.is_zero()) {
    for (auto &x : all_validators_) {
      if (x == key) {
        sign_cert_by_ = key;
      }
    }
  }
  update_protected_and_public_overlays();
  promise.set_value(td::Unit());
}

void FullNodeImpl::del_permanent_key(PublicKeyHash key, td::Promise<td::Unit> promise) {
  if (!local_keys_.count(key)) {
    promise.set_value(td::Unit());
    return;
  }
  local_keys_.erase(key);
  update_validator_telemetry_collector();
  update_custom_overlays();

  if (sign_cert_by_ == key) {
    sign_cert_by_ = PublicKeyHash::zero();

    for (auto &x : all_validators_) {
      if (local_keys_.count(x)) {
        sign_cert_by_ = x;
      }
    }
  }
  update_protected_and_public_overlays();
  promise.set_value(td::Unit());
}

void FullNodeImpl::add_collator_adnl_id(adnl::AdnlNodeIdShort id) {
  if (++local_collator_nodes_[id] == 1) {
    update_custom_overlays();
    update_protected_and_public_overlays();
  }
}

void FullNodeImpl::del_collator_adnl_id(adnl::AdnlNodeIdShort id) {
  auto it = local_collator_nodes_.find(id);
  if (it == local_collator_nodes_.end() || --it->second != 0) {
    return;
  }
  local_collator_nodes_.erase(it);
  update_custom_overlays();
  update_protected_and_public_overlays();
}

void FullNodeImpl::initial_config_loaded() {
  initial_config_loaded_ = true;
  update_protected_and_public_overlays();
}

void FullNodeImpl::sign_shard_overlay_certificate(ShardIdFull shard_id, PublicKeyHash signed_key, td::uint32 expiry_at,
                                                  td::uint32 max_size, td::Promise<td::BufferSlice> promise) {
  if (!shards_.contains(shard_id)) {
    promise.set_error(td::Status::Error(ErrorCode::error, "shard not found"));
    return;
  }
  if (sign_cert_by_.is_zero()) {
    promise.set_error(td::Status::Error("Node has no key with signing authority"));
    return;
  }

  auto id = create_hash_tl_object<ton_api::tonNode_shardPublicOverlayId>(shard_id.workchain, shard_id.shard,
                                                                         zero_state_file_hash_);
  td::BufferSlice id_data{32};
  id_data.as_slice().copy_from(as_slice(id));
  auto overlay_id = overlay::OverlayIdFull{std::move(id_data)}.compute_short_id();
  ton::overlay::Certificate cert{sign_cert_by_, static_cast<td::int32>(expiry_at), max_size,
                                 overlay::CertificateFlags::Trusted | overlay::CertificateFlags::AllowFec,
                                 td::BufferSlice{}};
  auto to_sign = cert.to_sign(overlay_id, signed_key);
  td::actor::send_closure(
      keyring_, &ton::keyring::Keyring::sign_add_get_public_key, sign_cert_by_, std::move(to_sign),
      [expiry_at, max_size,
       promise = std::move(promise)](td::Result<std::pair<td::BufferSlice, PublicKey>> result) mutable {
        if (result.is_error()) {
          promise.set_error(result.move_as_error_prefix("failed to create certificate: failed to sign: "));
          return;
        }
        auto [signature, public_key] = result.move_as_ok();
        promise.set_value(create_serialize_tl_object<ton_api::overlay_certificate>(
            public_key.tl(), static_cast<td::int32>(expiry_at), max_size, std::move(signature)));
      });
}

void FullNodeImpl::import_shard_overlay_certificate(ShardIdFull shard_id, PublicKeyHash signed_key,
                                                    std::shared_ptr<ton::overlay::Certificate> cert,
                                                    td::Promise<td::Unit> promise) {
  auto it = shards_.find(shard_id);
  if (it == shards_.end() || it->second.actor.empty()) {
    promise.set_error(td::Status::Error(ErrorCode::error, "shard not found"));
    return;
  }
  td::actor::send_closure(it->second.actor, &FullNodeShard::import_overlay_certificate, signed_key, cert,
                          std::move(promise));
}

void FullNodeImpl::update_adnl_id(adnl::AdnlNodeIdShort adnl_id, td::Promise<td::Unit> promise) {
  adnl_id_ = adnl_id;
  update_protected_and_public_overlays();

  td::MultiPromise mp;
  auto ig = mp.init_guard();
  ig.add_promise(std::move(promise));

  for (auto &s : shards_) {
    if (!s.second.actor.empty()) {
      td::actor::send_closure(s.second.actor, &FullNodeShard::update_adnl_id, adnl_id, ig.get_promise());
    }
  }

  update_custom_overlays();
}

void FullNodeImpl::add_custom_overlay(CustomOverlayParams params, td::Promise<td::Unit> promise) {
  if (params.nodes_.empty()) {
    promise.set_error(td::Status::Error("list of nodes is empty"));
    return;
  }
  std::string name = params.name_;
  if (custom_overlays_.count(name)) {
    promise.set_error(td::Status::Error(PSTRING() << "duplicate custom overlay name \"" << name << "\""));
    return;
  }
  // QUIC shares connections across overlays, so each peer must have a consistent address.
  for (const auto &[id, endpoint] : params.quic_endpoints_) {
    for (const auto &[other_name, other] : custom_overlays_) {
      const auto &addresses = other.params_.quic_endpoints_;
      if (auto it = addresses.find(id); it != addresses.end() && it->second != endpoint) {
        promise.set_error(
            td::Status::Error(PSTRING() << "QUIC endpoint for " << id << " conflicts with overlay " << other_name));
        return;
      }
    }
  }
  VLOG(full_node, WARNING) << "Adding custom overlay \"" << name << "\", " << params.nodes_.size() << " nodes";
  auto &p = custom_overlays_[name];
  p.params_ = std::move(params);
  update_custom_overlay(p);
  promise.set_result(td::Unit());
}

void FullNodeImpl::del_custom_overlay(std::string name, td::Promise<td::Unit> promise) {
  auto it = custom_overlays_.find(name);
  if (it == custom_overlays_.end()) {
    promise.set_error(td::Status::Error(PSTRING() << "no such overlay \"" << name << "\""));
    return;
  }
  custom_overlays_.erase(it);
  promise.set_result(td::Unit());
}

void FullNodeImpl::initial_read_complete(BlockHandle top_handle) {
  CHECK(!handle_);
  handle_ = std::move(top_handle);
  sync_promise_ = [SelfId = actor_id(this)](td::Result<td::Unit> R) {
    R.ensure();
    td::actor::send_closure(SelfId, &FullNodeImpl::sync_completed);
  };
  get_next_blocks_loop().start().detach_ensure("get_next_blocks_loop");

  sync_completed_at_ = td::Timestamp::in(opts_.initial_sync_delay_);
  alarm_timestamp().relax(sync_completed_at_);
}

void FullNodeImpl::on_new_masterchain_block(td::Ref<MasterchainState> state, std::set<ShardIdFull> shards_to_monitor) {
  if (!client_.empty()) {
    return;
  }
  CHECK(shards_to_monitor.count(ShardIdFull(masterchainId)));
  last_masterchain_state_ = state;
  std::set<ShardIdFull> all_shards;
  std::set<ShardIdFull> new_active;
  all_shards.insert(ShardIdFull(masterchainId));
  std::set<WorkchainId> workchains;
  wc_monitor_min_split_ = state->monitor_min_split_depth(basechainId);
  auto cut_shard = [&](ShardIdFull shard) -> ShardIdFull {
    return wc_monitor_min_split_ < shard.pfx_len() ? shard_prefix(shard, wc_monitor_min_split_) : shard;
  };
  for (auto &info : state->get_shards()) {
    workchains.insert(info->shard().workchain);
    ShardIdFull shard = cut_shard(info->shard());
    while (true) {
      all_shards.insert(shard);
      if (shard.pfx_len() == 0) {
        break;
      }
      shard = shard_parent(shard);
    }
  }
  for (const auto &[wc, winfo] : state->get_workchain_list()) {
    if (!workchains.contains(wc) && winfo->active && winfo->enabled_since <= state->get_unix_time()) {
      all_shards.insert(ShardIdFull(wc));
    }
  }
  for (ShardIdFull shard : shards_to_monitor) {
    shard = cut_shard(shard);
    while (true) {
      new_active.insert(shard);
      if (shard.pfx_len() == 0) {
        break;
      }
      shard = shard_parent(shard);
    }
  }

  for (auto it = shards_.begin(); it != shards_.end();) {
    if (all_shards.contains(it->first)) {
      ++it;
    } else {
      it = shards_.erase(it);
    }
  }
  for (ShardIdFull shard : all_shards) {
    bool active = new_active.contains(shard);
    bool overlay_exists = !shards_[shard].actor.empty();
    if (active || overlay_exists || network_mode_ != NetworkMode::Public) {
      update_shard_actor(shard, active);
    }
  }

  for (auto &[_, shard_info] : shards_) {
    if (!shard_info.active && shard_info.delete_at && shard_info.delete_at.is_in_past()) {
      shard_info.actor = {};
      shard_info.delete_at = td::Timestamp::never();
    }
  }

  last_monitoring_shards_.clear();
  for (ShardIdFull shard : shards_to_monitor) {
    last_monitoring_shards_.insert(cut_shard(shard));
  }
  update_protected_and_public_overlays();
  update_validator_telemetry_collector();
  update_plumtree_stats_collector();
}

void FullNodeImpl::update_shard_actor(ShardIdFull shard, bool active) {
  CHECK(client_.empty());
  ShardInfo &info = shards_[shard];
  if (network_mode_ != NetworkMode::Public) {
    info.active = active;
    info.delete_at = active ? td::Timestamp::never() : td::Timestamp::in(INACTIVE_SHARD_TTL);
    return;
  }
  if (info.actor.empty()) {
    if (info.local_id.is_zero()) {
      auto private_key = ton::PrivateKey{ton::privkeys::Ed25519::random()};
      info.local_id = private_key.compute_short_id();
      td::actor::send_closure(keyring_, &ton::keyring::Keyring::add_key, std::move(private_key), true,
                              [](td::Result<>) {});
    }
    info.actor = FullNodeShard::create(shard, info.local_id, adnl_id_, zero_state_file_hash_, opts_, overlays_,
                                       validator_manager_, actor_id(this), active);
    if (!all_validators_.empty()) {
      td::actor::send_closure(info.actor, &FullNodeShard::update_validators, all_validators_);
    }
  } else if (info.active != active) {
    td::actor::send_closure(info.actor, &FullNodeShard::set_active, active);
  }
  info.active = active;
  info.delete_at = active ? td::Timestamp::never() : td::Timestamp::in(INACTIVE_SHARD_TTL);
}

void FullNodeImpl::set_network_mode(NetworkMode mode) {
  if (network_mode_ == mode) {
    return;
  }
  auto previous_mode = std::exchange(network_mode_, mode);
  if (mode == NetworkMode::Isolated) {
    set_transport_isolation_(true, registry_addresses_->ips);
    LOG(WARNING) << "Disabling public overlays based on protected overlay eligibility";
    for (auto &[_, shard] : shards_) {
      shard.actor = {};
    }
    return;
  }

  if (previous_mode == NetworkMode::Isolated) {
    set_transport_isolation_(false, {});
  }
  LOG(WARNING) << "Enabling public overlays based on protected overlay eligibility";
  ShardIdFull masterchain{masterchainId};
  update_shard_actor(masterchain, true);
  for (auto &[shard_id, shard] : shards_) {
    if (!shard_id.is_masterchain() && shard.active) {
      update_shard_actor(shard_id, shard.active);
    }
  }
}

void FullNodeImpl::on_registry_addresses(ValidatorRegistryAddresses addresses) {
  auto previous = std::exchange(registry_addresses_, std::move(addresses));
  const bool refresh_allowlist =
      previous && network_mode_ == NetworkMode::Isolated && previous->ips != registry_addresses_->ips;
  if (!previous || previous->matching_local_ids != registry_addresses_->matching_local_ids) {
    update_protected_and_public_overlays();
  }
  // A mode transition already installed or cleared the allowlist.
  if (refresh_allowlist && network_mode_ == NetworkMode::Isolated) {
    set_transport_isolation_(true, registry_addresses_->ips);
  }
}

void FullNodeImpl::update_network_mode(double protected_overlay_authority_until) {
  if (!client_.empty()) {
    return;
  }
  enable_public_overlays_at_ = td::Timestamp::never();
  bool is_validator_or_collator = !local_keys_.empty() || !local_collator_nodes_.empty();
  if (opts_.public_rebroadcast_enabled_ || !is_validator_or_collator) {
    set_network_mode(NetworkMode::Public);
    return;
  }
  if (last_masterchain_state_.is_null()) {
    return;
  }
  double warmup_period = MAX_PUBLIC_OVERLAY_WARMUP_PERIOD;
  auto elections_end_before = last_masterchain_state_->get_validator_elections_end_before();
  if (elections_end_before.is_error()) {
    LOG(ERROR) << "Failed to read validator election configuration: " << elections_end_before.move_as_error()
               << "; using default public overlay warmup period";
  } else {
    // elections_end_before is the interval from the election close to the validator-cycle boundary.
    warmup_period = public_overlay_warmup_period(static_cast<double>(elections_end_before.move_as_ok()));
  }

  double enable_public_overlays_at = protected_overlay_authority_until - warmup_period;
  if (enable_public_overlays_at <= td::Clocks::system()) {
    set_network_mode(NetworkMode::Public);
    return;
  }
  if (registry_addresses_) {
    const auto &ids = protected_overlays_.local_transport_ids();
    const auto &matching = registry_addresses_->matching_local_ids;
    if (!std::includes(matching.begin(), matching.end(), ids.begin(), ids.end())) {
      set_network_mode(NetworkMode::Public);
      return;
    }
    set_network_mode(NetworkMode::Isolated);
  }
  // Keep the warmup deadline even while waiting for the first registry snapshot.
  enable_public_overlays_at_ = td::Timestamp::at_unix(enable_public_overlays_at);
  alarm_timestamp().relax(enable_public_overlays_at_);
}

void FullNodeImpl::update_protected_and_public_overlays() {
  if (!initial_config_loaded_) {
    return;
  }
  double authority_until = 0.0;
  if (last_masterchain_state_.not_null()) {
    std::set<adnl::AdnlNodeIdShort> my_adnl_ids{adnl_id_};
    std::set<adnl::AdnlNodeIdShort> local_collator_adnl_ids;
    for (const auto &[adnl_id, _] : local_collator_nodes_) {
      my_adnl_ids.insert(adnl_id);
      local_collator_adnl_ids.insert(adnl_id);
    }
    authority_until = protected_overlays_.update_overlays(
        last_masterchain_state_, local_keys_, std::move(my_adnl_ids), local_collator_adnl_ids, last_monitoring_shards_,
        zero_state_file_hash_, opts_.protected_broadcast_speed_multiplier_, adnl_, overlays_, validator_manager_,
        actor_id(this));
  }
  update_network_mode(authority_until);
}

void FullNodeImpl::sync_completed() {
  td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::sync_complete, [](td::Result<>) {});
}

td::actor::Task<> FullNodeImpl::send_ext_message(AccountIdPrefixFull dst, td::BufferSlice data) {
  if (!client_.empty()) {
    auto query_sender = co_await get_query_sender(dst.as_leaf_shard());
    co_await query_sender->send_query(create_serialize_tl_object<ton_api::tonNode_slave_sendExtMessage>(
                                          create_tl_object<ton_api::tonNode_externalMessage>(std::move(data))),
                                      td::Timestamp::in(1.0), 1024);
    co_return {};
  }
  bool skip_public = false;
  for (auto &[_, private_overlay] : custom_overlays_) {
    if (private_overlay.params_.send_shard(dst.as_leaf_shard())) {
      for (auto &[local_id, actor] : private_overlay.actors_) {
        if (private_overlay.params_.msg_senders_.contains(local_id)) {
          td::actor::send_closure(actor, &FullNodeCustomOverlay::send_external_message, data.clone());
          if (private_overlay.params_.skip_public_msg_send_) {
            skip_public = true;
          }
        }
      }
    }
  }
  auto protected_overlay = protected_overlays_.choose_overlay(dst.as_leaf_shard()).first;
  if (!protected_overlay.empty()) {
    td::actor::send_closure(protected_overlay, &FullNodeProtectedOverlay::send_external_message, data.clone());
  }
  if (skip_public) {
    co_return {};
  }
  auto shard = get_shard_overlay_actor(dst);
  if (shard.empty()) {
    VLOG_IF(full_node, WARNING, network_mode_ == NetworkMode::Public) << "dropping OUT ext message to unknown shard";
    co_return {};
  }
  td::actor::send_closure(shard, &FullNodeShard::send_external_message, std::move(data));
  co_return {};
}

void FullNodeImpl::relay_external_message_to_protected_overlay(ShardIdFull shard, td::BufferSlice data) {
  if (!opts_.public_rebroadcast_enabled_) {
    return;
  }
  auto protected_overlay = protected_overlays_.choose_overlay(shard).first;
  if (protected_overlay.empty()) {
    rebroadcaster_metrics_.external_messages.at(ExternalRelayResult::no_protected_route).inc();
    VLOG(full_node, WARNING) << "dropping relayed external message: no protected overlay for " << shard;
    return;
  }
  td::actor::send_closure(protected_overlay, &FullNodeProtectedOverlay::send_external_message, std::move(data));
  rebroadcaster_metrics_.external_messages.at(ExternalRelayResult::relayed).inc();
}

void FullNodeImpl::send_block_candidate(BlockIdExt block_id, CatchainSeqno cc_seqno, td::uint32 validator_set_hash,
                                        td::BufferSlice data, int mode) {
  if (!client_.empty()) {
    VLOG(full_node, WARNING) << "dropping OUT block candidate broadcast: full-node is in slave mode";
    return;
  }
  if (mode & broadcast_mode_custom) {
    send_block_candidate_broadcast_to_custom_overlays(block_id, cc_seqno, validator_set_hash, data);
  }
  if (mode & broadcast_mode_protected) {
    auto protected_overlay = protected_overlays_.choose_overlay(block_id.shard_full(), true).first;
    if (!protected_overlay.empty()) {
      td::actor::send_closure(protected_overlay, &FullNodeProtectedOverlay::send_block_candidate, block_id, cc_seqno,
                              validator_set_hash, data.clone());
    }
  }
  if (mode & broadcast_mode_public) {
    auto shard = get_shard_overlay_actor(block_id.shard_full());
    if (shard.empty()) {
      VLOG_IF(full_node, WARNING, network_mode_ == NetworkMode::Public)
          << "dropping OUT Plumtree block candidate message to unknown shard";
    } else {
      td::actor::send_closure(shard, &FullNodeShard::send_block_candidate, block_id, cc_seqno, validator_set_hash,
                              std::move(data));
    }
  }
}

void FullNodeImpl::send_block_finality_broadcast(BlockFinalityBroadcast finality, int mode) {
  if (mode & broadcast_mode_custom) {
    send_block_finality_broadcast_to_custom_overlays(finality);
  }
  if (mode & broadcast_mode_protected) {
    auto protected_overlay = protected_overlays_.choose_overlay(finality.block_id.shard_full(), true).first;
    if (!protected_overlay.empty()) {
      td::actor::send_closure(protected_overlay, &FullNodeProtectedOverlay::send_block_finality_broadcast,
                              finality.clone());
    }
  }
  if (mode & broadcast_mode_public) {
    auto shard = get_shard_overlay_actor(finality.block_id.shard_full());
    if (shard.empty()) {
      VLOG_IF(full_node, WARNING, network_mode_ == NetworkMode::Public)
          << "dropping OUT block finality broadcast to unknown shard";
      return;
    }
    td::actor::send_closure(shard, &FullNodeShard::send_block_finality_broadcast, std::move(finality));
  }
}

static QuerySender get_empty_query_sender() {
  // Some full-node queries sometimes don't actually call send_query,
  // so we give this sender instead of failing in get_query_sender
  class QuerySenderEmptyImpl : public QuerySenderInterface {
   public:
    void send_query(td::BufferSlice query, td::Timestamp timeout, td::uint64 max_answer_size,
                    td::Promise<td::BufferSlice> promise) const override {
      promise.set_error(td::Status::Error(ErrorCode::notready, "no nodes"));
    }

    std::string to_str() const override {
      return "unknown";
    }
  };
  static auto sender = std::make_shared<QuerySenderEmptyImpl>();
  return sender;
}

td::actor::Task<QuerySender> FullNodeImpl::get_query_sender(ShardIdFull shard_id, bool historical) {
  if (!client_.empty()) {
    class QuerySenderMasterImpl : public QuerySenderInterface {
     public:
      QuerySenderMasterImpl(td::actor::ActorId<adnl::AdnlExtClient> client,
                            std::pair<td::uint32, td::uint32> proto_version)
          : client_(std::move(client)), proto_version_(proto_version) {
      }

      void send_query(td::BufferSlice query, td::Timestamp timeout, td::uint64 max_answer_size,
                      td::Promise<td::BufferSlice> promise) const override {
        td::actor::send_closure(client_, &adnl::AdnlExtClient::send_query, "q",
                                create_serialize_tl_object_suffix<ton_api::tonNode_query>(std::move(query)), timeout,
                                promise.wrap([=](td::BufferSlice &&res) -> td::Result<td::BufferSlice> {
                                  if (res.size() > max_answer_size) {
                                    return td::Status::Error("too big answer");
                                  }
                                  return std::move(res);
                                }));
      }

      std::string to_str() const override {
        return PSTRING() << "full-node master";
      }

      std::pair<td::uint32, td::uint32> get_proto_version() const override {
        return proto_version_;
      }

     private:
      td::actor::ActorId<adnl::AdnlExtClient> client_;
      std::pair<td::uint32, td::uint32> proto_version_;
    };
    if (!client_query_sender_) {
      auto query = create_serialize_tl_object<ton_api::tonNode_getCapabilities>();
      auto response = co_await td::actor::ask(
          client_, &adnl::AdnlExtClient::send_query, "q",
          create_serialize_tl_object_suffix<ton_api::tonNode_query>(std::move(query)), td::Timestamp::in(2.0));
      auto capabilities = CO_TRY(fetch_tl_object<ton_api::tonNode_capabilities>(response, true));
      std::pair<td::uint32, td::uint32> proto_version{capabilities->version_major_, capabilities->version_minor_};
      client_query_sender_ = std::make_shared<QuerySenderMasterImpl>(client_, proto_version);
    }
    co_return client_query_sender_;
  }

  if (last_masterchain_state_.is_null()) {
    // Until the first masterchain state is available, protected overlay membership cannot be determined.
    // Keep public overlays available as the bootstrap fallback for all queries, including init and persistent states.
    set_network_mode(NetworkMode::Public);
  }

  {
    std::vector<td::actor::ActorId<FullNodeCustomOverlay>> overlays;
    for (auto &[_, overlay] : custom_overlays_) {
      if (overlay.params_.send_queries_) {
        for (auto &[_, actor] : overlay.actors_) {
          overlays.push_back(actor.get());
        }
      }
    }
    for (auto &actor : overlays) {
      auto R = co_await td::actor::ask(actor, &FullNodeCustomOverlay::get_query_sender).wrap();
      if (R.is_ok()) {
        co_return R.move_as_ok();
      }
    }
  }

  auto protected_overlay = protected_overlays_.choose_overlay(shard_id).first;
  if (!protected_overlay.empty()) {
    auto R = co_await td::actor::ask(protected_overlay, &FullNodeProtectedOverlay::get_query_sender,
                                     network_mode_ != NetworkMode::Isolated)
                 .wrap();
    if (R.is_ok()) {
      co_return R.move_as_ok();
    }
  }

  auto shard = get_shard_overlay_actor(shard_id, historical);
  if (shard.empty()) {
    co_return get_empty_query_sender();
  }
  auto R = co_await td::actor::ask(shard, &FullNodeShard::get_query_sender).wrap();
  if (R.is_error()) {
    co_return get_empty_query_sender();
  }
  co_return R.move_as_ok();
}

td::actor::Task<ReceivedBlock> FullNodeImpl::download_block(BlockIdExt id, td::uint32 priority, td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(id.shard_full());
  auto [task, promise] = td::actor::StartedTask<ReceivedBlock>::make_bridge();
  td::actor::create_actor<DownloadBlockNew>(PSTRING() << "downloadreq" << id.id, id, query_sender, priority, timeout,
                                            validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<td::BufferSlice> FullNodeImpl::download_zero_state(BlockIdExt id, td::uint32 priority,
                                                                   td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(id.shard_full());
  auto [task, promise] = td::actor::StartedTask<td::BufferSlice>::make_bridge();
  td::actor::create_actor<DownloadState>(PSTRING() << "downloadstatereq" << id.id, id, BlockIdExt{}, UnsplitStateType{},
                                         query_sender, priority, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<td::BufferSlice> FullNodeImpl::download_persistent_state(BlockIdExt id, BlockIdExt masterchain_block_id,
                                                                         PersistentStateType type, td::uint32 priority,
                                                                         td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(id.shard_full(), /* historical = */ true);
  auto [task, promise] = td::actor::StartedTask<td::BufferSlice>::make_bridge();
  td::actor::create_actor<DownloadState>(PSTRING() << "downloadstatereq" << id.id, id, masterchain_block_id, type,
                                         query_sender, priority, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<td::BufferSlice> FullNodeImpl::download_block_proof(BlockIdExt block_id, td::uint32 priority,
                                                                    td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(block_id.shard_full());
  auto [task, promise] = td::actor::StartedTask<td::BufferSlice>::make_bridge();
  td::actor::create_actor<DownloadProof>(PSTRING() << "downloadproofreq" << block_id.id, block_id, false, false,
                                         query_sender, priority, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<td::BufferSlice> FullNodeImpl::download_block_proof_link(BlockIdExt block_id, td::uint32 priority,
                                                                         td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(block_id.shard_full());
  auto [task, promise] = td::actor::StartedTask<td::BufferSlice>::make_bridge();
  td::actor::create_actor<DownloadProof>(PSTRING() << "downloadproofreq" << block_id.id, block_id, true, false,
                                         query_sender, priority, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<std::vector<BlockIdExt>> FullNodeImpl::get_next_key_blocks(BlockIdExt block_id, td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(block_id.shard_full());
  auto [task, promise] = td::actor::StartedTask<std::vector<BlockIdExt>>::make_bridge();
  td::actor::create_actor<GetNextKeyBlocks>(PSTRING() << "getnextkeyblocks" << block_id.id, block_id, 16, query_sender,
                                            1, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<std::string> FullNodeImpl::download_archive(BlockSeqno masterchain_seqno, ShardIdFull shard_prefix,
                                                            std::string tmp_dir, td::Timestamp timeout) {
  auto query_sender = co_await get_query_sender(shard_prefix, /* historical = */ true);
  auto [task, promise] = td::actor::StartedTask<std::string>::make_bridge();
  td::actor::create_actor<DownloadArchiveSlice>(
      PSTRING() << "downloadarchive." << masterchain_seqno << "." << shard_prefix, masterchain_seqno, shard_prefix,
      std::move(tmp_dir), query_sender, timeout, validator_manager_, std::move(promise))
      .release();
  auto R = co_await std::move(task).wrap();
  query_sender->query_finished(R.as_status());
  co_return std::move(R);
}

td::actor::Task<> FullNodeImpl::get_next_blocks_loop() {
  CHECK(handle_);
  td::uint32 attempt = 0;
  while (true) {
    ++attempt;
    auto r_query_sender = co_await get_query_sender(ShardIdFull{masterchainId}).wrap();
    if (r_query_sender.is_error()) {
      VLOG(full_node, WARNING) << "Cannot get query sender: " << r_query_sender.move_as_error();
      co_await td::actor::coro_sleep(td::Timestamp::in(1.0));
      continue;
    }
    auto query_sender = r_query_sender.move_as_ok();
    auto [task, promise] = td::actor::StartedTask<BlockHandle>::make_bridge();
    td::actor::create_actor<DownloadNextBlocks>(PSTRING() << "downloadnextblocks" << handle_->id().id, handle_,
                                                query_sender, validator_manager_, std::move(promise))
        .release();
    // DownloadNextBlocks calls query_sender->query_finished()
    auto R = co_await std::move(task).wrap();
    if (R.is_error()) {
      auto S = R.move_as_error();
      if (S.code() != ErrorCode::notready && S.code() != ErrorCode::timeout) {
        VLOG(full_node, WARNING) << "failed to download next block after " << handle_->id() << ": " << S;
      } else {
        if ((attempt % 128) == 0) {
          VLOG(full_node, INFO) << "failed to download next block after " << handle_->id() << ": " << S;
        } else {
          VLOG(full_node, DEBUG) << "failed to download next block after " << handle_->id() << ": " << S;
        }
      }
      co_await td::actor::coro_sleep(td::Timestamp::in(0.1));
      continue;
    }
    attempt = 0;
    handle_ = R.move_as_ok();
    if (sync_promise_) {
      if (handle_->unix_time() > td::Clocks::system() - 300) {
        sync_promise_.set_value(td::Unit());
      } else {
        sync_completed_at_ = td::Timestamp::in(opts_.initial_sync_delay_);
        alarm_timestamp().relax(sync_completed_at_);
      }
    }
  }
}

td::actor::ActorId<FullNodeShard> FullNodeImpl::get_shard_overlay_actor(ShardIdFull shard, bool historical) {
  if (!client_.empty() || network_mode_ != NetworkMode::Public) {
    return {};
  }
  if (shard.is_masterchain()) {
    return shards_[ShardIdFull{masterchainId}].actor.get();
  }
  if (shard.workchain != basechainId) {
    return {};
  }
  int pfx_len = shard.pfx_len();
  int min_split = wc_monitor_min_split_;
  if (historical) {
    min_split = td::Random::fast(0, min_split);
  }
  if (pfx_len > min_split) {
    shard = shard_prefix(shard, min_split);
  }
  while (true) {
    auto it = shards_.find(shard);
    if (it != shards_.end()) {
      update_shard_actor(shard, it->second.active);
      return it->second.actor.get();
    }
    if (shard.pfx_len() == 0) {
      break;
    }
    shard = shard_parent(shard);
  }

  // Special case if shards_ was not yet initialized.
  // This can happen briefly on node startup.
  return shards_[ShardIdFull{masterchainId}].actor.get();
}

td::actor::ActorId<FullNodeShard> FullNodeImpl::get_shard_overlay_actor(AccountIdPrefixFull dst) {
  return get_shard_overlay_actor(shard_prefix(dst, max_shard_pfx_len));
}

void FullNodeImpl::got_key_block_config(td::Ref<ConfigHolder> config) {
  PublicKeyHash l = PublicKeyHash::zero();
  std::vector<PublicKeyHash> keys;
  std::map<PublicKeyHash, adnl::AdnlNodeIdShort> current_validators;
  for (td::int32 i = -1; i <= 1; i++) {
    auto r = config->get_total_validator_set(i < 0 ? i : 1 - i);
    if (r.not_null()) {
      auto vec = r->export_vector();
      for (auto &el : vec) {
        auto key = ValidatorFullId{el.key}.compute_short_id();
        keys.push_back(key);
        if (local_keys_.count(key)) {
          l = key;
        }
        if (i == 1) {
          current_validators[key] = adnl::AdnlNodeIdShort{el.addr.is_zero() ? key.bits256_value() : el.addr};
        }
      }
    }
  }

  if (current_validators != current_validators_) {
    current_validators_ = std::move(current_validators);
    update_custom_overlays();
    update_validator_telemetry_collector();
    update_plumtree_stats_collector();
  }

  // Let's turn off this optimization, since keyblocks are rare enough to update on each keyblock
  // if (keys == all_validators_) {
  //   return;
  // }

  all_validators_ = keys;
  sign_cert_by_ = l;
  CHECK(all_validators_.size() > 0);

  for (auto &shard : shards_) {
    if (!shard.second.actor.empty()) {
      td::actor::send_closure(shard.second.actor, &FullNodeShard::update_validators, all_validators_);
    }
  }
}

void FullNodeImpl::new_key_block(BlockHandle handle) {
  if (handle->id().seqno() == 0) {
    auto P = td::PromiseCreator::lambda([SelfId = actor_id(this)](td::Result<td::Ref<ShardState>> R) {
      if (R.is_error()) {
        VLOG(full_node, WARNING) << "failed to get zero state: " << R.move_as_error();
      } else {
        auto s = td::Ref<MasterchainState>{R.move_as_ok()};
        CHECK(s.not_null());
        td::actor::send_closure(SelfId, &FullNodeImpl::got_key_block_config, s->get_config_holder().move_as_ok());
      }
    });
    td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::get_shard_state_from_db, handle,
                            std::move(P));
  } else {
    CHECK(handle->is_key_block());
    auto P = td::PromiseCreator::lambda([SelfId = actor_id(this)](td::Result<td::Ref<ProofLink>> R) {
      if (R.is_error()) {
        VLOG(full_node, WARNING) << "failed to get key block proof: " << R.move_as_error();
      } else {
        td::actor::send_closure(SelfId, &FullNodeImpl::got_key_block_config,
                                R.ok()->get_key_block_config().move_as_ok());
      }
    });
    td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::get_block_proof_link_from_db, handle,
                            std::move(P));
  }
}

void FullNodeImpl::process_block_finality_broadcast(BlockFinalityBroadcast finality, BroadcastSource source,
                                                    bool send_to_custom) {
  VLOG(full_node, WARNING) << "Broadcast receive type=finality block_id=" << finality.block_id
                           << " overlay=" << broadcast_overlay_name(source);
  if (send_to_custom) {
    send_block_finality_broadcast_to_custom_overlays(finality);
  }
  if (opts_.public_rebroadcast_enabled_ &&
      (source == BroadcastSource::protected_overlay || source == BroadcastSource::custom_overlay)) {
    auto rebroadcast_source = source == BroadcastSource::protected_overlay ? PublicRebroadcastSource::protected_overlay
                                                                           : PublicRebroadcastSource::custom_overlay;
    record_public_rebroadcast_arrival(finality.block_id, PublicRebroadcastType::finality, rebroadcast_source);
    if (!public_rebroadcasted_finalities_.contains(finality.block_id)) {
      public_rebroadcasted_finalities_.put(finality.block_id, {});
      record_public_rebroadcast(finality.block_id, PublicRebroadcastType::finality, rebroadcast_source);
      send_block_finality_broadcast(finality.clone(), broadcast_mode_public);
    }
  }
  td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::got_block_finality, finality.block_id,
                          finality.sig_set, source, [id = finality.block_id](td::Result<> R) {
                            if (R.is_error()) {
                              VLOG(full_node, DEBUG)
                                  << "Block finality broadcast for " << id << " : " << R.move_as_error();
                            }
                          });
}

void FullNodeImpl::process_block_candidate_broadcast(BlockIdExt block_id, CatchainSeqno cc_seqno,
                                                     td::uint32 validator_set_hash, td::BufferSlice data,
                                                     BroadcastSource source, bool send_to_custom) {
  VLOG(full_node, WARNING) << "Broadcast receive type=candidate block_id=" << block_id
                           << " overlay=" << broadcast_overlay_name(source) << " data_size=" << data.size();
  if (send_to_custom) {
    send_block_candidate_broadcast_to_custom_overlays(block_id, cc_seqno, validator_set_hash, data);
  }
  if (opts_.public_rebroadcast_enabled_ &&
      (source == BroadcastSource::protected_overlay || source == BroadcastSource::custom_overlay)) {
    auto rebroadcast_source = source == BroadcastSource::protected_overlay ? PublicRebroadcastSource::protected_overlay
                                                                           : PublicRebroadcastSource::custom_overlay;
    record_public_rebroadcast_arrival(block_id, PublicRebroadcastType::candidate, rebroadcast_source);
    if (!public_rebroadcasted_candidates_.contains(block_id)) {
      public_rebroadcasted_candidates_.put(block_id, {});
      record_public_rebroadcast(block_id, PublicRebroadcastType::candidate, rebroadcast_source);
      send_block_candidate(block_id, cc_seqno, validator_set_hash, data.clone(), broadcast_mode_public);
    }
  }
  td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::add_cached_block_data, block_id, cc_seqno,
                          std::move(data), source, [block_id](td::Result<> R) {
                            if (R.is_error()) {
                              VLOG(full_node, DEBUG)
                                  << "Block candidate broadcast for " << block_id << " : " << R.move_as_error();
                            }
                          });
}

void FullNodeImpl::record_public_rebroadcast_arrival(const BlockIdExt &block_id, PublicRebroadcastType type,
                                                     PublicRebroadcastSource source) {
  auto chain = block_id.is_masterchain() ? overlay::OverlayChain::master : overlay::OverlayChain::shard;
  rebroadcaster_metrics_.arrivals.at(chain, type, source).inc();
}

void FullNodeImpl::record_public_rebroadcast(const BlockIdExt &block_id, PublicRebroadcastType type,
                                             PublicRebroadcastSource source) {
  auto chain = block_id.is_masterchain() ? overlay::OverlayChain::master : overlay::OverlayChain::shard;
  rebroadcaster_metrics_.broadcasts.at(chain, type, source).inc();
  rebroadcaster_metrics_.last_broadcast_timestamp_seconds.at(chain, type).set(td::Clocks::system());
}

td::actor::Task<> FullNodeImpl::collect(metrics::Context ctx) {
  auto rebroadcaster = ctx.with_name("rebroadcaster");
  rebroadcaster.collect(metrics::Gauge<td::uint64>{opts_.public_rebroadcast_enabled_}, "enabled");
  rebroadcaster.collect(metrics::Gauge<td::uint64>{opts_.public_rebroadcast_fanout_}, "configured_fanout");
  rebroadcaster.collect(rebroadcaster_metrics_);
  co_return {};
}

void FullNodeImpl::get_out_msg_queue_query_token(td::Promise<std::unique_ptr<ActionToken>> promise) {
  td::actor::send_closure(out_msg_queue_query_token_manager_, &TokenManager::get_token, 1, 0, td::Timestamp::in(10.0),
                          std::move(promise));
}

void FullNodeImpl::set_validator_telemetry_filename(std::string value) {
  validator_telemetry_filename_ = std::move(value);
  update_validator_telemetry_collector();
}

void FullNodeImpl::update_validator_telemetry_collector() {
  if (validator_telemetry_filename_.empty()) {
    validator_telemetry_collector_key_ = PublicKeyHash::zero();
    return;
  }
  if (protected_overlays_.get_masterchain_overlay_for(adnl::AdnlNodeIdShort{validator_telemetry_collector_key_})
          .empty()) {
    auto [actor, adnl_id] = protected_overlays_.choose_overlay(ShardIdFull{masterchainId});
    validator_telemetry_collector_key_ = adnl_id.pubkey_hash();
    if (!actor.empty()) {
      td::actor::send_closure(actor, &FullNodeProtectedOverlay::collect_validator_telemetry,
                              validator_telemetry_filename_);
    }
  }
}

void FullNodeImpl::set_plumtree_stats_filename(std::string value) {
  if (plumtree_stats_file_.is_open()) {
    plumtree_stats_file_.close();
  }
  plumtree_stats_filename_ = std::move(value);
  if (!plumtree_stats_filename_.empty()) {
    LOG(WARNING) << "Collecting Plumtree stats to " << plumtree_stats_filename_;
    plumtree_stats_file_.open(plumtree_stats_filename_, std::ios_base::app);
    if (!plumtree_stats_file_.is_open()) {
      LOG(WARNING) << "Cannot open file " << plumtree_stats_filename_ << " for Plumtree stats";
    }
  }
  update_plumtree_stats_collector();
}

void FullNodeImpl::update_plumtree_stats_collector() {
  auto collector =
      protected_overlays_.get_masterchain_overlay_for(adnl::AdnlNodeIdShort{plumtree_stats_collector_key_});
  if (plumtree_stats_filename_.empty()) {
    if (!collector.empty()) {
      td::actor::send_closure(collector, &FullNodeProtectedOverlay::set_collect_plumtree_stats, false);
    }
    plumtree_stats_collector_key_ = PublicKeyHash::zero();
    return;
  }
  if (collector.empty()) {
    auto [actor, adnl_id] = protected_overlays_.choose_overlay(ShardIdFull{masterchainId});
    if (actor.empty()) {
      plumtree_stats_collector_key_ = PublicKeyHash::zero();
      return;
    }
    plumtree_stats_collector_key_ = adnl_id.pubkey_hash();
    td::actor::send_closure(actor, &FullNodeProtectedOverlay::set_collect_plumtree_stats, true);
  }
}

void FullNodeImpl::dump_plumtree_stats(overlay::OverlayIdShort stats_overlay, std::string overlay_type,
                                       tl_object_ptr<ton_api::tonNode_shardId> shard, adnl::AdnlNodeIdShort src,
                                       std::vector<tl_object_ptr<ton_api::overlay_plumtreeStatsRecord>> records) {
  if (!plumtree_stats_file_.is_open() || !shard || records.empty()) {
    return;
  }
  VLOG(full_node, DEBUG) << "Got " << records.size() << " Plumtree stats records from " << src;
  auto dump = create_tl_object<ton_api::overlay_plumtreeStatsDump>(
      stats_overlay.bits256_value(), std::move(overlay_type), std::move(shard), src.bits256_value(),
      td::Clocks::system(), std::move(records));
  if (!write_jsonl(plumtree_stats_file_, *dump, "Plumtree stats")) {
    return;
  }
  auto size = plumtree_stats_file_.tellp();
  if (size < 0 || static_cast<td::uint64>(size) <= k_plumtree_stats_file_limit) {
    return;
  }
  plumtree_stats_file_.close();
  auto backup = plumtree_stats_filename_ + ".1";
  if (std::rename(plumtree_stats_filename_.c_str(), backup.c_str()) != 0) {
    VLOG(full_node, WARNING) << "Failed to rotate Plumtree stats file " << plumtree_stats_filename_;
  }
  plumtree_stats_file_.open(plumtree_stats_filename_, std::ios_base::trunc | std::ios_base::out);
  if (!plumtree_stats_file_.is_open()) {
    LOG(WARNING) << "Cannot reopen file " << plumtree_stats_filename_ << " for Plumtree stats";
  }
}

void FullNodeImpl::alarm() {
  alarm_timestamp() = td::Timestamp::never();
  if (enable_public_overlays_at_ && enable_public_overlays_at_.is_in_past()) {
    update_protected_and_public_overlays();
  }
  schedule_plumtree_stats_exchange();
  if (sync_completed_at_ && sync_completed_at_.is_in_past()) {
    if (sync_promise_) {
      sync_promise_.set_value(td::Unit());
    }
    sync_completed_at_ = td::Timestamp::never();
  }
  alarm_timestamp().relax(sync_completed_at_);
  alarm_timestamp().relax(enable_public_overlays_at_);
}

void FullNodeImpl::schedule_plumtree_stats_exchange() {
  bool is_validator = std::any_of(local_keys_.begin(), local_keys_.end(),
                                  [&](const PublicKeyHash &key) { return current_validators_.contains(key); });
  if (!is_validator && plumtree_stats_filename_.empty()) {
    // The validator set changes over time; check again later.
    plumtree_stats_exchange_at_ = td::Timestamp::never();
    alarm_timestamp().relax(td::Timestamp::in(60.0));
    return;
  }
  auto now = td::Clocks::system();
  auto epoch_duration = overlay::PlumtreeFecOptions{}.stats_epoch_duration_;
  auto epoch = static_cast<td::int64>(now / epoch_duration);
  double min_delay = epoch_duration * PLUMTREE_STATS_EXCHANGE_FROM;
  double max_delay = epoch_duration * PLUMTREE_STATS_EXCHANGE_TO;
  if (epoch != plumtree_stats_exchange_epoch_) {
    plumtree_stats_exchange_epoch_ = epoch;
    double at = static_cast<double>(epoch) * epoch_duration + min_delay +
                td::Random::fast(0, 1000000) * 1e-6 * (max_delay - min_delay);
    plumtree_stats_exchange_at_ = td::Timestamp::in(std::max(at - now, 0.0));
  }
  if (plumtree_stats_exchange_at_ && plumtree_stats_exchange_at_.is_in_past()) {
    plumtree_stats_exchange_at_ = td::Timestamp::never();
    start_plumtree_stats_exchange(is_validator);
  }
  if (plumtree_stats_exchange_at_) {
    alarm_timestamp().relax(plumtree_stats_exchange_at_);
  } else {
    // Wake up at the start of the next epoch's exchange window.
    double next = static_cast<double>(epoch + 1) * epoch_duration + min_delay;
    alarm_timestamp().relax(td::Timestamp::in(std::max(next - now, 1.0)));
  }
}

void FullNodeImpl::start_plumtree_stats_exchange(bool exchange_protected) {
  if (exchange_protected) {
    auto masterchain_overlay = protected_overlays_.choose_overlay(ShardIdFull{masterchainId}, true).first;
    if (!masterchain_overlay.empty()) {
      protected_overlays_.send_plumtree_stats(masterchain_overlay, PLUMTREE_STATS_EXCHANGE_OVERLAYS_LIMIT);
    }
  }

  if (!plumtree_stats_file_.is_open()) {
    return;
  }
  for (const auto &[shard, info] : shards_) {
    if (info.actor.empty()) {
      continue;
    }
    auto X = create_hash_tl_object<ton_api::tonNode_shardPublicOverlayId>(shard.workchain, shard.shard,
                                                                          zero_state_file_hash_);
    td::BufferSlice b{32};
    b.as_slice().copy_from(as_slice(X));
    auto stats_overlay = overlay::OverlayIdFull{std::move(b)}.compute_short_id();
    td::actor::send_closure(
        overlays_, &overlay::Overlays::get_plumtree_stats_records, adnl_id_, stats_overlay,
        td::PromiseCreator::lambda(
            [SelfId = actor_id(this), stats_overlay, shard,
             src = adnl_id_](td::Result<std::vector<tl_object_ptr<ton_api::overlay_plumtreeStatsRecord>>> R) mutable {
              if (R.is_error()) {
                VLOG(full_node, WARNING) << "Failed to get public Plumtree stats records: " << R.move_as_error();
                return;
              }
              auto records = R.move_as_ok();
              if (records.empty()) {
                return;
              }
              td::actor::send_closure(SelfId, &FullNodeImpl::dump_plumtree_stats, stats_overlay, std::string{"public"},
                                      create_tl_shard_id(shard), src, std::move(records));
            }));
  }
}

td::actor::Task<td::BufferSlice> FullNodeImpl::handle_query(td::BufferSlice query, adnl::AdnlNodeIdShort src,
                                                            QuerySource source) {
  switch (source) {
    case QuerySource::public_overlay:
      return query_handler_public_.handle_query(std::move(query), src, source);
    case QuerySource::protected_overlay:
      return query_handler_protected_.handle_query(std::move(query), src, source);
    case QuerySource::custom_overlay:
      return query_handler_custom_.handle_query(std::move(query), src, source);
    default:
      UNREACHABLE();  // full-node master queries are processed in FullNodeMaster actor
  }
}

void FullNodeImpl::start_up() {
  if (client_.empty()) {
    update_shard_actor(ShardIdFull{masterchainId}, true);
  }
  class Callback : public ValidatorManagerInterface::Callback {
   public:
    void initial_read_complete(BlockHandle handle) override {
      td::actor::send_closure(id_, &FullNodeImpl::initial_read_complete, handle);
    }
    void on_new_masterchain_block(td::Ref<MasterchainState> state, std::set<ShardIdFull> shards_to_monitor) override {
      td::actor::send_closure(id_, &FullNodeImpl::on_new_masterchain_block, std::move(state),
                              std::move(shards_to_monitor));
    }
    void on_registry_addresses(ValidatorRegistryAddresses addresses) override {
      td::actor::send_closure(id_, &FullNodeImpl::on_registry_addresses, std::move(addresses));
    }
    void send_ext_message(AccountIdPrefixFull dst, td::BufferSlice data) override {
      td::actor::ask(id_, &FullNodeImpl::send_ext_message, dst, std::move(data)).detach("send_ext_message");
    }
    void send_block_candidate(BlockIdExt block_id, CatchainSeqno cc_seqno, td::uint32 validator_set_hash,
                              td::BufferSlice data, int mode) override {
      td::actor::send_closure(id_, &FullNodeImpl::send_block_candidate, block_id, cc_seqno, validator_set_hash,
                              std::move(data), mode);
    }
    void send_block_finality_broadcast(BlockFinalityBroadcast finality, int mode) override {
      td::actor::send_closure(id_, &FullNodeImpl::send_block_finality_broadcast, std::move(finality), mode);
    }
    void download_block(BlockIdExt id, td::uint32 priority, td::Timestamp timeout,
                        td::Promise<ReceivedBlock> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_block, id, priority, timeout, std::move(promise));
    }
    void download_zero_state(BlockIdExt id, td::uint32 priority, td::Timestamp timeout,
                             td::Promise<td::BufferSlice> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_zero_state, id, priority, timeout, std::move(promise));
    }
    void download_persistent_state(BlockIdExt id, BlockIdExt masterchain_block_id, PersistentStateType type,
                                   td::uint32 priority, td::Timestamp timeout,
                                   td::Promise<td::BufferSlice> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_persistent_state, id, masterchain_block_id, type, priority,
                              timeout, std::move(promise));
    }
    void download_block_proof(BlockIdExt block_id, td::uint32 priority, td::Timestamp timeout,
                              td::Promise<td::BufferSlice> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_block_proof, block_id, priority, timeout,
                              std::move(promise));
    }
    void download_block_proof_link(BlockIdExt block_id, td::uint32 priority, td::Timestamp timeout,
                                   td::Promise<td::BufferSlice> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_block_proof_link, block_id, priority, timeout,
                              std::move(promise));
    }
    void get_next_key_blocks(BlockIdExt block_id, td::Timestamp timeout,
                             td::Promise<std::vector<BlockIdExt>> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::get_next_key_blocks, block_id, timeout, std::move(promise));
    }
    void download_archive(BlockSeqno masterchain_seqno, ShardIdFull shard_prefix, std::string tmp_dir,
                          td::Timestamp timeout, td::Promise<std::string> promise) override {
      td::actor::send_closure(id_, &FullNodeImpl::download_archive, masterchain_seqno, shard_prefix, std::move(tmp_dir),
                              timeout, std::move(promise));
    }
    void download_out_msg_queue_proof(ShardIdFull dst_shard, std::vector<BlockIdExt> blocks,
                                      block::ImportedMsgQueueLimits limits, td::Timestamp timeout,
                                      td::Promise<std::vector<td::Ref<OutMsgQueueProof>>> promise) override {
      promise.set_error(td::Status::Error("not implemented"));
    }

    void new_key_block(BlockHandle handle) override {
      td::actor::send_closure(id_, &FullNodeImpl::new_key_block, std::move(handle));
    }

    explicit Callback(td::actor::ActorId<FullNodeImpl> id) : id_(id) {
    }

   private:
    td::actor::ActorId<FullNodeImpl> id_;
  };

  td::actor::send_closure(validator_manager_, &ValidatorManagerInterface::install_callback,
                          std::make_unique<Callback>(actor_id(this)), std::move(started_promise_));
  alarm_timestamp().relax(td::Timestamp::in(1.0));
}

void FullNodeImpl::update_custom_overlays() {
  for (auto &p : custom_overlays_) {
    update_custom_overlay(p.second);
  }
}

void FullNodeImpl::update_custom_overlay(CustomOverlayInfo &overlay) {
  auto old_actors = std::move(overlay.actors_);
  overlay.actors_.clear();
  CustomOverlayParams &params = overlay.params_;
  auto try_local_id = [&](const adnl::AdnlNodeIdShort &local_id) {
    if (overlay.actors_.contains(local_id)) {
      return;
    }
    if (std::find(params.nodes_.begin(), params.nodes_.end(), local_id) != params.nodes_.end()) {
      auto it = old_actors.find(local_id);
      if (it != old_actors.end()) {
        overlay.actors_[local_id] = std::move(it->second);
        old_actors.erase(it);
      } else {
        overlay.actors_[local_id] = td::actor::create_actor<FullNodeCustomOverlay>(
            "CustomOverlay", local_id, params, zero_state_file_hash_, opts_, keyring_, adnl_, overlays_,
            validator_manager_, actor_id(this));
      }
    }
  };
  try_local_id(adnl_id_);
  for (const auto &[id, _] : local_collator_nodes_) {
    try_local_id(id);
  }
  for (const PublicKeyHash &local_key : local_keys_) {
    auto it = current_validators_.find(local_key);
    if (it != current_validators_.end()) {
      try_local_id(it->second);
    }
  }
}

void FullNodeImpl::send_block_finality_broadcast_to_custom_overlays(const BlockFinalityBroadcast &finality) {
  if (custom_overlays_sent_finality_.contains(finality.block_id)) {
    return;
  }
  custom_overlays_sent_finality_.put(finality.block_id, {});
  for (auto &[_, private_overlay] : custom_overlays_) {
    if (private_overlay.params_.send_shard(finality.block_id.shard_full())) {
      for (auto &[local_id, actor] : private_overlay.actors_) {
        if (private_overlay.params_.block_senders_.contains(local_id)) {
          td::actor::send_closure(actor, &FullNodeCustomOverlay::send_block_finality_broadcast, finality.clone());
        }
      }
    }
  }
}

void FullNodeImpl::send_block_candidate_broadcast_to_custom_overlays(const BlockIdExt &block_id, CatchainSeqno cc_seqno,
                                                                     td::uint32 validator_set_hash,
                                                                     const td::BufferSlice &data) {
  if (custom_overlays_sent_broadcasts_.contains(block_id)) {
    return;
  }
  custom_overlays_sent_broadcasts_.put(block_id, {});
  for (auto &[_, private_overlay] : custom_overlays_) {
    if (private_overlay.params_.send_shard(block_id.shard_full())) {
      for (auto &[local_id, actor] : private_overlay.actors_) {
        if (private_overlay.params_.block_senders_.contains(local_id)) {
          td::actor::send_closure(actor, &FullNodeCustomOverlay::send_block_candidate, block_id, cc_seqno,
                                  validator_set_hash, data.clone());
        }
      }
    }
  }
}

FullNodeImpl::FullNodeImpl(adnl::AdnlNodeIdShort adnl_id, FileHash zero_state_file_hash, FullNodeOptions opts,
                           td::actor::ActorId<keyring::Keyring> keyring, td::actor::ActorId<adnl::Adnl> adnl,
                           td::actor::ActorId<overlay::Overlays> overlays,
                           td::actor::ActorId<ValidatorManagerInterface> validator_manager,
                           td::actor::ActorId<adnl::AdnlExtClient> client, std::string db_root,
                           TransportCallback set_transport_isolation, td::Promise<td::Unit> started_promise)
    : adnl_id_(adnl_id)
    , zero_state_file_hash_(zero_state_file_hash)
    , keyring_(keyring)
    , adnl_(adnl)
    , overlays_(overlays)
    , validator_manager_(validator_manager)
    , client_(client)
    , db_root_(db_root)
    , set_transport_isolation_(std::move(set_transport_isolation))
    , started_promise_(std::move(started_promise))
    , opts_(opts)
    , query_handler_public_(validator_manager, make_rate_limiter(opts.rate_limit_public_))
    , query_handler_protected_(validator_manager, make_rate_limiter(opts.rate_limit_protected_))
    , query_handler_custom_(validator_manager, make_rate_limiter(opts.rate_limit_custom_)) {
}

td::actor::ActorOwn<FullNode> FullNode::create(adnl::AdnlNodeIdShort adnl_id, FileHash zero_state_file_hash,
                                               FullNodeOptions opts, td::actor::ActorId<keyring::Keyring> keyring,
                                               td::actor::ActorId<adnl::Adnl> adnl,
                                               td::actor::ActorId<overlay::Overlays> overlays,
                                               td::actor::ActorId<ValidatorManagerInterface> validator_manager,
                                               td::actor::ActorId<adnl::AdnlExtClient> client, std::string db_root,
                                               TransportCallback set_transport_isolation,
                                               td::Promise<td::Unit> started_promise) {
  return td::actor::create_actor<FullNodeImpl>("fullnode", adnl_id, zero_state_file_hash, opts, keyring, adnl, overlays,
                                               validator_manager, client, db_root, std::move(set_transport_isolation),
                                               std::move(started_promise));
}

bool CustomOverlayParams::send_shard(const ShardIdFull &shard) const {
  return sender_shards_.empty() ||
         std::any_of(sender_shards_.begin(), sender_shards_.end(),
                     [&](const ShardIdFull &our_shard) { return shard_intersects(shard, our_shard); });
}

td::Result<CustomOverlayParams> CustomOverlayParams::fetch(const ton_api::engine_validator_customOverlay &f) {
  CustomOverlayParams c;
  c.name_ = f.name_;
  for (const auto &node : f.nodes_) {
    auto id = adnl::AdnlNodeIdShort{node->adnl_id_};
    c.nodes_.push_back(id);
    if (!node->quic_ip_.empty() || node->quic_port_ != 0) {
      td::IPAddress endpoint;
      TRY_STATUS(endpoint.init_ipv4_port(node->quic_ip_, node->quic_port_));
      if (!adnl::AdnlAddressList::is_valid_ipv4_endpoint(endpoint)) {
        return td::Status::Error("invalid custom overlay QUIC endpoint");
      }
      auto [it, inserted] = c.quic_endpoints_.emplace(id, endpoint);
      if (!inserted && it->second != endpoint) {
        return td::Status::Error(PSTRING() << "conflicting QUIC endpoints for " << id);
      }
    }
    if (node->msg_sender_) {
      c.msg_senders_[id] = node->msg_sender_priority_;
    }
    if (node->block_sender_) {
      c.block_senders_.insert(id);
    }
    if (node->accept_queries_) {
      c.accept_queries_.insert(id);
    }
  }
  for (const auto &shard : f.sender_shards_) {
    c.sender_shards_.push_back(create_shard_id(shard));
  }
  c.skip_public_msg_send_ = f.skip_public_msg_send_;
  c.send_queries_ = f.send_queries_;
  return c;
}

std::shared_ptr<RateLimiter<>> FullNodeImpl::make_rate_limiter(const FullNodeOptions::RateLimiterParams &params) {
  double w_size = params.window_size_;
  return std::make_shared<RateLimiter<>>(
      RateLimit{w_size, params.limit_global_}, RateLimit{w_size, params.limit_heavy_},
      std::set{ton_api::tonNode_getArchiveSlice::ID, ton_api::tonNode_downloadPersistentStateSliceV2::ID,
               ton_api::tonNode_downloadZeroState::ID},
      RateLimit{w_size, params.limit_medium_},
      std::set{ton_api::tonNode_downloadBlock::ID, ton_api::tonNode_downloadBlockFull::ID,
               ton_api::tonNode_downloadNextBlockFull::ID, ton_api::tonNode_downloadNextBlocksFull::ID,
               ton_api::tonNode_downloadBlockProof::ID, ton_api::tonNode_downloadBlockProofLink::ID,
               ton_api::tonNode_downloadKeyBlockProof::ID, ton_api::tonNode_downloadKeyBlockProofLink::ID,
               ton_api::tonNode_getOutMsgQueueProof::ID, ton_api::tonNode_prepareKeyBlockProof::ID},
      RateLimit{w_size, params.limit_small_},
      std::set{ton_api::tonNode_getNextBlockDescription::ID, ton_api::tonNode_getNextBlocksDescription::ID,
               ton_api::tonNode_prepareBlockProof::ID, ton_api::tonNode_prepareBlock::ID,
               ton_api::tonNode_prepareZeroState::ID, ton_api::tonNode_getNextKeyBlockIds::ID,
               ton_api::tonNode_getArchiveInfo::ID, ton_api::tonNode_getShardArchiveInfo::ID,
               ton_api::tonNode_preparePersistentState::ID, ton_api::tonNode_getPersistentStateSizeV2::ID});
}

}  // namespace fullnode

}  // namespace validator

}  // namespace ton
