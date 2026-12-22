/*
 * Copyright (c) 2025-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */

#include "consensus/simplex/state.h"
#include "consensus/stats.h"
#include "consensus/utils.h"
#include "td/actor/SharedFuture.h"
#include "td/actor/coro_utils.h"

#include "bus.h"

namespace ton::validator::consensus::simplex {

namespace {

struct SlotState {
  SlotState(td::Unit) {
  }

  std::optional<CandidateRef> pending_block;
  // Cancelled when finalization advances past this slot
  td::CancellationTokenSource validation_cancellation;
  std::optional<CandidateId> voted_notar;
  std::optional<CandidateId> notar_cert;
  bool voted_skip = false;
  bool voted_final = false;
};

class ConsensusImpl : public td::actor::SpawnsWith<Bus>, public td::actor::ConnectsTo<Bus> {
  using State = ConsensusState<SlotState, td::Unit>;

 public:
  TON_RUNTIME_DEFINE_EVENT_HANDLER();

  static bool should_be_spawned(const Bus& bus) {
    return bus.is_validator();
  }

  void start_up() override {
    auto [awaiter, promise] = td::actor::StartedTask<StartEvent>::make_bridge();

    auto& bus = *owning_bus();

    slots_per_leader_window_ = bus.config.slots_per_leader_window;
    params_ = bus.config.noncritical_params;
    first_block_timeout_ = params_.first_block_timeout;
    state_.emplace(State({}));

    for (const auto& vote : bus.bootstrap_votes) {
      auto slot = state_->slot_at(vote.referenced_slot());
      if (!slot.has_value()) {
        continue;
      }

      auto notar_fn = [&](const NotarizeVote& notar_vote) {
        if (slot->state->voted_notar.has_value() && slot->state->voted_notar != notar_vote.id) {
          // Note that a bug might have caused conflicting votes to be casted. In this case, Pool
          // will crash but not before database durably stores the votes, so in bootstrap_votes we
          // might observe conflicts. In such a case, at least let's not corrupt local per-slot
          // invariants.
          LOG(WARNING) << "Dropping corrupted " << notar_vote;
          return;
        }
        slot->state->voted_notar = notar_vote.id;
      };
      auto final_fn = [&](const FinalizeVote& final_vote) {
        if (slot->state->voted_skip ||
            (slot->state->voted_notar.has_value() && slot->state->voted_notar != final_vote.id)) {
          LOG(WARNING) << "Dropping corrupted " << final_vote;
          return;
        }
        slot->state->voted_final = true;
      };
      auto skip_fn = [&](const SkipVote& skip_vote) {
        if (slot->state->voted_final) {
          LOG(WARNING) << "Dropping corrupted " << skip_vote;
          return;
        }
        slot->state->voted_skip = true;
      };
      std::visit(td::overloaded(notar_fn, final_fn, skip_fn), vote.vote);
    }

    if (auto window = bus.first_nonannounced_window) {
      auto start_slot = (window - 1) * slots_per_leader_window_;
      auto end_slot = window * slots_per_leader_window_;
      for (td::uint32 i = start_slot; i < end_slot; ++i) {
        auto slot = state_->slot_at(i);
        if (slot.has_value() && !slot->state->voted_final) {
          slot->state->voted_skip = true;
          owning_bus().publish<BroadcastVote>(SkipVote{i}).start().detach();
        }
      }
    }

    start_up_cont().start().detach();
  }

  void tear_down() override {
    state_.reset();
    our_validated_blocks_.clear();
  }

  td::actor::Task<> start_up_cont() {
    auto& bus = *owning_bus();
    if (bus.first_nonannounced_window == 0 && bus.collator_schedule->is_expected_collator(bus.local_id->idx, 0)) {
      if (bus.expected_start_time) {
        co_await td::actor::coro_sleep(bus.expected_start_time - UPCOMING_FIRST_WINDOW_BEFORE);
      }
      owning_bus().publish<OurLeaderWindowUpcoming>(0);
    }
    co_return {};
  }

  template <>
  void handle(BusHandle, std::shared_ptr<const StopRequested>) {
    stop();
  }

  template <>
  void handle(BusHandle, std::shared_ptr<const NoncriticalParamsUpdated> event) {
    params_ = event->params;
  }

  template <>
  void handle(BusHandle, std::shared_ptr<const FinalizationObserved> event) {
    state_->notify_finalized(event->id.slot);
  }

  template <>
  void handle(BusHandle bus, std::shared_ptr<const NotarizationObserved> event) {
    process_notarization_observed(bus, event).start().detach();
  }

  template <>
  void handle(BusHandle, std::shared_ptr<const LeaderWindowObserved> event) {
    auto& bus = *owning_bus();
    td::uint32 new_window = event->start_slot / slots_per_leader_window_;
    current_window_ = new_window;

    if (previous_window_had_skip_) {
      first_block_timeout_ = std::min<std::chrono::duration<double>>(
          first_block_timeout_ * params_.first_block_timeout_multiplier, params_.first_block_timeout_cap);
    } else {
      first_block_timeout_ = params_.first_block_timeout;
    }

    td::uint32 offset = event->start_slot % slots_per_leader_window_;
    if (offset == 0) {
      previous_window_had_skip_ = false;

      if (bus.collator_schedule->is_expected_collator(bus.local_id->idx, event->start_slot)) {
        start_generation(event->base, event->start_slot).start().detach();
      }
    }

    td::uint32 next_window_start = (new_window + 1) * slots_per_leader_window_;
    if (bus.collator_schedule->is_expected_collator(bus.local_id->idx, next_window_start)) {
      owning_bus().publish<OurLeaderWindowUpcoming>(next_window_start);
    }

    if (timeout_slot_ <= event->start_slot) {
      timeout_slot_ = event->start_slot + 1;
      timeout_base_ = td::Timestamp::in(std::chrono::round<std::chrono::nanoseconds>(first_block_timeout_));
      alarm_timestamp() = td::Timestamp::in(params_.target_rate, timeout_base_);
    }

    while (!our_validated_blocks_.empty() && our_validated_blocks_.begin()->first < event->start_slot) {
      our_validated_blocks_.erase(our_validated_blocks_.begin());
    }
  }

  void alarm() override {
    td::uint32 range_start = timeout_slot_ - 1;
    td::uint32 window_start = range_start - range_start % slots_per_leader_window_;
    td::uint32 window_end = window_start + slots_per_leader_window_;
    for (td::uint32 i = range_start; i < window_end; ++i) {
      auto slot = state_->slot_at(i);
      if (slot && !slot->state->voted_final) {
        owning_bus().publish<BroadcastVote>(SkipVote{i}).start().detach();
        slot->state->voted_skip = true;
        previous_window_had_skip_ = true;
      }
    }
    timeout_slot_ = window_end;
  }

  template <>
  void handle(BusHandle, std::shared_ptr<const CandidateReceived> event) {
    td::uint32 slot_idx = event->candidate->id.slot;
    td::uint32 first_too_new_slot = (current_window_ + params_.max_leader_window_desync + 1) * slots_per_leader_window_;
    if (slot_idx >= first_too_new_slot) {
      LOG(WARNING) << "Dropping too new candidate from " << event->candidate->leader << " : slot=" << slot_idx
                   << ", current_window=" << current_window_ * slots_per_leader_window_;
      return;
    }
    auto slot = state_->slot_at(slot_idx);
    if (!slot.has_value()) {
      return;
    }
    if (slot->state->voted_notar) {
      return;
    }

    const auto& candidate = event->candidate;

    if (candidate->parent_id.has_value() && candidate->parent_id->slot >= candidate->id.slot) {
      // FIXME: report misbehavior
      return;
    }

    if (slot->state->pending_block.has_value()) {
      if (slot->state->pending_block.value()->id != candidate->id) {
        // FIXME: Report misbehavior
      }
      return;
    }

    slot->state->pending_block = candidate;
    // Trace every candidate this node did not itself collate. A delegated one qualifies: its
    // leader is this node, but the window ran on the collator's bus, so without the event here
    // the validator would have no trace for the round at all — no validation wait, and an empty
    // delegated round counted by nobody.
    if (candidate->collated_by(*owning_bus()) != owning_bus()->local_adnl_id) {
      owning_bus().publish<TraceEvent>(stats::CandidateReceived::create(candidate, false));
    }
    auto task = try_notarize(candidate, slot->state->validation_cancellation.get_cancellation_token()).start();
    td::connect(
        [id = candidate->id](td::Result<> R) {
          if (R.is_error() && R.error().code() != ErrorCode::cancelled) {
            LOG(ERROR) << "Failed to notarize " << id << ": " << R.error();
          }
        },
        std::move(task));
  }

 private:
  td::actor::Task<> start_generation(ParentId base, td::uint32 start_slot) {
    auto parent = co_await owning_bus().publish<ResolveState>(base);
    td::Timestamp start_time = td::Timestamp::now();
    if (parent.gen_utime_exact.has_value()) {
      start_time = std::max(start_time, td::Timestamp::at_unix(*parent.gen_utime_exact) + params_.target_rate);
      start_time = std::min(start_time, td::Timestamp::in(params_.target_rate));
    }

    if (current_window_ != start_slot / slots_per_leader_window_) {
      co_return {};
    }

    owning_bus().publish<OurLeaderWindowStarted>(base, parent.state, start_slot, start_slot + slots_per_leader_window_,
                                                 start_time);
    co_return {};
  }

  td::actor::Task<> try_notarize(CandidateRef candidate, td::CancellationToken cancellation_token) {
    auto store_candidate = owning_bus().publish<StoreCandidate>(candidate).start();

    std::vector<td::actor::Task<ChainStateData>> tasks;
    tasks.push_back(wait_for_parent_normal(candidate));
    tasks.push_back(wait_for_parent_optimistic(candidate));
    auto parent = co_await td::actor::any(std::move(tasks),
                                          /* ignore_errors = */ {false, true});
    if (parent.maybe_misbehavior) {
      owning_bus().publish<MisbehaviorReport>(candidate->leader, *parent.maybe_misbehavior);
      co_return {};
    }

    if (!candidate->is_empty() && parent.gen_utime_exact.has_value()) {
      auto earliest = td::Timestamp::at_unix(*parent.gen_utime_exact) + params_.min_block_interval;
      if (!earliest.is_in_past()) {
        co_await td::actor::coro_sleep(earliest);
      }
    }

    co_await cancellation_token.check();
    auto validation_result = co_await owning_bus().publish<ValidationRequest>(
        candidate, parent.prev_block_ids, parent.prev_state_roots, parent.is_prev_normal_tip, cancellation_token);

    if (validation_result.has<CandidateReject>()) {
      LOG(WARNING) << "Candidate " << candidate->id
                   << " is rejected: " << validation_result.get<CandidateReject>().reason;
      // FIXME: Report misbehavior
      co_return {};
    }
    our_validated_blocks_[candidate->id.slot].set(ValidatedBlockInfo{
        .candidate_id = candidate->id,
        .block_id = candidate->block_id(),
        .gen_utime_exact =
            candidate->is_empty() ? parent.gen_utime_exact : validation_result.get<CandidateAccept>().ok_from_utime,
    });
    co_await std::move(store_candidate);
    co_await cancellation_token.check();

    // When we validated block after wait_for_parent_optimistic, we still need WaitForParent before voting
    if (auto maybe_misbehavior = co_await owning_bus().publish<WaitForParent>(candidate)) {
      owning_bus().publish<MisbehaviorReport>(candidate->leader, *maybe_misbehavior);
      co_return {};
    }

    auto slot = state_->slot_at(candidate->id.slot);
    if (!slot) {
      co_return {};
    }
    slot->state->voted_notar = candidate->id;

    owning_bus().publish<BroadcastVote>(NotarizeVote{candidate->id}).start().detach();
    try_vote_final(*slot);  // If we've observed NotarCert already, it might be possible to vote final.
    co_return {};
  }

  struct ChainStateData {
    std::optional<MisbehaviorRef> maybe_misbehavior = std::nullopt;
    std::vector<BlockIdExt> prev_block_ids = {};
    std::vector<Ref<vm::Cell>> prev_state_roots = {};  // optional - not required in basechain with full collated data
    bool is_prev_normal_tip = false;
    std::optional<double> gen_utime_exact = std::nullopt;
  };

  td::actor::Task<ChainStateData> wait_for_parent_normal(CandidateRef candidate) {
    auto maybe_misbehavior = co_await owning_bus().publish<WaitForParent>(candidate);
    if (maybe_misbehavior) {
      co_return ChainStateData{.maybe_misbehavior = std::move(maybe_misbehavior)};
    }
    auto parent = co_await owning_bus().publish<ResolveState>(candidate->parent_id);
    co_return ChainStateData{
        .prev_block_ids = parent.state->block_ids(),
        .prev_state_roots = parent.state->state(),
        .is_prev_normal_tip = parent.state->as_normal().has_value(),
        .gen_utime_exact = parent.gen_utime_exact,
    };
  }

  td::actor::Task<ChainStateData> wait_for_parent_optimistic(CandidateRef candidate) {
    // Wait for validation of the previous block
    // This does not work in masterchain and without full_collated_data because we don't want to process shard states
    if (owning_bus()->is_masterchain() || !owning_bus()->config.full_collated_data_enabled) {
      co_return td::Status::Error("not supported");
    }
    if (candidate->id.slot % slots_per_leader_window_ == 0) {
      co_return td::Status::Error("first slot in window");
    }
    td::uint32 parent_slot = candidate->id.slot - 1;
    if (parent_slot < current_window_ * slots_per_leader_window_) {
      co_return td::Status::Error("too old");
    }
    auto parent = co_await our_validated_blocks_[parent_slot].get();
    if (parent.candidate_id != candidate->parent_id) {
      // Maybe report misbehavior?
      co_return td::Status::Error("wrong parent id");
    }
    co_return ChainStateData{
        .prev_block_ids = {parent.block_id},
        .is_prev_normal_tip = true,
        .gen_utime_exact = parent.gen_utime_exact,
    };
  }

  td::actor::Task<> process_notarization_observed(BusHandle, std::shared_ptr<const NotarizationObserved> event) {
    auto slot = state_->slot_at(event->id.slot);
    if (!slot.has_value()) {
      co_return {};
    }

    if (timeout_slot_ <= event->id.slot + 1) {
      if ((event->id.slot + 1) % slots_per_leader_window_ == 0) {
        // If we are at the end of the window, we defer setting timeout to LeaderWindowObserved.
        // Note that the condition `timeout_slot_ <= event->id.slot` can't be true if
        // LeaderWindowObserver for the next slot already ran.
        timeout_slot_ = event->id.slot + 1;
      } else {
        // Otherwise, we want to set timeout for notarization of the slot following this one.
        timeout_slot_ = event->id.slot + 2;
      }

      // In the first case above, alarm_timestamp() is very likely to be at this position via
      // NotarCert of the previous slot but in case we missed the certificate let's give the
      // certificate as much time as protocol allows to arrive.
      alarm_timestamp() = td::Timestamp::in(
          (timeout_slot_ - current_window_ * slots_per_leader_window_) * params_.target_rate, timeout_base_);
    }

    slot->state->notar_cert = event->id;
    try_vote_final(*slot);
    co_return {};
  }

  void try_vote_final(State::SlotRef slot) {
    CHECK(slot.state->voted_notar || slot.state->notar_cert);

    if (!slot.state->voted_skip && !slot.state->voted_final && slot.state->voted_notar == slot.state->notar_cert) {
      owning_bus().publish<BroadcastVote>(FinalizeVote{*slot.state->voted_notar}).start().detach();
      slot.state->voted_final = true;
    }
  }

  td::uint32 slots_per_leader_window_;
  NewConsensusConfig::NoncriticalParams params_;

  td::Timestamp timeout_base_;
  td::uint32 timeout_slot_ = 0;  // By alarm_timestamp(), slots < timeout_slot_ should be notarized.
  std::chrono::duration<double> first_block_timeout_;
  bool previous_window_had_skip_ = false;
  std::optional<State> state_;
  td::uint32 current_window_ = 0;

  struct ValidatedBlockInfo {
    CandidateId candidate_id;
    BlockIdExt block_id;
    std::optional<double> gen_utime_exact;
  };
  std::map<td::uint32, td::actor::AsyncValue<ValidatedBlockInfo>> our_validated_blocks_;

  static constexpr double UPCOMING_FIRST_WINDOW_BEFORE = 5.0;
};

}  // namespace

void Consensus::register_in(td::actor::Runtime& runtime) {
  runtime.register_actor<ConsensusImpl>("SimplexConsensus");
}

}  // namespace ton::validator::consensus::simplex
