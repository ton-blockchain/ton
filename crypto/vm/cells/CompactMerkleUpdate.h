/*
* Copyright (c) 2025-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */
#pragma once
#include <utility>

#include "td/utils/CancellationToken.h"
#include "td/utils/Span.h"
#include "td/utils/Status.h"
#include "vm/cells/Cell.h"
#include "vm/cells/CellBuilder.h"
#include "vm/cells/CellSlice.h"
#include "vm/db/DynamicBagOfCellsDb.h"

namespace vm {

class CompactMerkleUpdate {
 public:
  struct Unpacked {
    td::Bits256 old_hash, new_hash;
    td::uint16 old_depth, new_depth;
    Ref<Cell> old_compact, new_root;
  };

  // Check header format and right subtree hash+depth
  static td::Result<Unpacked> unpack_validate_header(Ref<Cell> update);

  // apply() validates the whole structure
  static td::Result<Ref<Cell>> apply(Ref<Cell> from, Ref<Cell> update, StoreCellHint *hint = nullptr,
                                     td::CancellationToken cancellation_token = {});

  // from + update == to
  static td::Result<Ref<DataCell>> generate(Ref<Cell> from, Ref<Cell> to, CellUsageTree *usage_tree);
  // All usage trees track paths from the same old root
  static td::Result<Ref<DataCell>> generate(Ref<Cell> from, Ref<Cell> to, td::Span<CellUsageTree *> usage_trees);
};

class AnyMerkleUpdate {
 public:
  struct Unpacked {
    bool is_compact;
    td::Bits256 old_hash, new_hash;
    td::uint16 old_depth, new_depth;
    Ref<Cell> new_root;
  };

  static td::Result<td::Bits256> get_new_state_hash(Ref<Cell> update);
  static td::Result<Ref<Cell>> apply(Ref<Cell> from, Ref<Cell> update, StoreCellHint *hint = nullptr);
  static td::Result<Ref<Cell>> get_new_root_raw(Ref<Cell> update);
  static td::Status check_root(Ref<Cell> root, Ref<Cell> update, bool is_new);
  static td::Result<Unpacked> unpack_validate_header(Ref<Cell> update);

  static td::Status may_apply(Ref<Cell> root, Ref<Cell> update) {
    return check_root(std::move(root), std::move(update), false);
  }
  static td::Status check_new_root(Ref<Cell> root, Ref<Cell> update) {
    return check_root(std::move(root), std::move(update), true);
  }
};

}  // namespace vm
