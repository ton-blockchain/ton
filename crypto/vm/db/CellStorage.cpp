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
#include <block-auto.h>

#include "td/utils/Parser.h"
#include "td/utils/base64.h"
#include "td/utils/tl_helpers.h"
#include "td/utils/tl_parsers.h"
#include "vm/boc.h"
#include "vm/db/CellStorage.h"
#include "vm/db/DynamicBagOfCellsDb.h"

namespace vm {
namespace {

constexpr td::int32 boc_refcnt_tag = -1;
constexpr td::int32 large_refcnt_tag = -2;
constexpr td::int32 large_boc_refcnt_tag = -3;
constexpr td::uint64 max_small_refcnt = std::numeric_limits<td::int32>::max();

template <class StorerT>
void store_refcnt(td::uint64 refcnt, bool as_boc, StorerT &storer) {
  CHECK(refcnt > 0);
  if (refcnt > max_small_refcnt) {
    storer.store_int(as_boc ? large_boc_refcnt_tag : large_refcnt_tag);
    td::store(refcnt, storer);
    return;
  }
  if (as_boc) {
    storer.store_int(boc_refcnt_tag);
  }
  storer.store_int(static_cast<td::int32>(refcnt));
}

td::uint64 parse_refcnt(td::TlParser &parser, bool &as_boc) {
  auto tag = parser.fetch_int();
  as_boc = tag == boc_refcnt_tag || tag == large_boc_refcnt_tag;
  if (tag == large_refcnt_tag || tag == large_boc_refcnt_tag) {
    auto refcnt = parser.fetch_binary<td::uint64>();
    if (refcnt <= max_small_refcnt) {
      parser.set_error("Invalid large cell refcnt");
    }
    return refcnt;
  }
  auto refcnt = as_boc ? parser.fetch_int() : tag;
  if (refcnt <= 0) {
    parser.set_error("Invalid cell refcnt");
    return 0;
  }
  return static_cast<td::uint64>(refcnt);
}

td::int64 parse_refcnt_diff(td::Slice diff) {
  if (diff.size() == sizeof(td::int32)) {
    return td::as<td::int32>(diff.data());
  }
  CHECK(diff.size() == sizeof(td::int64));
  return td::as<td::int64>(diff.data());
}

void store_refcnt_diff(std::string &value, td::int64 diff) {
  if (diff >= std::numeric_limits<td::int32>::min() && diff <= std::numeric_limits<td::int32>::max()) {
    value.resize(sizeof(td::int32));
    td::as<td::int32>(value.data()) = static_cast<td::int32>(diff);
  } else {
    value.resize(sizeof(td::int64));
    td::as<td::int64>(value.data()) = diff;
  }
}

class RefcntCellStorer {
 public:
  RefcntCellStorer(td::uint64 refcnt, const td::Ref<DataCell> &cell, bool as_boc, int max_level = vm::Cell::max_level)
      : refcnt_(refcnt), cell_(cell), as_boc_(as_boc), max_level_(max_level) {
    CHECK(!as_boc_ || max_level_ == vm::Cell::max_level);
  }

  template <class StorerT>
  void store(StorerT &storer) const {
    TD_PERF_COUNTER(cell_store);
    using td::store;
    store_refcnt(refcnt_, as_boc_, storer);
    if (as_boc_) {
      td::BufferSlice data = vm::std_boc_serialize(cell_).move_as_ok();
      storer.store_slice(data);
      return;
    }
    CHECK(cell_.not_null())
    if (max_level_ == vm::Cell::max_level) {
      store(*cell_, storer);
    } else {
      auto level_mask = cell_->get_level_mask().apply(max_level_);
      storer.template store_binary<td::uint8>(
          static_cast<unsigned char>(cell_->get_refs_cnt() + 8 * cell_->is_special() + 32 * level_mask.get_mask()));
      auto d2 = static_cast<unsigned char>((cell_->get_bits() / 8) * 2);
      if ((cell_->get_bits() & 7) != 0) {
        d2 = static_cast<unsigned char>(d2 + 1);
      }
      storer.template store_binary<td::uint8>(d2);
      storer.store_slice(td::Slice(cell_->get_data(), (cell_->get_bits() + 7) / 8));
    }

    for (unsigned i = 0; i < cell_->size_refs(); i++) {
      auto cell = cell_->get_ref(i);
      auto level_mask =
          cell->get_level_mask().apply(max_level_ + (cell_->special_type() == CellTraits::SpecialType::MerkleProof ||
                                                     cell_->special_type() == CellTraits::SpecialType::MerkleUpdate));
      auto level = level_mask.get_level();
      td::uint8 x = static_cast<td::uint8>(level_mask.get_mask());
      storer.store_slice(td::Slice(&x, 1));
      for (unsigned level_i = 0; level_i <= level; level_i++) {
        if (!level_mask.is_significant(level_i)) {
          continue;
        }
        storer.store_slice(cell->get_hash(level_i).as_slice());
      }
      for (unsigned level_i = 0; level_i <= level; level_i++) {
        if (!level_mask.is_significant(level_i)) {
          continue;
        }
        td::uint8 depth_buf[Cell::depth_bytes];
        DataCell::store_depth(depth_buf, cell->get_depth(level_i));
        storer.store_slice(td::Slice(depth_buf, Cell::depth_bytes));
      }
    }
  }

 private:
  td::uint64 refcnt_;
  td::Ref<DataCell> cell_;
  bool as_boc_;
  int max_level_;
};

class RefcntCellParser {
 public:
  RefcntCellParser(bool need_data) : need_data_(need_data) {
  }
  td::uint64 refcnt;
  Ref<DataCell> cell;
  bool stored_boc_;

  void parse(td::TlParser &parser, ExtCellCreator &ext_cell_creator) {
    refcnt = parse_refcnt(parser, stored_boc_);
    if (!need_data_) {
      return;
    }
    auto status = [&]() -> td::Status {
      TRY_STATUS(parser.get_status());
      auto size = parser.get_left_len();
      td::Slice data = parser.fetch_string_raw<td::Slice>(size);
      if (stored_boc_) {
        TRY_RESULT(boc, vm::std_boc_deserialize(data, false, true));
        TRY_RESULT(loaded_cell, boc->load_cell());
        cell = std::move(loaded_cell.data_cell);
        return td::Status::OK();
      }
      CellSerializationInfo info;
      auto cell_data = data;
      TRY_STATUS(info.init(cell_data, 0 /*ref_byte_size*/));
      data = data.substr(info.end_offset);

      Ref<Cell> refs[Cell::max_refs];
      for (int i = 0; i < info.refs_cnt; i++) {
        if (data.size() < 1) {
          return td::Status::Error("Not enough data");
        }
        Cell::LevelMask level_mask(data[0]);
        auto n = level_mask.get_hashes_count();
        auto end_offset = 1 + n * (Cell::hash_bytes + Cell::depth_bytes);
        if (data.size() < end_offset) {
          return td::Status::Error("Not enough data");
        }

        TRY_RESULT(ext_cell, ext_cell_creator.ext_cell(level_mask, data.substr(1, n * Cell::hash_bytes),
                                                       data.substr(1 + n * Cell::hash_bytes, n * Cell::depth_bytes)));
        refs[i] = std::move(ext_cell);
        CHECK(refs[i]->get_level() == level_mask.get_level());
        data = data.substr(end_offset);
      }
      if (!data.empty()) {
        return td::Status::Error("Too much data");
      }
      TRY_RESULT(data_cell, info.create_data_cell(cell_data, td::Span<Ref<Cell>>(refs, info.refs_cnt), true));
      cell = std::move(data_cell);
      return td::Status::OK();
    }();
    if (status.is_error()) {
      parser.set_error(status.message().str());
      return;
    }
  }

 private:
  bool need_data_;
};
}  // namespace

CellLoader::CellLoader(std::shared_ptr<KeyValueReader> reader, std::function<void(const LoadResult &)> on_load_callback)
    : reader_(std::move(reader)), on_load_callback_(std::move(on_load_callback)) {
  CHECK(reader_);
}

td::Result<CellLoader::LoadResult> CellLoader::load(td::Slice hash, bool need_data, ExtCellCreator &ext_cell_creator) {
  //LOG(ERROR) << "Storage: load cell " << hash.size() << " " << td::base64_encode(hash);
  TD_PERF_COUNTER(cell_load);
  std::string serialized;
  TRY_RESULT(get_status, reader_->get(hash, serialized));
  if (get_status != KeyValue::GetStatus::Ok) {
    DCHECK(get_status == KeyValue::GetStatus::NotFound);
    return LoadResult{};
  }
  if (serialized.empty()) {
    return LoadResult{};
  }
  TRY_RESULT(res, load(hash, serialized, need_data, ext_cell_creator));
  if (on_load_callback_) {
    on_load_callback_(res);
  }
  return res;
}

td::Result<std::vector<CellLoader::LoadResult>> CellLoader::load_bulk(td::Span<td::Slice> hashes, bool need_data,
                                                                      ExtCellCreator &ext_cell_creator) {
  std::vector<std::string> values;
  TRY_RESULT(get_statuses, reader_->get_multi(hashes, &values));
  std::vector<LoadResult> res;
  res.reserve(hashes.size());
  for (size_t i = 0; i < hashes.size(); i++) {
    auto get_status = get_statuses[i];
    if (get_status != KeyValue::GetStatus::Ok) {
      DCHECK(get_status == KeyValue::GetStatus::NotFound);
      res.push_back(LoadResult{});
      continue;
    }
    TRY_RESULT(load_res, load(hashes[i], values[i], need_data, ext_cell_creator));
    if (on_load_callback_) {
      on_load_callback_(load_res);
    }
    res.push_back(std::move(load_res));
  }
  return res;
}

td::Result<CellLoader::LoadResult> CellLoader::load(td::Slice hash, td::Slice value, bool need_data,
                                                    ExtCellCreator &ext_cell_creator) {
  LoadResult res;
  res.status = LoadResult::Ok;

  RefcntCellParser refcnt_cell(need_data);
  td::TlParser parser(value);
  refcnt_cell.parse(parser, ext_cell_creator);
  TRY_STATUS(parser.get_status());

  res.refcnt_ = refcnt_cell.refcnt;
  res.cell_ = std::move(refcnt_cell.cell);
  res.stored_boc_ = refcnt_cell.stored_boc_;
  //CHECK(res.cell_->get_hash() == hash);

  return res;
}

td::Result<CellLoader::LoadResult> CellLoader::load_refcnt(td::Slice hash) {
  LoadResult res;
  std::string serialized;
  TRY_RESULT(get_status, reader_->get(hash, serialized));
  if (get_status != KeyValue::GetStatus::Ok) {
    DCHECK(get_status == KeyValue::GetStatus::NotFound);
    return res;
  }
  res.status = LoadResult::Ok;
  td::TlParser parser(serialized);
  res.refcnt_ = parse_refcnt(parser, res.stored_boc_);
  TRY_STATUS(parser.get_status());
  return res;
}

CellStorer::CellStorer(KeyValue &kv) : kv_(kv) {
}

td::Status CellStorer::erase(td::Slice hash) {
  return kv_.erase(hash);
}

std::string CellStorer::serialize_value(td::uint64 refcnt, const td::Ref<DataCell> &cell, bool as_boc, int max_level) {
  return td::serialize(RefcntCellStorer(refcnt, cell, as_boc, max_level));
}

td::Status CellStorer::set(td::uint64 refcnt, const td::Ref<DataCell> &cell, bool as_boc) {
  return kv_.set(cell->get_hash().as_slice(), serialize_value(refcnt, cell, as_boc));
}

td::Status CellStorer::merge(td::Slice hash, td::int64 refcnt_diff) {
  return kv_.merge(hash, serialize_refcnt_diffs(refcnt_diff));
}

void CellStorer::merge_value_and_refcnt_diff(std::string &left, td::Slice right) {
  if (right.empty()) {
    return;
  }
  if (right.size() == sizeof(td::int32) && left.size() > sizeof(td::int32)) {
    // Optimization for a simple case: refcnt and diff are int32
    auto field = left.data();
    td::int32 old_refcnt = td::as<td::int32>(field);
    if (old_refcnt == boc_refcnt_tag && left.size() > 2 * sizeof(td::int32)) {
      field += sizeof(td::int32);
      old_refcnt = td::as<td::int32>(field);
    }
    if (old_refcnt > 0) {
      auto refcnt = apply_refcnt_diff(static_cast<td::uint64>(old_refcnt), parse_refcnt_diff(right));
      if (refcnt <= max_small_refcnt) {
        CHECK(refcnt > 0);
        td::as<td::int32>(field) = static_cast<td::int32>(refcnt);
        return;
      }
    }
  }
  td::TlParser parser(left);
  bool as_boc;
  auto refcnt = parse_refcnt(parser, as_boc);
  parser.get_status().ensure();
  CHECK(parser.get_left_len() > 0);
  auto header_size = left.size() - parser.get_left_len();

  unsigned char header[sizeof(td::int32) + sizeof(td::uint64)];
  td::TlStorerUnsafe storer(header);
  store_refcnt(apply_refcnt_diff(refcnt, parse_refcnt_diff(right)), as_boc, storer);
  left.replace(0, header_size, reinterpret_cast<const char *>(header), storer.get_buf() - header);
}

bool CellStorer::merge_refcnt_diffs(std::string &left, td::Slice right) {
  if (right.empty()) {
    return true;
  }
  if (left.empty()) {
    left = right.str();
    return true;
  }
  auto a = parse_refcnt_diff(left);
  auto b = parse_refcnt_diff(right);
  if (!can_add_refcnt_diffs(a, b)) {
    return false;
  }
  store_refcnt_diff(left, a + b);
  return true;
}

std::string CellStorer::serialize_refcnt_diffs(td::int64 refcnt_diff) {
  TD_PERF_COUNTER(cell_store_refcnt_diff);
  std::string value;
  store_refcnt_diff(value, refcnt_diff);
  return value;
}

td::Status CellStorer::apply_diff(const Diff &diff) {
  switch (diff.type) {
    case Diff::Set:
      return kv_.set(diff.key.as_slice(), diff.value);
    case Diff::Erase:
      return kv_.erase(diff.key.as_slice());
    case Diff::Merge:
      return kv_.merge(diff.key.as_slice(), diff.value);
    default:
      UNREACHABLE();
  }
}
td::Status CellStorer::apply_meta_diff(const MetaDiff &diff) {
  switch (diff.type) {
    case MetaDiff::Set:
      CHECK(diff.key.size() != CellTraits::hash_bytes);
      CHECK(!diff.value.empty());
      return kv_.set(diff.key, diff.value);
    case MetaDiff::Erase:
      CHECK(diff.key.size() != CellTraits::hash_bytes);
      CHECK(diff.value.empty());
      return kv_.erase(diff.key);
    default:
      UNREACHABLE();
  }
}
}  // namespace vm
