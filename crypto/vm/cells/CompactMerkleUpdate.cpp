/*
* Copyright (c) 2025-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */
#include "td/utils/HashMap.h"
#include "vm/dict.h"
#include "vm/excno.hpp"

#include "CompactMerkleUpdate.h"
#include "MerkleProof.h"
#include "MerkleUpdate.h"

namespace vm {

namespace {

constexpr unsigned BITS_PER_OLD_COMPACT_SLICE = 950;
constexpr unsigned MAX_OLD_COMPACT_SIZE = 2 << 20;

td::Status compare_cells(Ref<Cell> a, unsigned merkle_depth_a, Ref<Cell> b, unsigned merkle_depth_b) {
  if (a->get_level_mask().apply(merkle_depth_a) != b->get_level_mask().apply(merkle_depth_b)) {
    return td::Status::Error("level mask mismatch");
  }
  for (unsigned i = 0; i <= std::max(merkle_depth_a, merkle_depth_b); ++i) {
    if (a->get_hash(std::min(i, merkle_depth_a)) != b->get_hash(std::min(i, merkle_depth_b))) {
      return td::Status::Error("cell hash mismatch");
    }
    if (a->get_depth(std::min(i, merkle_depth_a)) != b->get_depth(std::min(i, merkle_depth_b))) {
      return td::Status::Error("cell depth mismatch");
    }
  }
  return td::Status::OK();
}

class CompactMerkleUpdateApply {
 public:
  td::Result<Ref<Cell>> apply(Ref<Cell> from, Ref<Cell> old_compact, Ref<Cell> update_to, StoreCellHint *hint = nullptr,
                              td::CancellationToken cancellation_token = {}) {
    try {
      hint_ = hint;
      if (hint_ != nullptr) {
        *hint_ = StoreCellHint{};
      }
      cancellation_token_ = std::move(cancellation_token);
      TRY_STATUS(unpack_old_compact(std::move(old_compact)));
      TRY_STATUS(dfs_from(std::move(from)));
      TRY_STATUS(ensure_old_eof());
      return dfs_to(std::move(update_to), 0);
    } catch (VmError &e) {
      return e.as_status();
    } catch (VmVirtError &e) {
      return e.as_status();
    } catch (CellBuilder::CellWriteError &) {
      return td::Status::Error("cell write error");
    } catch (CellBuilder::CellCreateError &) {
      return td::Status::Error("cell create error");
    }
  }

 private:
  using Key = std::pair<Cell::Hash, unsigned>;
  StoreCellHint *hint_ = nullptr;
  td::CancellationToken cancellation_token_;
  td::HashMap<Cell::Hash, std::pair<Ref<Cell>, bool>> known_cells_;  // hash -> (cell, is from left)
  td::HashMap<Key, Ref<Cell>> ready_cells_;
  std::vector<CellSlice> old_compact_slices_;
  size_t current_idx_ = 0;

  td::Status dfs_from(Ref<Cell> cell) {
    if (!known_cells_.emplace(cell->get_hash(), std::make_pair(cell, true)).second) {
      return td::Status::OK();
    }
    TRY_RESULT(visit, next_old_bit());
    if (!visit) {
      return td::Status::OK();
    }
    // Check cancellation here: visiting old state is a potentially heavy operation
    TRY_STATUS(cancellation_token_.check());
    bool spec;
    CellSlice cs = load_cell_slice_special(cell, spec);
    for (unsigned i = 0; i < cs.size_refs(); i++) {
      TRY_STATUS(dfs_from(cs.prefetch_ref(i)));
    }
    return td::Status::OK();
  }

  td::Result<Ref<Cell>> dfs_to(Ref<Cell> cell, int merkle_depth) {
    CellHash hash = cell->get_hash(merkle_depth);
    CellSlice cs{NoVm{}, cell};
    if (cs.special_type() == Cell::SpecialType::PrunnedBranch) {
      if ((int)cell->get_level() == merkle_depth + 1) {
        auto it = known_cells_.find(hash);
        TRY_BOOL_MSG(it != known_cells_.end(), PSTRING() << "unknown prunned branch " << hash.to_hex());
        auto [cell2, is_from_left] = it->second;
        TRY_STATUS(compare_cells(cell2, cell2->get_level(), cell, merkle_depth));
        if (hint_ != nullptr && is_from_left) {
          hint_->prev_state_cells.insert(hash);
        }
        return cell2;
      }
      known_cells_[hash].first = cell;
      return cell;
    }
    Key key{cell->get_hash(), merkle_depth};
    if (auto it = ready_cells_.find(key); it != ready_cells_.end()) {
      return it->second;
    }

    int child_merkle_depth = cs.child_merkle_depth(merkle_depth);
    CellBuilder cb;
    cb.store_bits(cs.fetch_bits(cs.size()));
    for (unsigned i = 0; i < cs.size_refs(); i++) {
      TRY_RESULT(ref, dfs_to(cs.prefetch_ref(i), child_merkle_depth));
      cb.store_ref(std::move(ref));
    }
    auto hash_hint = [&](unsigned level, const Cell::LevelMask &, CellHash &hash) {
      hash = cell->get_hash(std::min<int>(level, merkle_depth));
      return true;
    };
    auto res = cb.finalize(cs.is_special(), std::move(hash_hint));
    ready_cells_.emplace(key, res);
    known_cells_[hash].first = res;
    return res;
  }

  td::Status unpack_old_compact(Ref<Cell> old_compact) {
    td::uint32 idx = 0;
    bool last = false;
    td::uint32 total = 0;
    auto S = Dictionary(std::move(old_compact), 32)
                 .check_for_each([&](Ref<CellSlice> csr, td::ConstBitPtr key, int key_len) -> td::Status {
                   TRY_BOOL_MSG(!last, "wrong slice size");
                   CHECK(key_len == 32);
                   CellSlice cs = std::move(csr.write());
                   TRY_BOOL_MSG(td::BitArray<32>{key} == td::BitArray<32>{idx}, "wrong key");
                   TRY_BOOL_MSG(cs.size() >= 32 && (td::uint32)cs.fetch_long(32) == idx, "wrong slice prefix");
                   TRY_BOOL_MSG(cs.size() > 0 && cs.size() <= BITS_PER_OLD_COMPACT_SLICE, "wrong slice size");
                   TRY_BOOL_MSG(cs.size_refs() == 0, "unexpected slice refs");
                   last = cs.size() < BITS_PER_OLD_COMPACT_SLICE;
                   total += cs.size();
                   TRY_BOOL_MSG(total <= MAX_OLD_COMPACT_SIZE, "too big old compact");
                   old_compact_slices_.push_back(std::move(cs));
                   ++idx;
                   return td::Status::OK();
                 });
    TRY_STATUS_PREFIX(std::move(S), "invalid old_compact format: ");
    return td::Status::OK();
  }

  td::Result<bool> next_old_bit() {
    if (current_idx_ < old_compact_slices_.size() && old_compact_slices_[current_idx_].empty()) {
      ++current_idx_;
    }
    TRY_BOOL_MSG(current_idx_ < old_compact_slices_.size(), "not enough bits in old_compact");
    return old_compact_slices_[current_idx_].fetch_long(1);
  }

  td::Status ensure_old_eof() {
    TRY_BOOL_MSG(current_idx_ == old_compact_slices_.size() || old_compact_slices_.back().empty(),
                 "extra bits in old_compact");
    return td::Status::OK();
  }
};

class CompactMerkleUpdateLeftBuilder {
 public:
  td::Result<Ref<Cell>> generate_old_compact(Ref<Cell> cell, td::Span<CellUsageTree *> usage_trees) {
    try {
      for (auto *tree : usage_trees) {
        dfs1(cell, *tree, tree->root_id());
      }
      dfs2(cell);
      TRY_BOOL_MSG(old_bits_ <= MAX_OLD_COMPACT_SIZE, "too big old compact");

      Dictionary dict{32};
      std::vector<td::BitArray<32>> keys(values_.size());
      for (td::uint32 i = 0; i < keys.size(); ++i) {
        keys[i] = td::BitArray<32>{i};
        values_[i].first = keys[i].bits();
      }
      TRY_BOOL_MSG(dict.multiset(values_), "failed to build old_compact");
      Ref<Cell> result = dict.get_root_cell();
      TRY_BOOL_MSG(result.not_null(), "failed to build old_compact");
      return std::move(result);
    } catch (VmError &e) {
      return e.as_status();
    } catch (CellBuilder::CellWriteError &) {
      return td::Status::Error("cell write error");
    } catch (CellBuilder::CellCreateError &) {
      return td::Status::Error("cell create error");
    }
  }

 private:
  std::vector<std::pair<td::ConstBitPtr, Ref<CellBuilder>>> values_;
  td::HashSet<CellHash> marked_, visited_;
  size_t old_bits_ = 0;

  void dfs1(Ref<Cell> cell, const CellUsageTree &tree, CellUsageTree::NodeId node_id) {
    if (!tree.has_mark(node_id)) {
      return;
    }
    marked_.insert(cell->get_hash());
    CellSlice cs{NoVm{}, cell};
    for (unsigned i = 0; i < cs.size_refs(); i++) {
      dfs1(cs.prefetch_ref(i), tree, tree.get_child(node_id, i));
    }
  }

  void dfs2(Ref<Cell> cell) {
    if (!visited_.insert(cell->get_hash()).second) {
      return;
    }
    bool visit = marked_.contains(cell->get_hash());
    push_bool(visit);
    if (visit) {
      CellSlice cs{NoVm{}, cell};
      for (unsigned i = 0; i < cs.size_refs(); i++) {
        dfs2(cs.prefetch_ref(i));
      }
    }
  }

  void push_bool(bool x) {
    ++old_bits_;
    if (values_.empty() || values_.back().second->size() == 32 + BITS_PER_OLD_COMPACT_SLICE) {
      size_t idx = values_.size();
      values_.emplace_back(nullptr, Ref<CellBuilder>{true});
      values_.back().second.write().store_long(idx, 32);
    }
    values_.back().second.write().store_long(x, 1);
  }
};

class CompactMerkleUpdateRightBuilder {
 public:
  td::Result<Ref<Cell>> generate(Ref<Cell> root, td::Span<CellUsageTree *> usage_trees) {
    try {
      usage_trees_ = usage_trees;
      return CellBuilder::create_merkle_proof(dfs(root, 0));
    } catch (VmError &e) {
      return e.as_status();
    } catch (CellBuilder::CellWriteError &) {
      return td::Status::Error("cell write error");
    } catch (CellBuilder::CellCreateError &) {
      return td::Status::Error("cell create error");
    }
  }

 private:
  td::HashMap<CellHash, std::pair<Ref<Cell>, unsigned>> cells_;
  td::Span<CellUsageTree *> usage_trees_;

  Ref<Cell> dfs(Ref<Cell> cell, unsigned merkle_depth) {
    if (auto it = cells_.find(cell->get_hash()); it != cells_.end()) {
      auto &[res, res_merkle_depth] = it->second;
      if (res_merkle_depth == merkle_depth || res->get_level() == 0) {
        return res;
      }
      return CellBuilder::create_pruned_branch(cell, merkle_depth + 1);
    }

    CellUsageTree::NodePtr node;
    if (cell->is_loaded()) {
      auto loaded_cell = cell->load_cell().move_as_ok();
      if (!(loaded_cell.data_cell->size_refs() == 0 &&
            (loaded_cell.data_cell->size() <= 8 + 16 + 256 || loaded_cell.data_cell->get_level() > 0))) {
        node = loaded_cell.tree_node;
      }
    } else {
      node = cell->get_tree_node();
    }
    if (auto *tree = node.find_from_trees(usage_trees_)) {
      tree->mark_path(node.node_id());
      auto res = CellBuilder::create_pruned_branch(cell, merkle_depth + 1);
      cells_.emplace(cell->get_hash(), std::make_pair(res, merkle_depth));
      return res;
    }
    CellSlice cs(NoVm(), cell);
    unsigned children_merkle_depth = cs.child_merkle_depth(merkle_depth);
    CellBuilder cb;
    cb.store_bits(cs.fetch_bits(cs.size()));
    for (unsigned i = 0; i < cs.size_refs(); i++) {
      cb.store_ref(dfs(cs.prefetch_ref(i), children_merkle_depth));
    }
    auto hash_hint = [&](unsigned level, const Cell::LevelMask &, CellHash &hash) {
      if (level <= merkle_depth) {
        hash = cell->get_hash(level);
        return true;
      }
      return false;
    };
    auto res = cb.finalize(cs.is_special(), std::move(hash_hint));
    cells_.emplace(cell->get_hash(), std::make_pair(res, merkle_depth));
    return res;
  }
};

}  // namespace

// compact_merkle_update#04 {X:Type} old_hash:bits256 new_hash:bits256 old_depth:uint16 new_depth:uint16
//  old_compact:^Cell new:^(MERKLE_PROOF X) = CompactMerkleUpdate X;

td::Result<CompactMerkleUpdate::Unpacked> CompactMerkleUpdate::unpack_validate_header(Ref<Cell> update) {
  TRY_BOOL_MSG(update.not_null(), "cell is null");
  TRY_BOOL_MSG(update->get_level() == 0, "update has non-zero level");
  CellSlice cs{NoVm{}, std::move(update)};
  TRY_BOOL_MSG(cs.is_valid(), "failed to load cell");
  TRY_BOOL_MSG(!cs.is_special(), "cell is special");
  TRY_BOOL_MSG(cs.size() == 8 + 256 + 256 + 16 + 16 && cs.size_refs() == 2, "invalid cell size");
  TRY_BOOL_MSG(cs.fetch_long(8) == 4, "invalid tag");
  td::Bits256 old_hash, new_hash;
  cs.fetch_bits_to(old_hash);
  cs.fetch_bits_to(new_hash);
  auto old_depth = (td::uint16)cs.fetch_long(16);
  auto new_depth = (td::uint16)cs.fetch_long(16);
  TRY_BOOL_MSG(old_depth <= Cell::max_depth, "too big old depth");
  TRY_BOOL_MSG(new_depth <= Cell::max_depth, "too big new depth");

  CellSlice right_cs{NoVm{}, cs.prefetch_ref(1)};
  TRY_BOOL_MSG(right_cs.is_valid(), "failed to load right subtree");
  TRY_BOOL_MSG(right_cs.special_type() == CellTraits::SpecialType::MerkleProof, "right child is not MerkleProof");
  right_cs.skip_first(8);
  td::Bits256 right_hash;
  right_cs.fetch_bits_to(right_hash);
  auto right_depth = (td::uint16)right_cs.fetch_long(16);
  TRY_BOOL_MSG(new_hash == right_hash, "new hash mismatch");
  TRY_BOOL_MSG(new_depth == right_depth, "new depth mismatch");
  return Unpacked{.old_hash = old_hash,
                  .new_hash = new_hash,
                  .old_depth = old_depth,
                  .new_depth = new_depth,
                  .old_compact = cs.prefetch_ref(0),
                  .new_root = right_cs.prefetch_ref()};
}

td::Result<Ref<Cell>> CompactMerkleUpdate::apply(Ref<Cell> from, Ref<Cell> update, StoreCellHint *hint,
                                                 td::CancellationToken cancellation_token) {
  TRY_BOOL_MSG(from.not_null(), "original root is null");
  TRY_BOOL_MSG(from->get_level() == 0, "original root has non-zero level");
  TRY_RESULT(unpacked, unpack_validate_header(update));
  TRY_BOOL_MSG(from->get_hash().as_bits256() == unpacked.old_hash, "old hash mismatch");
  TRY_BOOL_MSG(from->get_depth() == unpacked.old_depth, "old depth mismatch");
  TRY_RESULT(result,
             CompactMerkleUpdateApply{}.apply(std::move(from), std::move(unpacked.old_compact),
                                              std::move(unpacked.new_root), hint, std::move(cancellation_token)));
  TRY_BOOL_MSG(result->get_hash().as_bits256() == unpacked.new_hash, "new hash mismatch");
  TRY_BOOL_MSG(result->get_depth() == unpacked.new_depth, "new depth mismatch");
  return std::move(result);
}

td::Result<Ref<DataCell>> CompactMerkleUpdate::generate(Ref<Cell> from, Ref<Cell> to, CellUsageTree *usage_tree) {
  return generate(std::move(from), std::move(to), td::span_one(usage_tree));
}

td::Result<Ref<DataCell>> CompactMerkleUpdate::generate(Ref<Cell> from, Ref<Cell> to,
                                                        td::Span<CellUsageTree *> usage_trees) {
  TRY_BOOL_MSG(from.not_null() && to.not_null(), "root is null");
  TRY_BOOL_MSG(from->get_level() == 0 && to->get_level() == 0, "root has non-zero level");
  TRY_BOOL_MSG(!usage_trees.empty() && std::find(usage_trees.begin(), usage_trees.end(), nullptr) == usage_trees.end(),
               "invalid usage trees");
  TRY_RESULT(update_to, CompactMerkleUpdateRightBuilder{}.generate(to, usage_trees));
  TRY_RESULT(old_compact, CompactMerkleUpdateLeftBuilder{}.generate_old_compact(from, usage_trees));
  return CellBuilder{}
      .store_long(4, 8)
      .store_bits(from->get_hash().bits(), 256)
      .store_bits(to->get_hash().bits(), 256)
      .store_long(from->get_depth(), 16)
      .store_long(to->get_depth(), 16)
      .store_ref(std::move(old_compact))
      .store_ref(std::move(update_to))
      .finalize_novm_nothrow();
}

td::Result<td::Bits256> AnyMerkleUpdate::get_new_state_hash(Ref<Cell> update) {
  TRY_RESULT(unpacked, unpack_validate_header(std::move(update)));
  return unpacked.new_hash;
}

td::Result<Ref<Cell>> AnyMerkleUpdate::apply(Ref<Cell> from, Ref<Cell> update, StoreCellHint *hint) {
  TRY_BOOL_MSG(update.not_null(), "update is null");
  CellSlice cs{NoVm(), update};
  TRY_BOOL_MSG(cs.is_valid(), "failed to load cell");
  if (cs.is_special()) {
    return MerkleUpdate::apply(std::move(from), std::move(update), hint);
  }
  return CompactMerkleUpdate::apply(std::move(from), std::move(update), hint);
}

td::Result<Ref<Cell>> AnyMerkleUpdate::get_new_root_raw(Ref<Cell> update) {
  TRY_BOOL_MSG(update.not_null(), "update is null");
  CellSlice cs{NoVm(), update};
  TRY_BOOL_MSG(cs.is_valid(), "failed to load cell");
  if (cs.special_type() == CellTraits::SpecialType::MerkleUpdate) {
    return cs.prefetch_ref(1);
  }
  TRY_RESULT(unpacked, CompactMerkleUpdate::unpack_validate_header(std::move(update)));
  return unpacked.new_root;
}

td::Status AnyMerkleUpdate::check_root(Ref<Cell> root, Ref<Cell> update, bool is_new) {
  TRY_RESULT(unpacked, unpack_validate_header(std::move(update)));
  TRY_BOOL_MSG(root.not_null(), "root is null");
  TRY_BOOL_MSG(root->get_hash().as_bits256() == (is_new ? unpacked.new_hash : unpacked.old_hash),
               PSTRING() << (is_new ? "new" : "old") << " root hash mismatch");
  TRY_BOOL_MSG(root->get_depth() == (is_new ? unpacked.new_depth : unpacked.old_depth),
               PSTRING() << (is_new ? "new" : "old") << " root depth mismatch");
  return td::Status::OK();
}

td::Result<AnyMerkleUpdate::Unpacked> AnyMerkleUpdate::unpack_validate_header(Ref<Cell> update) {
  TRY_BOOL_MSG(update.not_null(), "update is null");
  CellSlice cs{NoVm(), update};
  TRY_BOOL_MSG(cs.is_valid(), "failed to load cell");
  if (cs.special_type() == CellTraits::SpecialType::MerkleUpdate) {
    TRY_BOOL_MSG(update->get_level() == 0, "update has non-zero level");
    Unpacked result;
    result.is_compact = false;
    cs.skip_first(8);
    cs.fetch_bits_to(result.old_hash);
    cs.fetch_bits_to(result.new_hash);
    result.old_depth = (td::uint16)cs.fetch_long(16);
    result.new_depth = (td::uint16)cs.fetch_long(16);
    result.new_root = cs.prefetch_ref(1);
    return result;
  }
  TRY_RESULT(result, CompactMerkleUpdate::unpack_validate_header(std::move(update)));
  return Unpacked{.is_compact = true,
                  .old_hash = result.old_hash,
                  .new_hash = result.new_hash,
                  .old_depth = result.old_depth,
                  .new_depth = result.new_depth,
                  .new_root = result.new_root};
}

}  // namespace vm
