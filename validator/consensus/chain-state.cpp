/*
 * Copyright (c) 2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */

#include "crypto/block/block-auto.h"
#include "crypto/vm/cells/MerkleUpdate.h"
#include "td/utils/format.h"
#include "ton/ton-io.hpp"
#include "validator/fabric.h"
#include "vm/cells/CompactMerkleUpdate.h"

#include "chain-state.h"

namespace ton::validator::consensus {

td::actor::Task<td::Ref<ChainState>> ChainState::from_manager(td::actor::ActorId<ManagerFacade> manager,
                                                              ShardIdFull shard, std::vector<BlockIdExt> blocks) {
  if (blocks.size() == 1 && blocks[0].seqno() == 0) {
    CHECK(blocks[0].shard_full() == shard);
    auto state =
        co_await td::actor::ask(manager, &ManagerFacade::wait_block_state_root, blocks[0], td::Timestamp::in(10.0));
    co_return td::make_ref<ChainState>(ZerostateTip{blocks[0], state});
  }

  std::vector<td::actor::StartedTask<td::Ref<vm::Cell>>> wait_state_root;
  std::vector<td::actor::StartedTask<td::Ref<BlockData>>> wait_block_data;
  for (auto block : blocks) {
    wait_state_root.push_back(
        td::actor::ask(manager, &ManagerFacade::wait_block_state_root, block, td::Timestamp::in(10.0)));
    if (block.seqno() != 0) {
      wait_block_data.push_back(
          td::actor::ask(manager, &ManagerFacade::wait_block_data, block, td::Timestamp::in(10.0)));
    }
  }
  auto states = co_await td::actor::all(std::move(wait_state_root));
  auto blocks_data = co_await td::actor::all(std::move(wait_block_data));

  if (blocks.size() == 2) {
    auto shard_0 = shard_child(shard_parent(blocks[0].shard_full()), true);
    auto shard_1 = shard_child(shard_parent(blocks[0].shard_full()), false);
    CHECK(blocks[0].shard_full() == shard_0 && blocks[1].shard_full() == shard_1);

    co_return td::make_ref<ChainState>(BeforeMergeTip{
        .left = NormalTip{blocks_data[0], states[0]},
        .right = NormalTip{blocks_data[1], states[1]},
    });
  } else {
    CHECK(blocks.size() == 1);
    if (shard == blocks[0].shard_full()) {
      co_return td::make_ref<ChainState>(NormalTip{blocks_data[0], states[0]});
    } else {
      CHECK(shard_is_parent(blocks[0].shard_full(), shard));
      co_return td::make_ref<ChainState>(BeforeSplitTip{NormalTip{blocks_data[0], states[0]}});
    }
  }
}

std::vector<BlockIdExt> ChainState::block_ids() const {
  return std::visit([](const auto& tip) { return tip.block_ids(); }, tip_);
}

std::vector<td::Ref<BlockData>> ChainState::block_data() const {
  return std::visit([](const auto& tip) { return tip.block_data(); }, tip_);
}

std::vector<td::Ref<vm::Cell>> ChainState::state() const {
  return std::visit([](const auto& tip) { return tip.states(); }, tip_);
}

BlockSeqno ChainState::next_seqno() const {
  return std::visit([](const auto& tip) { return tip.next_seqno(); }, tip_);
}

bool ChainState::is_before_split() const {
  if (auto normal_tip = std::get_if<NormalTip>(&tip_)) {
    block::gen::Block::Record blk;
    block::gen::BlockInfo::Record info;
    bool rc = tlb::unpack_cell(normal_tip->block->root_cell(), blk) && tlb::unpack_cell(blk.info, info);
    CHECK(rc);
    return info.before_split;
  }

  return false;
}

std::optional<BlockIdExt> ChainState::as_normal() const {
  if (auto normal_tip = std::get_if<NormalTip>(&tip_)) {
    return normal_tip->block->block_id();
  }
  return std::nullopt;
}

BlockIdExt ChainState::assert_normal() const {
  CHECK(std::holds_alternative<NormalTip>(tip_));
  return std::get<NormalTip>(tip_).block->block_id();
}

#if TD_MSVC
[[noreturn]] void unreachable() {
  __assume(0);
}
#else
[[noreturn]] void unreachable() {
  __builtin_unreachable();
}
#endif

td::Ref<ChainState> ChainState::apply(const BlockCandidate& candidate, td::Ref<vm::Cell> block_root) const {
  try {
    auto block = create_block(candidate.id, candidate.data.clone(), std::move(block_root)).move_as_ok();

    block::gen::Block::Record rec;
    bool rc = block::gen::unpack_cell(block->root_cell(), rec);
    LOG_CHECK(rc) << "Failed to unpack block " << candidate.id;

    auto state = vm::AnyMerkleUpdate::apply(root_, rec.state_update).ensure().move_as_ok();

    return td::Ref<ChainState>(new ChainState{NormalTip{block, state}}, td::Ref<ChainState>::acquire_t{});
  } catch (vm::CellBuilder::CellCreateError& e) {
    LOG(FATAL) << "Failed to apply Merkle update of " << candidate.id << ": CellCreateError";
    unreachable();
  } catch (vm::CellBuilder::CellWriteError& e) {
    LOG(FATAL) << "Failed to apply Merkle update of " << candidate.id << ": CellWriteError";
    unreachable();
  } catch (vm::VmError& e) {
    LOG(FATAL) << "Failed to apply block " << candidate.id << ": VmError: " << e.as_status();
    unreachable();
  }
}

td::Ref<vm::Cell> ChainState::BeforeMergeTip::root() const {
  td::Ref<vm::Cell> result;
  bool rc = block::gen::t_ShardState.cell_pack_split_state(result, left.state, right.state);
  CHECK(rc);
  return result;
}

ChainState::ChainState(Tip tip) : tip_(std::move(tip)) {
  root_ = std::visit([](const auto& tip) { return tip.root(); }, this->tip_);
}

td::StringBuilder& operator<<(td::StringBuilder& sb, const ChainState& state) {
  std::vector<std::string> blocks;
  for (const auto& block : state.block_ids()) {
    blocks.push_back(block.to_str());
  }

  return sb << "ChainState{tip=" << blocks << "}";
}

}  // namespace ton::validator::consensus
