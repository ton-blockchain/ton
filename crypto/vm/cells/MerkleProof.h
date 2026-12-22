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
#include <utility>

#include "td/utils/Span.h"
#include "td/utils/buffer.h"
#include "vm/cells/Cell.h"

namespace vm {

class MerkleProof {
 public:
  using IsPrunnedFunction = std::function<bool(const Ref<Cell> &)>;

  // works with proofs wrapped in MerkleProof special cell
  // cells must have zero level
  static td::Result<Ref<Cell>> generate(Ref<Cell> cell, IsPrunnedFunction is_prunned);
  static td::Result<Ref<Cell>> generate(Ref<Cell> cell, CellUsageTree *usage_tree);

  // cell must have zero level and must be a MerkleProof
  static td::Result<Ref<Cell>> virtualize(Ref<Cell> cell);

  static td::Result<Ref<Cell>> combine(Ref<Cell> a, Ref<Cell> b);
  static td::Result<Ref<Cell>> combine_fast(Ref<Cell> a, Ref<Cell> b);

  // works with unwrapped proofs
  // works fine with cell of non-zero level, but this is not supported (yet?) in MerkleProof special cell
  // Subproofs must be non-null raw proofs built for Merkle depth 0.
  // They replace subtrees matching (proof->get_hash(0), 0).
  // Their usage must already be recorded: is_prunned is not called inside them.
  static td::Result<Ref<Cell>> generate_raw(Ref<Cell> cell, IsPrunnedFunction is_prunned,
                                            td::Span<Ref<Cell>> subproofs = {});
  static td::Result<Ref<Cell>> generate_raw(Ref<Cell> cell, CellUsageTree *usage_tree, bool is_left_mu = false);
  static Ref<Cell> virtualize_raw(Ref<Cell> cell, td::uint32 effective_level);
  static td::Result<Ref<Cell>> combine_raw(Ref<Cell> a, Ref<Cell> b);
  static td::Result<Ref<Cell>> combine_fast_raw(Ref<Cell> a, Ref<Cell> b);
};

class MerkleProofBuilder {
  std::shared_ptr<CellUsageTree> usage_tree;
  Ref<vm::Cell> orig_root, usage_root;

 public:
  MerkleProofBuilder() = default;
  explicit MerkleProofBuilder(Ref<Cell> root);
  Ref<Cell> init(Ref<Cell> root);
  bool clear();
  Ref<Cell> root() const {
    return usage_root;
  }
  Ref<Cell> original_root() const {
    return orig_root;
  }
  td::Result<Ref<Cell>> extract_proof() const;
  bool extract_proof_to(Ref<Cell> &proof_root) const;
  td::Result<td::BufferSlice> extract_proof_boc() const;

  void set_cell_load_callback(std::function<void(const LoadedCell &, bool &)> f) {
    usage_tree->set_cell_load_callback(std::move(f));
  }
  const CellUsageTree &get_usage_tree() const {
    return *usage_tree;
  }
  CellUsageTree &get_usage_tree() {
    return *usage_tree;
  }
};

}  // namespace vm
