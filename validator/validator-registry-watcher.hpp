/*
 * Copyright (c) 2025-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */
#pragma once
#include "adnl/adnl.h"
#include "interfaces/shard.h"
#include "interfaces/validator-manager.h"

namespace ton::validator {

using td::Ref;

class ValidatorRegistryState {
 public:
  explicit ValidatorRegistryState(block::ValidatorRegistryConfig config) : config_(std::move(config)) {
  }
  virtual ~ValidatorRegistryState() = default;
  virtual std::set<adnl::AdnlNodeIdShort> get_all_collators(Ref<MasterchainState> mc_state) = 0;

  const block::ValidatorRegistryConfig& get_config() const {
    return config_;
  }

  struct Node {
    td::uint32 roles = 0;
    td::uint32 allow_update_adnl_node_at = 0;
    Ref<vm::Cell> adnl_node_cell = {};
  };

  void for_each_node(std::function<void(adnl::AdnlNodeIdShort, Node)> f);
  static void scan_nodes_diff(ValidatorRegistryState& prev, ValidatorRegistryState& cur,
                              std::function<void(adnl::AdnlNodeIdShort, std::optional<Node>, std::optional<Node>)> f);

  struct VotingKey {
    adnl::AdnlNodeIdShort adnl_id;
    td::uint32 roles_add, roles_remove;
    std::strong_ordering operator<=>(const VotingKey&) const = default;
  };
  struct Voting {
    UnixTime ends_at;
    LogicalTime created_lt;
    Ref<vm::Cell> votes, validator_set;
  };
  void for_each_voting_for_adnl_id(adnl::AdnlNodeIdShort adnl_id, std::function<void(VotingKey, Voting)> f);
  static void scan_votings_diff(ValidatorRegistryState& prev, ValidatorRegistryState& cur,
                                std::function<void(VotingKey, std::optional<Voting>)> f);

  virtual bool need_votings_gc() {
    return false;
  }
  virtual bool need_update_validator_set(BlockSeqno last_key_block_seqno) {
    return false;
  }

  static std::unique_ptr<ValidatorRegistryState> fetch(Ref<MasterchainState> mc_state);
  static std::unique_ptr<ValidatorRegistryState> create_empty();

  static constexpr td::uint32 ROLE_COLLATOR = 1;
  static constexpr td::uint32 ROLE_PROTECTED_OVERLAY = 2;

 protected:
  block::ValidatorRegistryConfig config_;

  virtual vm::Dictionary get_nodes_dict() {
    return vm::Dictionary{256};
  }
  virtual vm::Dictionary get_votings_dict() {
    return vm::Dictionary{256 + 32 + 32};
  }
};

class ValidatorRegistryWatcher : public td::actor::Actor {
 public:
  virtual void add_validator_key(PublicKeyHash key_hash) = 0;
  virtual void del_validator_key(PublicKeyHash key_hash) = 0;
  virtual void init_addresses(Ref<MasterchainState> mc_state) = 0;
  virtual void update(Ref<MasterchainState> mc_state, Ref<ValidatorManagerOptions> opts) = 0;

  static td::actor::ActorOwn<ValidatorRegistryWatcher> create(td::actor::ActorId<ValidatorManager> manager,
                                                              td::actor::ActorId<keyring::Keyring> keyring,
                                                              td::actor::ActorId<adnl::Adnl> adnl);
  static std::set<adnl::AdnlNodeIdShort> get_all_collators(Ref<MasterchainState> mc_state);
};

}  // namespace ton::validator
