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
#include "block.hpp"

namespace ton {

namespace validator {

using td::Ref;

BlockQ::BlockQ(const BlockQ& other)
    : data_(other.data_.clone())
    , boc_hashes_(other.boc_hashes_.clone())
    , id_(other.id_)
    , root_(other.root_)
    , boc_(other.boc_) {
}

BlockQ::BlockQ(BlockIdExt id, td::BufferSlice data, td::Ref<vm::Cell> root)
    : data_(std::move(data)), id_(id), root_(std::move(root)) {
}

BlockQ::BlockQ(BlockIdExt id, block::BlockDataWithHashes data, td::Ref<vm::Cell> root)
    : data_(std::move(data.data)), boc_hashes_(std::move(data.boc_hashes)), id_(id), root_(std::move(root)) {
}

BlockQ::~BlockQ() {
}

td::Status BlockQ::init() {
  if (data_.is_null()) {
    return td::Status::Error(-668, "cannot initialize a block from an empty BufferSlice");
  }
  if (!boc_hashes_) {
    TRY_RESULT_PREFIX(is_new_serialization_mode, block::is_new_block_serialization_mode(data_.as_slice()),
                      "check serialization mode: ");
    if (is_new_serialization_mode) {
      Ref<vm::Cell> root = root_;
      if (root.is_null()) {
        TRY_RESULT_ASSIGN(root, vm::std_boc_deserialize(data_));
      }
      TRY_RESULT_ASSIGN(boc_hashes_, block::serialize_block_boc_hashes(root));
    }
  }
  if (root_.is_null()) {
    vm::StaticBagOfCellsDbLazy::Options options;
    options.check_crc32c = true;
    TRY_RESULT_ASSIGN(boc_, vm::StaticBagOfCellsDbLazy::create(data_.clone(), boc_hashes_.clone(), options));
    TRY_RESULT(rc, boc_->get_root_count());
    if (rc != 1) {
      return td::Status::Error(-668, "shardchain block BoC is invalid");
    }
    TRY_RESULT_ASSIGN(root_, boc_->get_root_cell(0));
    if (root_.is_null()) {
      return td::Status::Error(-668, "cannot extract root cell out of a shardchain block BoC");
    }
  }
  if (RootHash{root_->get_hash().bits()} != id_.root_hash) {
    return td::Status::Error(-668, "root hash mismatch");
  }
  return td::Status::OK();
}

td::Result<td::Ref<BlockQ>> BlockQ::create(BlockIdExt id, td::BufferSlice data, td::Ref<vm::Cell> root) {
  td::Ref<BlockQ> res{true, id, std::move(data), std::move(root)};
  TRY_STATUS(res.unique_write().init());
  return std::move(res);
}

td::Result<td::Ref<BlockQ>> BlockQ::create(BlockIdExt id, block::BlockDataWithHashes data, td::Ref<vm::Cell> root) {
  td::Ref<BlockQ> res{true, id, std::move(data), std::move(root)};
  TRY_STATUS(res.unique_write().init());
  return std::move(res);
}

}  // namespace validator
}  // namespace ton
