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
*/
#include "block/block-auto.h"
#include "block/block-parse.h"
#include "common/delay.h"
#include "interfaces/proof.h"
#include "interfaces/validator-manager.h"
#include "ton/ton-io.hpp"
#include "vm/cells/MerkleProof.h"

#include "out-msg-queue-proof.hpp"
#include "output-queue-merger.h"
#include "shard.hpp"

namespace ton {

namespace validator {

void OutMsgQueueImporter::new_masterchain_block_notification(td::Ref<MasterchainState> state,
                                                             std::set<ShardIdFull> collating_shards) {
  last_masterchain_state_ = state;
  if (collating_shards.empty() || state->get_unix_time() < (td::uint32)td::Clocks::system() - 20) {
    return;
  }
  auto can_collate_shard = [&](const ShardIdFull& shard) -> bool {
    return std::any_of(collating_shards.begin(), collating_shards.end(),
                       [&](ShardIdFull our_shard) { return shard_intersects(shard, our_shard); });
  };
  auto shards = state->get_shards();
  auto process_dst_shard = [&](const ShardIdFull& dst_shard) {
    if (!can_collate_shard(dst_shard)) {
      return;
    }
    std::vector<BlockIdExt> top_blocks;
    for (const auto& shard : shards) {
      if (block::ShardConfig::is_neighbor(dst_shard, shard->shard())) {
        top_blocks.push_back(shard->top_block_id());
      }
    }
    get_neighbor_msg_queue_proofs(dst_shard, std::move(top_blocks), td::Timestamp::in(15.0),
                                  [](td::Result<std::map<BlockIdExt, td::Ref<OutMsgQueueProof>>>) {});
  };
  for (const auto& shard : shards) {
    if (shard->before_merge()) {
      if (is_left_child(shard->shard())) {
        process_dst_shard(shard_parent(shard->shard()));
      }
    } else if (shard->before_split()) {
      process_dst_shard(shard_child(shard->shard(), true));
      process_dst_shard(shard_child(shard->shard(), false));
    } else {
      process_dst_shard(shard->shard());
    }
  }
}

void OutMsgQueueImporter::get_neighbor_msg_queue_proofs(
    ShardIdFull dst_shard, std::vector<BlockIdExt> blocks, td::Timestamp timeout,
    td::Promise<std::map<BlockIdExt, td::Ref<OutMsgQueueProof>>> promise) {
  if (blocks.empty()) {
    promise.set_value({});
    return;
  }
  std::sort(blocks.begin(), blocks.end());
  auto entry = cache_[{dst_shard, blocks}];
  if (entry) {
    if (entry->done) {
      promise.set_result(entry->result);
      alarm_timestamp().relax(entry->timeout = td::Timestamp::in(CACHE_TTL));
    } else {
      entry->timeout = std::max(entry->timeout, timeout);
      entry->promises.emplace_back(std::move(promise), timeout);
      alarm_timestamp().relax(timeout);
    }
    return;
  }

  FLOG(DEBUG) {
    sb << "Importing neighbor msg queues for shard " << dst_shard.to_str() << ", " << blocks.size() << " blocks:";
    for (const BlockIdExt& block : blocks) {
      sb << " " << block.id.to_str();
    }
  };

  cache_[{dst_shard, blocks}] = entry = std::make_shared<CacheEntry>();
  entry->dst_shard = dst_shard;
  entry->blocks = blocks;
  entry->promises.emplace_back(std::move(promise), timeout);
  alarm_timestamp().relax(entry->timeout = timeout);

  std::map<ShardIdFull, std::vector<BlockIdExt>> new_queries;
  for (const BlockIdExt& block : blocks) {
    if (opts_->need_monitor(block.shard_full(), last_masterchain_state_)) {
      ++entry->pending;
      get_proof_local(entry, block);
    } else {
      ShardIdFull prefix = block.shard_full();
      int min_split = last_masterchain_state_->monitor_min_split_depth(prefix.workchain);
      if (prefix.pfx_len() > min_split) {
        prefix = shard_prefix(prefix, min_split);
      }

      LOG(DEBUG) << "search for out msg queue proof " << prefix << " " << block;
      auto& small_entry = small_cache_[std::make_pair(dst_shard, block)];
      if (!small_entry.result.is_null()) {
        entry->result[block] = small_entry.result;
        entry->from_small_cache++;
        alarm_timestamp().relax(small_entry.timeout = td::Timestamp::in(CACHE_TTL));
      } else {
        small_entry.pending_entries.push_back(entry);
        ++entry->pending;
        new_queries[prefix].push_back(block);
      }
    }
  }
  if (entry->pending == 0) {
    finish_query(entry);
  }
}

void OutMsgQueueImporter::get_proof_local(std::shared_ptr<CacheEntry> entry, BlockIdExt block) {
  if (!check_timeout(entry)) {
    return;
  }
  td::actor::send_closure(
      manager_, &ValidatorManager::wait_block_state_short, block, 0, entry->timeout, false,
      [=, SelfId = actor_id(this), manager = manager_, timeout = entry->timeout,
       retry_after = td::Timestamp::in(0.1)](td::Result<Ref<ShardState>> R) mutable {
        if (R.is_error()) {
          LOG(DEBUG) << "Failed to get block state for " << block << ": " << R.move_as_error();
          delay_action([=]() { td::actor::send_closure(SelfId, &OutMsgQueueImporter::get_proof_local, entry, block); },
                       retry_after);
          return;
        }
        auto state = R.move_as_ok();
        if (block.seqno() == 0) {
          std::vector<td::Ref<OutMsgQueueProof>> proof = {
              td::Ref<OutMsgQueueProof>(true, block, state->root_cell(), td::Ref<vm::Cell>{}, true)};
          td::actor::send_closure(SelfId, &OutMsgQueueImporter::got_proof, entry, std::move(proof), ProofSource::Local);
          return;
        }
        td::actor::send_closure(
            manager, &ValidatorManager::wait_block_data_short, block, 0, timeout,
            [=](td::Result<Ref<BlockData>> R) mutable {
              if (R.is_error()) {
                LOG(DEBUG) << "Failed to get block data for " << block << ": " << R.move_as_error();
                delay_action(
                    [=]() { td::actor::send_closure(SelfId, &OutMsgQueueImporter::get_proof_local, entry, block); },
                    retry_after);
                return;
              }
              Ref<vm::Cell> block_state_proof = create_block_state_proof(R.ok()->root_cell()).move_as_ok();
              std::vector<td::Ref<OutMsgQueueProof>> proof = {
                  td::Ref<OutMsgQueueProof>(true, block, state->root_cell(), std::move(block_state_proof), true)};
              td::actor::send_closure(SelfId, &OutMsgQueueImporter::got_proof, entry, std::move(proof),
                                      ProofSource::Local);
            });
      });
}

void OutMsgQueueImporter::got_proof(std::shared_ptr<CacheEntry> entry, std::vector<td::Ref<OutMsgQueueProof>> proofs,
                                    ProofSource proof_source) {
  if (!check_timeout(entry)) {
    return;
  }
  // TODO: maybe save proof to small cache? It would allow other queries to reuse this result
  for (auto& p : proofs) {
    auto block_id = p->block_id_;
    if (entry->result.emplace(block_id, std::move(p)).second) {
      CHECK(entry->pending > 0);
      switch (proof_source) {
        case ProofSource::SmallCache:
          entry->from_small_cache++;
          break;
        case ProofSource::Broadcast:
          entry->from_broadcast++;
          break;
        case ProofSource::Query:
          entry->from_query++;
          break;
        case ProofSource::Local:
          entry->from_local++;
          break;
      }
      if (--entry->pending == 0) {
        finish_query(entry);
      }
    }
  }
}

void OutMsgQueueImporter::finish_query(std::shared_ptr<CacheEntry> entry) {
  FLOG(INFO) {
    sb << "Done importing neighbor msg queues for shard " << entry->dst_shard.to_str() << " from";
    for (const BlockIdExt& block : entry->blocks) {
      sb << " " << block.id.to_str();
    }
    sb << " in " << entry->timer.elapsed() << "s";
    sb << " sources{";
    if (entry->from_broadcast) {
      sb << " broadcast=" << entry->from_broadcast;
    }
    if (entry->from_small_cache) {
      sb << " small_cache=" << entry->from_small_cache;
    }
    if (entry->from_local) {
      sb << " local=" << entry->from_local;
    }
    if (entry->from_query) {
      sb << " query=" << entry->from_query;
    }
    sb << "}";

    if (!small_cache_.empty()) {
      sb << " small_cache_size=" << small_cache_.size();
    }
    if (!cache_.empty()) {
      sb << " cache_size=" << cache_.size();
    }
  };

  entry->done = true;
  CHECK(entry->blocks.size() == entry->result.size());
  alarm_timestamp().relax(entry->timeout = td::Timestamp::in(CACHE_TTL));
  for (auto& p : entry->promises) {
    p.first.set_result(entry->result);
  }
  entry->promises.clear();
}

bool OutMsgQueueImporter::check_timeout(std::shared_ptr<CacheEntry> entry) {
  if (entry->timeout.is_in_past()) {
    FLOG(DEBUG) {
      sb << "Aborting importing neighbor msg queues for shard " << entry->dst_shard.to_str() << " from";
      for (const BlockIdExt& block : entry->blocks) {
        sb << " " << block.id.to_str();
      }
      sb << ": timeout";
    };
    for (auto& p : entry->promises) {
      p.first.set_error(td::Status::Error(ErrorCode::timeout, "timeout"));
    }
    entry->promises.clear();
    auto it = cache_.find({entry->dst_shard, entry->blocks});
    if (it != cache_.end() && it->second == entry) {
      cache_.erase(it);
    }
    return false;
  }
  return true;
}

void OutMsgQueueImporter::alarm() {
  for (auto it = cache_.begin(); it != cache_.end();) {
    auto& promises = it->second->promises;
    if (it->second->timeout.is_in_past()) {
      if (!it->second->done) {
        FLOG(DEBUG) {
          sb << "Aborting importing neighbor msg queues for shard " << it->second->dst_shard.to_str() << " from";
          for (const BlockIdExt& block : it->second->blocks) {
            sb << " " << block.id.to_str();
          }
          sb << ": timeout";
        };
        for (auto& p : promises) {
          p.first.set_error(td::Status::Error(ErrorCode::timeout, "timeout"));
        }
        promises.clear();
      }
      it = cache_.erase(it);
      continue;
    }
    alarm_timestamp().relax(it->second->timeout);
    size_t j = 0;
    for (auto& p : promises) {
      if (p.second.is_in_past()) {
        p.first.set_error(td::Status::Error(ErrorCode::timeout, "timeout"));
      } else {
        alarm_timestamp().relax(p.second);
        promises[j++] = std::move(p);
      }
    }
    promises.resize(j);
    ++it;
  }

  for (auto it = small_cache_.begin(); it != small_cache_.end();) {
    td::remove_if(it->second.pending_entries,
                  [](const std::shared_ptr<CacheEntry>& entry) { return entry->done || entry->promises.empty(); });
    if (it->second.timeout.is_in_past()) {
      if (it->second.pending_entries.empty()) {
        it = small_cache_.erase(it);
      } else {
        ++it;
      }
    } else {
      alarm_timestamp().relax(it->second.timeout);
      ++it;
    }
  }
}

}  // namespace validator
}  // namespace ton
