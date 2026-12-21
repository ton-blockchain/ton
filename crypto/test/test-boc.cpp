/*
 * Copyright (c) 2025-2026, TON CORE TECHNOLOGIES CO. L.L.C
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */
#include <utility>
#include <vector>

#include "block/block-auto.h"
#include "block/block.h"
#include "td/utils/tests.h"
#include "vm/boc.h"
#include "vm/cells/CellBuilder.h"
#include "vm/cells/CellSlice.h"
#include "vm/db/StaticBagOfCellsDb.h"

namespace {

using td::Ref;
using vm::BagOfCells;
using vm::Cell;
using vm::CellBuilder;
using vm::StaticBagOfCellsDbLazy;

Ref<Cell> make_chain(int depth, Ref<Cell> leaf = CellBuilder().finalize()) {
  for (int i = 0; i < depth; ++i) {
    leaf = CellBuilder().store_ref(std::move(leaf)).finalize();
  }
  return leaf;
}

Ref<Cell> make_block(unsigned flags, Ref<Cell> extra) {
  block::gen::BlockInfo::Record info{};
  info.flags = flags;
  info.seq_no = 1;
  CHECK(tlb::csr_pack(info.shard, block::gen::ShardIdent::Record{0, -1, 0}));
  if (flags & 1) {
    CHECK(tlb::csr_pack(info.gen_software, block::gen::GlobalVersion::Record{19, 0}));
  }
  CHECK(tlb::pack_cell(info.prev_ref, block::gen::ExtBlkRef::Record{}));

  // Only Block and BlockInfo are parsed by the serialization helpers.
  Ref<Cell> info_cell, root;
  CHECK(tlb::pack_cell(info_cell, info));
  auto empty = CellBuilder().finalize();
  CHECK(tlb::pack_cell(root, block::gen::Block::Record{0, info_cell, empty, empty, std::move(extra)}));
  return root;
}

TEST(Boc, BlockSerialization) {
  // Exercise one- and two-byte cell indices, from a tiny block to the maximum depth.
  for (int depth : {0, Cell::max_depth - 1}) {
    for (unsigned flags = 0; flags < 4; ++flags) {
      auto root = make_block(flags, make_chain(depth));
      bool mode23 = (flags & 2) != 0;
      auto boc23 = vm::std_boc_serialize(root, 23).move_as_ok();
      auto boc31 = vm::std_boc_serialize(root, 31).move_as_ok();
      if (depth != 0) {
        ASSERT_TRUE(boc23.size() < boc31.size());
      }
      td::Slice expected = mode23 ? boc23.as_slice() : boc31.as_slice();
      ASSERT_EQ(mode23, block::is_new_block_serialization_mode(root).move_as_ok());
      ASSERT_EQ(mode23, block::is_new_block_serialization_mode(expected).move_as_ok());
      ASSERT_EQ(expected, block::serialize_block(root).move_as_ok().as_slice());

      auto serialized = block::serialize_block_with_hashes(root).move_as_ok();
      ASSERT_EQ(expected, serialized.data.as_slice());
      ASSERT_EQ(mode23, static_cast<bool>(serialized.boc_hashes));
      auto copy = serialized.clone();
      ASSERT_EQ(mode23, static_cast<bool>(copy.boc_hashes));
      if (mode23) {
        auto decoded = vm::std_boc_deserialize(expected).move_as_ok();
        auto hashes = block::serialize_block_boc_hashes(decoded).move_as_ok();
        ASSERT_EQ(hashes.as_slice(), copy.boc_hashes.value().as_slice());
      }

      StaticBagOfCellsDbLazy::Options options;
      options.check_crc32c = true;
      auto db = StaticBagOfCellsDbLazy::create(std::move(copy.data), std::move(copy.boc_hashes), options).move_as_ok();
      auto loaded = db->get_root_cell(0).move_as_ok();
      ASSERT_EQ(root->get_hash(), loaded->get_hash());
      ASSERT_EQ(expected, block::serialize_block(loaded).move_as_ok().as_slice());
    }
  }
}

TEST(Boc, InvalidBlockSerialization) {
  auto empty = CellBuilder().finalize();
  ASSERT_TRUE(block::is_new_block_serialization_mode(empty).is_error());
  ASSERT_TRUE(block::serialize_block(empty).is_error());
  ASSERT_TRUE(block::serialize_block_with_hashes(empty).is_error());
  auto empty_boc = vm::std_boc_serialize(empty, 23).move_as_ok();
  ASSERT_TRUE(block::is_new_block_serialization_mode(empty_boc.as_slice()).is_error());

  Ref<Cell> bad_info;
  CHECK(tlb::pack_cell(bad_info, block::gen::Block::Record{0, empty, empty, empty, empty}));
  auto bad_info_boc = vm::std_boc_serialize(bad_info, 23).move_as_ok();
  ASSERT_TRUE(block::is_new_block_serialization_mode(bad_info).is_error());
  ASSERT_TRUE(block::is_new_block_serialization_mode(bad_info_boc.as_slice()).is_error());

  auto root = make_block(2, empty);
  auto data = block::serialize_block(root).move_as_ok();
  data.truncate(data.size() - 1);
  ASSERT_TRUE(block::is_new_block_serialization_mode(data.as_slice()).is_error());
  auto unindexed = vm::std_boc_serialize(root, 0).move_as_ok();
  ASSERT_TRUE(block::is_new_block_serialization_mode(unindexed.as_slice()).is_error());
}

td::BufferSlice serialize_hashes(Ref<Cell> root) {
  BagOfCells boc;
  boc.add_root(std::move(root));
  boc.import_cells().ensure();
  return boc.serialize_boc_hashes().move_as_ok();
}

TEST(Boc, SerializedHashesLayout) {
  // Only cell 1 (the direct child of the root) has an internal hash.
  auto child = make_chain(BagOfCells::max_cell_whs - 1);
  auto hashes = serialize_hashes(CellBuilder().store_ref(child).finalize());
  constexpr unsigned cells = BagOfCells::max_cell_whs + 1;
  constexpr unsigned payload = 9 + (cells + 1);  // off_bytes == 1
  ASSERT_EQ(payload + Cell::hash_bytes + Cell::depth_bytes, hashes.size());

  BagOfCells::Info info;
  auto p = hashes.as_slice().ubegin();
  ASSERT_EQ(0x6e86fa5cu, info.read_int(p, 4));
  ASSERT_EQ(cells, info.read_int(p + 4, 4));
  ASSERT_EQ(1ull, info.read_int(p + 8, 1));  // off_bytes
  for (unsigned i = 0; i <= cells; ++i) {
    ASSERT_EQ(i <= 1 ? 0u : 1u, info.read_int(p + 9 + i, 1));
  }
  ASSERT_EQ(child->get_hash().as_slice(), hashes.as_slice().substr(payload, Cell::hash_bytes));
  ASSERT_EQ(child->get_depth(), info.read_int(p + payload + Cell::hash_bytes, Cell::depth_bytes));
}

TEST(Boc, LazyHashes) {
  // A pruned branch at level 2 gives the child a non-contiguous level mask.
  auto child = make_chain(BagOfCells::max_cell_whs - 1, CellBuilder::create_pruned_branch(make_chain(2), 2));
  auto root = CellBuilder().store_ref(child).finalize();
  auto data = vm::std_boc_serialize(root, 23).move_as_ok();
  auto plain = StaticBagOfCellsDbLazy::create(data.clone()).move_as_ok()->get_root_cell(0).move_as_ok();
  ASSERT_TRUE(vm::load_cell_slice(plain).prefetch_ref()->is_loaded());

  auto db = StaticBagOfCellsDbLazy::create(std::move(data), serialize_hashes(root)).move_as_ok();
  auto loaded = db->get_root_cell(0).move_as_ok();
  auto lazy = vm::load_cell_slice(loaded).prefetch_ref();
  ASSERT_EQ(child->get_level_mask(), lazy->get_level_mask());
  for (unsigned level = 0; level <= child->get_level(); ++level) {
    ASSERT_EQ(child->get_hash(level), lazy->get_hash(level));
    ASSERT_EQ(child->get_depth(level), lazy->get_depth(level));
  }
  ASSERT_TRUE(!lazy->is_loaded());
  lazy->load_cell().ensure();
  ASSERT_TRUE(lazy->is_loaded());
  ASSERT_EQ(root->get_hash(), loaded->get_hash());
}

TEST(Boc, SharedSubtreeHashes) {
  auto shared = make_chain(150);
  std::vector<Ref<Cell>> roots{CellBuilder().store_ref(shared).store_ref(shared).finalize(),
                               CellBuilder().store_long(1, 1).store_ref(shared).finalize()};
  BagOfCells boc;
  boc.set_roots(roots);
  boc.import_cells().ensure();
  auto hashes = boc.serialize_boc_hashes().move_as_ok();
  auto data = boc.serialize_to_slice(23).move_as_ok();
  auto db = StaticBagOfCellsDbLazy::create(data.clone(), std::move(hashes)).move_as_ok();
  ASSERT_EQ(roots.size(), db->get_root_count().move_as_ok());
  std::vector<Ref<Cell>> loaded;
  for (size_t i = 0; i < roots.size(); ++i) {
    loaded.push_back(db->get_root_cell(i).move_as_ok());
    ASSERT_EQ(roots[i]->get_hash(), loaded.back()->get_hash());
  }
  ASSERT_EQ(data.as_slice(), vm::std_boc_serialize_multi(loaded, 23).move_as_ok().as_slice());
}

TEST(Boc, InvalidHashes) {
  auto root = make_chain(BagOfCells::max_cell_whs);
  auto data = vm::std_boc_serialize(root, 23).move_as_ok();
  auto hashes = serialize_hashes(root);
  auto open = [&](td::BufferSlice boc_hashes) {
    return StaticBagOfCellsDbLazy::create(data.clone(), std::move(boc_hashes)).move_as_ok();
  };

  auto bad_tag = hashes.copy();
  bad_tag.as_slice()[0] ^= 1;
  ASSERT_TRUE(open(std::move(bad_tag))->get_root_count().is_error());
  auto wrong_count = serialize_hashes(make_chain(BagOfCells::max_cell_whs + 1));
  ASSERT_TRUE(open(std::move(wrong_count))->get_root_count().is_error());
  for (size_t size : {7, 8}) {
    auto truncated = hashes.clone();
    truncated.truncate(size);
    ASSERT_TRUE(open(std::move(truncated))->get_root_count().is_error());
  }

  // The header and offset table are intact. The last depth is missing a byte.
  hashes.truncate(hashes.size() - 1);
  auto db = open(std::move(hashes));
  ASSERT_EQ(1u, db->get_root_count().move_as_ok());
  ASSERT_TRUE(db->get_root_cell(0).is_error());

  // Same cell count, but two hashes instead of one for the direct child.
  auto pruned = CellBuilder::create_pruned_branch(make_chain(2), 2);
  db = open(serialize_hashes(make_chain(BagOfCells::max_cell_whs, pruned)));
  ASSERT_EQ(1u, db->get_root_count().move_as_ok());
  ASSERT_TRUE(db->get_root_cell(0).is_error());

  // A different leaf preserves the entire offset table. Loading the child must detect the mismatch.
  auto other = make_chain(BagOfCells::max_cell_whs, CellBuilder().store_long(1, 1).finalize());
  db = open(serialize_hashes(other));
  auto loaded = db->get_root_cell(0).move_as_ok();
  ASSERT_TRUE(loaded->get_hash() != root->get_hash());
  auto child = vm::load_cell_slice(loaded).prefetch_ref();
  ASSERT_TRUE(!child->is_loaded());
  ASSERT_TRUE(child->load_cell().is_error());
}

}  // namespace
