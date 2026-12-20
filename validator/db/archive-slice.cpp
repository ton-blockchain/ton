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

    Copyright 2019-2020 Telegram Systems LLP
*/
#include <csignal>

#include "common/delay.h"
#include "td/actor/MultiPromise.h"
#include "td/db/RocksDb.h"
#include "td/utils/PathView.h"
#include "td/utils/Random.h"
#include "td/utils/port/path.h"
#include "validator/fabric.h"

#include "archive-slice.hpp"
#include "db-utils.h"
#include "files-async.hpp"

namespace ton {

namespace validator {

class PackageStatistics {
 public:
  void record_open(uint64_t count = 1) {
    open_count.fetch_add(count, std::memory_order_relaxed);
  }

  void record_close(uint64_t count = 1) {
    close_count.fetch_add(count, std::memory_order_relaxed);
  }

  void record_read(double time, uint64_t bytes) {
    read_bytes.fetch_add(bytes, std::memory_order_relaxed);
    std::lock_guard guard(read_mutex);
    read_time.insert(time);
  }

  void record_write(double time, uint64_t bytes) {
    write_bytes.fetch_add(bytes, std::memory_order_relaxed);
    std::lock_guard guard(write_mutex);
    write_time.insert(time);
  }

  std::string to_string_and_reset() {
    std::stringstream ss;
    ss.setf(std::ios::fixed);
    ss.precision(6);

    ss << "ton.pack.open COUNT : " << open_count.exchange(0, std::memory_order_relaxed) << "\n";
    ss << "ton.pack.close COUNT : " << close_count.exchange(0, std::memory_order_relaxed) << "\n";

    ss << "ton.pack.read.bytes COUNT : " << read_bytes.exchange(0, std::memory_order_relaxed) << "\n";
    ss << "ton.pack.write.bytes COUNT : " << write_bytes.exchange(0, std::memory_order_relaxed) << "\n";

    PercentileStats temp_read_time;
    {
      std::lock_guard guard(read_mutex);
      temp_read_time = std::move(read_time);
      read_time.clear();
    }
    ss << "ton.pack.read.micros " << temp_read_time.to_string() << "\n";

    PercentileStats temp_write_time;
    {
      std::lock_guard guard(write_mutex);
      temp_write_time = std::move(write_time);
      write_time.clear();
    }
    ss << "ton.pack.write.micros " << temp_write_time.to_string() << "\n";

    return ss.str();
  }

 private:
  std::atomic_uint64_t open_count{0};
  std::atomic_uint64_t close_count{0};
  PercentileStats read_time;
  std::atomic_uint64_t read_bytes{0};
  PercentileStats write_time;
  std::atomic_uint64_t write_bytes{0};

  mutable std::mutex read_mutex;
  mutable std::mutex write_mutex;
};

void DbStatistics::init() {
  rocksdb_statistics = td::RocksDb::create_statistics();
  pack_statistics = std::make_shared<PackageStatistics>();
}

std::string DbStatistics::to_string_and_reset() {
  std::stringstream ss;
  ss << td::RocksDb::statistics_to_string(rocksdb_statistics) << pack_statistics->to_string_and_reset();
  td::RocksDb::reset_statistics(rocksdb_statistics);
  return ss.str();
}

void PackageWriter::tear_down() {
  sync_now();
}

void PackageWriter::append(std::string filename, td::BufferSlice data,
                           td::Promise<std::pair<td::uint64, td::uint64>> promise) {
  td::uint64 offset, size;
  auto data_size = data.size();
  td::Timestamp start, end;
  {
    auto p = package_.lock();
    if (!p) {
      promise.set_error(td::Status::Error("Package is closed"));
      return;
    }
    start = td::Timestamp::now();
    offset = p->append(std::move(filename), std::move(data), false);
    end = td::Timestamp::now();
    size = p->size();
  }
  if (statistics_) {
    statistics_->record_write((end.at() - start.at()) * 1e6, data_size);
  }
  sync([=, promise = std::move(promise)](td::Result<td::Unit>) mutable {
    promise.set_value(std::pair<td::uint64, td::uint64>{offset, size});
  });
}

void PackageWriter::sync(td::Promise<td::Unit> promise) {
  if (!async_mode_) {
    sync_now();
    promise.set_value(td::Unit{});
    return;
  }
  sync_waiters_.push_back(std::move(promise));
  if (!sync_pending_) {
    sync_pending_ = true;
    td::actor::send_closure_later(actor_id(this), &PackageWriter::sync_now);
  }
}

void PackageWriter::sync_now() {
  auto p = package_.lock();
  if (p) {
    p->sync();
  }
  sync_pending_ = false;
  auto waiters = std::move(sync_waiters_);
  sync_waiters_.clear();
  if (!waiters.empty()) {
    LOG(DEBUG) << "Writer huge transaction size = " << waiters.size();
  }
  for (auto &promise : waiters) {
    promise.set_value(td::Unit{});
  }
}

void PackageWriter::append_multi(std::vector<std::pair<std::string, td::BufferSlice>> files,
                                 td::Promise<std::pair<std::vector<td::uint64>, td::uint64>> promise) {
  std::vector<td::uint64> offsets;
  td::uint64 size;
  offsets.reserve(files.size());
  td::uint64 total_size = 0;
  td::Timestamp start, end;
  {
    auto p = package_.lock();
    if (!p) {
      promise.set_error(td::Status::Error("Package is closed"));
      return;
    }
    start = td::Timestamp::now();
    for (auto &[filename, data] : files) {
      total_size += data.size();
      td::uint64 offset = p->append(std::move(filename), std::move(data), false);
      offsets.push_back(offset);
    }
    size = p->size();
    end = td::Timestamp::now();
  }
  if (statistics_) {
    statistics_->record_write((end.at() - start.at()) * 1e6, total_size);
  }
  sync([=, promise = std::move(promise), offsets = std::move(offsets)](td::Result<td::Unit>) mutable {
    promise.set_value(std::make_pair(std::move(offsets), size));
  });
}

class PackageReader : public td::actor::Actor {
 public:
  PackageReader(std::shared_ptr<Package> package, td::uint64 offset,
                td::Promise<std::pair<std::string, td::BufferSlice>> promise,
                std::shared_ptr<PackageStatistics> statistics)
      : package_(std::move(package))
      , offset_(offset)
      , promise_(std::move(promise))
      , statistics_(std::move(statistics)) {
  }
  void start_up() override {
    auto start = td::Timestamp::now();
    auto result = package_->read(offset_);
    if (statistics_ && result.is_ok()) {
      statistics_->record_read((td::Timestamp::now().at() - start.at()) * 1e6, result.ok_ref().second.size());
    }
    package_ = {};
    promise_.set_result(std::move(result));
    stop();
  }

 private:
  std::shared_ptr<Package> package_;
  td::uint64 offset_;
  td::Promise<std::pair<std::string, td::BufferSlice>> promise_;
  std::shared_ptr<PackageStatistics> statistics_;
};

static std::string get_package_file_name(PackageId p_id, std::optional<ShardIdFull> shard_or_extra,
                                         bool legacy = false) {
  td::StringBuilder sb;
  sb << p_id.name();
  if (shard_or_extra) {
    ShardIdFull &shard_prefix = shard_or_extra.value();
    if (!shard_prefix.is_masterchain()) {
      sb << ".";
      sb << shard_prefix.workchain << (legacy ? ":" : "_") << shard_to_str(shard_prefix.shard);
    }
  } else {
    sb << ".extra";
  }
  sb << ".pack";
  return sb.as_cslice().str();
}

static std::string package_info_to_str(BlockSeqno seqno, std::optional<ShardIdFull> shard_or_extra) {
  if (shard_or_extra) {
    ShardIdFull &shard_prefix = shard_or_extra.value();
    return PSTRING() << seqno << "." << shard_prefix.workchain << ":" << shard_to_str(shard_prefix.shard);
  }
  return PSTRING() << seqno << ".extra";
}

static td::Result<std::pair<BlockSeqno, std::optional<ShardIdFull>>> parse_package_info(std::string s) {
  auto pos = s.find('.');
  TRY_BOOL_MSG(pos != std::string::npos, "invalid package info");
  TRY_RESULT(seqno, td::to_integer_safe<BlockSeqno>(s.substr(0, pos)));
  std::optional<ShardIdFull> shard_or_extra;
  s = s.substr(pos + 1);
  if (s != "extra") {
    WorkchainId wc;
    unsigned long long shard;
    TRY_BOOL_MSG(sscanf(s.c_str(), "%d:%016llx", &wc, &shard) == 2, "failed to parse shard id");
    shard_or_extra = ShardIdFull(wc, shard);
  }
  return std::make_pair(seqno, shard_or_extra);
}

void ArchiveSlice::tear_down() {
  commit_transaction_now();
}

void ArchiveSlice::add_handle(BlockHandle handle, td::Promise<td::Unit> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  if (handle->id().seqno() == 0) {
    update_handle(std::move(handle), std::move(promise));
    return;
  }
  before_query();
  CHECK(!key_blocks_only_);
  CHECK(!temp_);
  CHECK(handle->inited_unix_time());
  CHECK(handle->inited_logical_time());

  auto key = get_db_key_lt_desc(handle->id().shard_full());

  std::string value;
  auto R = kv_->get(key.as_slice(), value);
  R.ensure();
  tl_object_ptr<ton_api::db_lt_desc_value> v;
  bool add_shard = false;
  if (R.move_as_ok() == td::KeyValue::GetStatus::Ok) {
    auto F = fetch_tl_object<ton_api::db_lt_desc_value>(td::BufferSlice{value}, true);
    F.ensure();
    v = F.move_as_ok();
  } else {
    v = create_tl_object<ton_api::db_lt_desc_value>(1, 1, 0, 0, 0);
    add_shard = true;
  }
  if (handle->id().seqno() <= static_cast<td::uint32>(v->last_seqno_) ||
      handle->logical_time() <= static_cast<LogicalTime>(v->last_lt_)) {
    update_handle(std::move(handle), std::move(promise));
    return;
  }
  auto db_value = create_serialize_tl_object<ton_api::db_lt_el_value>(create_tl_block_id(handle->id()),
                                                                      handle->logical_time(), handle->unix_time());
  auto db_key = get_db_key_lt_el(handle->id().shard_full(), v->last_idx_++);
  auto status_key = create_serialize_tl_object<ton_api::db_lt_status_key>();
  v->last_seqno_ = handle->id().seqno();
  v->last_lt_ = handle->logical_time();
  v->last_ts_ = handle->unix_time();

  td::uint32 idx = 0;
  if (add_shard) {
    auto G = kv_->get(status_key.as_slice(), value);
    G.ensure();
    if (G.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
      idx = 0;
    } else {
      auto F = fetch_tl_object<ton_api::db_lt_status_value>(value, true);
      F.ensure();
      auto f = F.move_as_ok();
      idx = f->total_shards_;
    }
  }

  auto version = handle->version();

  begin_transaction();
  kv_->set(key, serialize_tl_object(v, true)).ensure();
  kv_->set(db_key, db_value.as_slice()).ensure();
  if (add_shard) {
    auto shard_key = create_serialize_tl_object<ton_api::db_lt_shard_key>(idx);
    auto shard_value =
        create_serialize_tl_object<ton_api::db_lt_shard_value>(handle->id().id.workchain, handle->id().id.shard);
    kv_->set(status_key.as_slice(), create_serialize_tl_object<ton_api::db_lt_status_value>(idx + 1)).ensure();
    kv_->set(shard_key.as_slice(), shard_value.as_slice()).ensure();
  }
  kv_->set(get_db_key_block_info(handle->id()), handle->serialize().as_slice()).ensure();
  commit_transaction([=, this, promise = std::move(promise)](td::Result<td::Unit> R) mutable {
    R.ensure();
    handle->flushed_upto(version);
    handle->set_handle_moved_to_archive();

    if (handle->need_flush()) {
      update_handle(std::move(handle), std::move(promise));
    } else {
      promise.set_value(td::Unit());
    }
  });
}

void ArchiveSlice::update_handle(BlockHandle handle, td::Promise<td::Unit> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  if (!handle->need_flush() && (temp_ || handle->handle_moved_to_archive())) {
    promise.set_value(td::Unit());
    return;
  }
  before_query();
  CHECK(!key_blocks_only_);

  begin_transaction();
  auto version = handle->version();
  kv_->set(get_db_key_block_info(handle->id()), handle->serialize().as_slice()).ensure();
  commit_transaction([=, this, promise = std::move(promise)](td::Result<td::Unit> R) mutable {
    R.ensure();
    handle->flushed_upto(version);
    update_temp_max_seqno(handle->id().id);
    if (!temp_) {
      handle->set_handle_moved_to_archive();
    }
    promise.set_value(td::Unit());
  });
}

static void extract_block_files(BlockIdExt id, BlockFiles files, td::KeyValue &kv,
                                std::vector<std::pair<FileReference, td::BufferSlice>> &files_to_add,
                                std::vector<std::pair<FileReference, td::BufferSlice>> &files_to_add_extra) {
  bool boc_hashes_in_extra =
      files.boc_hashes && files.data && files.boc_hashes.value().size() * 3 > files.data.value().size();
  if (files.data) {
    files_to_add.emplace_back(fileref::Block{id}, std::move(files.data.value()));
  }
  if (files.boc_hashes) {
    (boc_hashes_in_extra ? files_to_add_extra : files_to_add)
        .emplace_back(fileref::BlockHashes{id}, std::move(files.boc_hashes.value()));
  }
  if (files.proof) {
    files_to_add.emplace_back(fileref::Proof{id}, std::move(files.proof.value()));
  }
  if (files.proof_link) {
    files_to_add.emplace_back(fileref::ProofLink{id}, std::move(files.proof_link.value()));
  }
  erase_if(files_to_add, [&](std::pair<FileReference, td::BufferSlice> &f) -> bool {
    std::string value;
    return kv.get(f.first.hash().to_hex(), value).ensure().move_as_ok() == td::KeyValue::GetStatus::Ok;
  });
  erase_if(files_to_add_extra, [&](std::pair<FileReference, td::BufferSlice> &f) -> bool {
    std::string value;
    return kv.get(f.first.hash().to_hex(), value).ensure().move_as_ok() == td::KeyValue::GetStatus::Ok;
  });
}

td::actor::StartedTask<> ArchiveSlice::add_files_to_package(
    td::uint32 idx, std::vector<std::pair<FileReference, td::BufferSlice>> files) {
  std::vector<std::pair<std::string, td::BufferSlice>> entries;
  std::vector<td::Bits256> file_keys;
  entries.reserve(files.size());
  file_keys.reserve(files.size());
  for (auto &[ref, data] : files) {
    entries.emplace_back(ref.filename(), std::move(data));
    file_keys.push_back(ref.hash());
  }
  auto [task, promise] = td::actor::StartedTask<>::make_bridge();
  // Like add_file, enqueue the index update directly from the writer so it follows append order.
  td::actor::send_closure(
      packages_.at(idx)->writer, &PackageWriter::append_multi, std::move(entries),
      [SelfId = actor_id(this), promise = std::move(promise), idx,
       file_keys = std::move(file_keys)](td::Result<std::pair<std::vector<td::uint64>, td::uint64>> R) mutable {
        TRY_RESULT_PROMISE(promise, result, std::move(R));
        td::actor::send_closure(SelfId, &ArchiveSlice::add_files_to_package_cont, idx, std::move(file_keys),
                                std::move(result), std::move(promise));
      });
  return std::move(task);
}

void ArchiveSlice::add_files_to_package_cont(td::uint32 idx, std::vector<td::Bits256> file_keys,
                                             std::pair<std::vector<td::uint64>, td::uint64> result,
                                             td::Promise<> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  auto &[offsets, pack_size] = result;
  CHECK(offsets.size() == file_keys.size());
  begin_transaction();
  if (sliced_mode_) {
    kv_->set(PSTRING() << "status." << idx, td::to_string(pack_size)).ensure();
  } else {
    CHECK(!idx);
    kv_->set("status", td::to_string(pack_size)).ensure();
  }
  bool is_extra = packages_.at(idx)->is_extra();
  for (size_t i = 0; i < offsets.size(); ++i) {
    kv_->set(file_keys[i].to_hex(), (is_extra ? "extra." : "") + td::to_string(offsets[i])).ensure();
  }
  promise.set_value(td::Unit{});
}

td::actor::Task<> ArchiveSlice::add_block(BlockHandle handle, BlockFiles files) {
  if (destroyed_) {
    co_return td::Status::Error(ErrorCode::notready, "package already gc'd");
  }
  CHECK(!key_blocks_only_);
  CHECK(!temp_);
  before_query();
  begin_async_query_impl();
  SCOPE_EXIT {
    end_async_query();
  };
  std::vector<std::pair<FileReference, td::BufferSlice>> files_to_add, files_to_add_extra;
  extract_block_files(handle->id(), std::move(files), *kv_, files_to_add, files_to_add_extra);
  std::vector<td::actor::StartedTask<>> tasks;
  auto pack = CO_TRY(choose_package(handle, true));
  if (!files_to_add_extra.empty()) {
    auto pack_extra = CO_TRY(choose_extra_package(handle, true));
    tasks.push_back(add_files_to_package(pack_extra->idx, std::move(files_to_add_extra)));
  }
  if (!files_to_add.empty()) {
    tasks.push_back(add_files_to_package(pack->idx, std::move(files_to_add)));
  }
  auto results = co_await td::actor::all_wrap(std::move(tasks));
  for (auto &result : results) {
    CO_TRY(std::move(result));
  }
  if (destroyed_) {
    co_return td::Status::Error(ErrorCode::notready, "package already gc'd");
  }

  begin_transaction();
  handle->set_handle_moved_to_archive();
  handle->set_moved_to_archive();
  if (!handle->id().is_masterchain()) {
    handle->set_applied();
  }
  auto [task, promise] = td::actor::StartedTask<>::make_bridge();
  add_handle(handle, std::move(promise));
  co_await std::move(task);
  co_await commit_transaction_coro();
  co_return {};
}

void ArchiveSlice::add_file(BlockHandle handle, FileReference ref_id, td::BufferSlice data,
                            td::Promise<td::Unit> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  before_query();
  TRY_RESULT_PROMISE(promise, p, choose_package(handle, true));
  std::string value;
  auto R = kv_->get(ref_id.hash().to_hex(), value);
  R.ensure();
  if (R.move_as_ok() == td::KeyValue::GetStatus::Ok) {
    promise.set_value(td::Unit());
    return;
  }
  promise = begin_async_query(std::move(promise));
  auto P = td::PromiseCreator::lambda([SelfId = actor_id(this), idx = p->idx, ref_id, promise = std::move(promise)](
                                          td::Result<std::pair<td::uint64, td::uint64>> R) mutable {
    if (R.is_error()) {
      promise.set_error(R.move_as_error());
      return;
    }
    auto v = R.move_as_ok();
    td::actor::send_closure(SelfId, &ArchiveSlice::add_file_cont, idx, std::move(ref_id), v.first, v.second,
                            std::move(promise));
  });

  td::actor::send_closure(p->writer, &PackageWriter::append, ref_id.filename(), std::move(data), std::move(P));
}

void ArchiveSlice::add_file_cont(size_t idx, FileReference ref_id, td::uint64 offset, td::uint64 size,
                                 td::Promise<td::Unit> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  begin_transaction();
  if (sliced_mode_) {
    kv_->set(PSTRING() << "status." << idx, td::to_string(size)).ensure();
    kv_->set(ref_id.hash().to_hex(), td::to_string(offset)).ensure();
  } else {
    CHECK(!idx);
    kv_->set("status", td::to_string(size)).ensure();
    kv_->set(ref_id.hash().to_hex(), td::to_string(offset)).ensure();
  }
  update_temp_max_seqno(ref_id);
  commit_transaction(std::move(promise));
}

void ArchiveSlice::get_handle(BlockIdExt block_id, td::Promise<BlockHandle> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  before_query();
  CHECK(!key_blocks_only_);
  std::string value;
  auto R = kv_->get(get_db_key_block_info(block_id), value);
  R.ensure();
  if (R.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "handle not in archive slice"));
    return;
  }
  auto E = create_block_handle(td::BufferSlice{value});
  E.ensure();
  auto handle = E.move_as_ok();
  if (!temp_) {
    handle->set_handle_moved_to_archive();
  }
  if (handle->is_applied()) {
    handle->set_applied_stored();
  }
  promise.set_value(std::move(handle));
}

void ArchiveSlice::get_temp_handle(BlockIdExt block_id, td::Promise<ConstBlockHandle> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  before_query();
  CHECK(!key_blocks_only_);
  std::string value;
  auto R = kv_->get(get_db_key_block_info(block_id), value);
  R.ensure();
  if (R.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "handle not in archive slice"));
    return;
  }
  auto E = create_block_handle(td::BufferSlice{value});
  E.ensure();
  auto handle = E.move_as_ok();
  if (!temp_) {
    handle->set_handle_moved_to_archive();
  }
  promise.set_value(std::move(handle));
}

void ArchiveSlice::get_file(ConstBlockHandle handle, FileReference ref_id, td::Promise<td::BufferSlice> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  before_query();
  std::string value;
  TRY_RESULT_PROMISE(promise, location, get_file_location(handle, ref_id));
  auto [p, offset] = location;
  promise = begin_async_query(std::move(promise));
  auto P = td::PromiseCreator::lambda(
      [promise = std::move(promise)](td::Result<std::pair<std::string, td::BufferSlice>> R) mutable {
        if (R.is_error()) {
          promise.set_error(R.move_as_error());
        } else {
          promise.set_value(std::move(R.move_as_ok().second));
        }
      });
  td::actor::create_actor<PackageReader>(PSTRING() << "reader." << td::PathView(p->path).file_name(), p->package,
                                         offset, std::move(P), statistics_.pack_statistics)
      .release();
}

void ArchiveSlice::get_block_common(AccountIdPrefixFull account_id,
                                    std::function<td::int32(ton_api::db_lt_desc_value &)> compare_desc,
                                    std::function<td::int32(ton_api::db_lt_el_value &)> compare, bool exact,
                                    td::Promise<ConstBlockHandle> promise) {
  if (destroyed_) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "package already gc'd"));
    return;
  }
  before_query();
  bool f = false;
  BlockIdExt block_id;
  td::uint32 ls = 0;
  for (td::uint32 len = 0; len <= 60; len++) {
    auto s = shard_prefix(account_id, len);
    auto key = get_db_key_lt_desc(s);
    std::string value;
    auto F = kv_->get(key, value);
    F.ensure();
    if (F.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
      if (!f) {
        continue;
      } else {
        break;
      }
    }
    f = true;
    auto G = fetch_tl_object<ton_api::db_lt_desc_value>(value, true);
    G.ensure();
    auto g = G.move_as_ok();
    if (compare_desc(*g) > 0) {
      continue;
    }
    td::uint32 l = g->first_idx_ - 1;
    BlockIdExt lseq;
    td::uint32 r = g->last_idx_;
    BlockIdExt rseq;
    while (r - l > 1) {
      auto x = (r + l) / 2;
      auto db_key = get_db_key_lt_el(s, x);
      F = kv_->get(db_key, value);
      F.ensure();
      CHECK(F.move_as_ok() == td::KeyValue::GetStatus::Ok);
      auto E = fetch_tl_object<ton_api::db_lt_el_value>(td::BufferSlice{value}, true);
      E.ensure();
      auto e = E.move_as_ok();
      int cmp_val = compare(*e);

      if (cmp_val < 0) {
        rseq = create_block_id(e->id_);
        r = x;
      } else if (cmp_val > 0) {
        lseq = create_block_id(e->id_);
        l = x;
      } else {
        get_temp_handle(create_block_id(e->id_), std::move(promise));
        return;
      }
    }
    if (rseq.is_valid()) {
      if (!block_id.is_valid() || block_id.id.seqno > rseq.id.seqno) {
        block_id = rseq;
      }
    }
    if (lseq.is_valid()) {
      if (ls < lseq.id.seqno) {
        ls = lseq.id.seqno;
      }
    }
    if (block_id.is_valid() && ls + 1 == block_id.id.seqno) {
      if (!exact) {
        get_temp_handle(block_id, std::move(promise));
      } else {
        promise.set_error(td::Status::Error(ErrorCode::notready, "ltdb: block not found"));
      }
      return;
    }
  }
  if (!exact && block_id.is_valid()) {
    get_temp_handle(block_id, std::move(promise));
  } else {
    promise.set_error(td::Status::Error(ErrorCode::notready, "ltdb: block not found"));
  }
}

void ArchiveSlice::get_block_by_lt(AccountIdPrefixFull account_id, LogicalTime lt,
                                   td::Promise<ConstBlockHandle> promise) {
  return get_block_common(
      account_id,
      [lt](ton_api::db_lt_desc_value &w) {
        return lt > static_cast<LogicalTime>(w.last_lt_) ? 1 : lt == static_cast<LogicalTime>(w.last_lt_) ? 0 : -1;
      },
      [lt](ton_api::db_lt_el_value &w) {
        return lt > static_cast<LogicalTime>(w.lt_) ? 1 : lt == static_cast<LogicalTime>(w.lt_) ? 0 : -1;
      },
      false, std::move(promise));
}

void ArchiveSlice::get_block_by_seqno(AccountIdPrefixFull account_id, BlockSeqno seqno,
                                      td::Promise<ConstBlockHandle> promise) {
  return get_block_common(
      account_id,
      [seqno](ton_api::db_lt_desc_value &w) {
        return seqno > static_cast<BlockSeqno>(w.last_seqno_)    ? 1
               : seqno == static_cast<BlockSeqno>(w.last_seqno_) ? 0
                                                                 : -1;
      },
      [seqno](ton_api::db_lt_el_value &w) {
        return seqno > static_cast<BlockSeqno>(w.id_->seqno_)    ? 1
               : seqno == static_cast<BlockSeqno>(w.id_->seqno_) ? 0
                                                                 : -1;
      },
      true, std::move(promise));
}

void ArchiveSlice::get_block_by_unix_time(AccountIdPrefixFull account_id, UnixTime ts,
                                          td::Promise<ConstBlockHandle> promise) {
  return get_block_common(
      account_id,
      [ts](ton_api::db_lt_desc_value &w) {
        return ts > static_cast<UnixTime>(w.last_ts_) ? 1 : ts == static_cast<UnixTime>(w.last_ts_) ? 0 : -1;
      },
      [ts](ton_api::db_lt_el_value &w) {
        return ts > static_cast<UnixTime>(w.ts_) ? 1 : ts == static_cast<UnixTime>(w.ts_) ? 0 : -1;
      },
      false, std::move(promise));
}

td::BufferSlice ArchiveSlice::get_db_key_lt_desc(ShardIdFull shard) {
  return create_serialize_tl_object<ton_api::db_lt_desc_key>(shard.workchain, shard.shard);
}

td::BufferSlice ArchiveSlice::get_db_key_lt_el(ShardIdFull shard, td::uint32 idx) {
  return create_serialize_tl_object<ton_api::db_lt_el_key>(shard.workchain, shard.shard, idx);
}

td::BufferSlice ArchiveSlice::get_db_key_block_info(BlockIdExt block_id) {
  return create_serialize_tl_object<ton_api::db_blockdb_key_value>(create_tl_block_id(block_id));
}

void ArchiveSlice::get_slice(td::uint64 archive_id, td::uint64 offset, td::uint32 limit,
                             td::Promise<td::BufferSlice> promise) {
  if (static_cast<td::uint32>(archive_id) != archive_id_) {
    promise.set_error(td::Status::Error(ErrorCode::error, "bad archive id"));
    return;
  }
  before_query();
  auto value = static_cast<td::uint32>(archive_id >> 32);
  PackageInfo *p;
  if (shard_separated_) {
    if (value >= packages_.size()) {
      promise.set_error(td::Status::Error(ErrorCode::notready, "no such package"));
      return;
    }
    p = packages_[value].get();
  } else {
    TRY_RESULT_PROMISE_ASSIGN(promise, p, choose_package(value, ShardIdFull{masterchainId}, false));
  }
  if (p->is_extra()) {
    promise.set_error(td::Status::Error(ErrorCode::error, "loading extra.pack is not allowed"));
    return;
  }
  promise = begin_async_query(std::move(promise));
  td::actor::create_actor<db::ReadFile>("readfile", p->path, offset, limit, 0, std::move(promise)).release();
}

void ArchiveSlice::get_archive_id(BlockSeqno masterchain_seqno, ShardIdFull shard_prefix,
                                  td::Promise<td::uint64> promise) {
  before_query();
  if (!sliced_mode_) {
    promise.set_result(archive_id_);
  } else {
    TRY_RESULT_PROMISE(promise, p, choose_package(masterchain_seqno, shard_prefix, false));
    if (shard_separated_) {
      promise.set_result(p->idx * (1ull << 32) + archive_id_);
    } else {
      promise.set_result(p->seqno * (1ull << 32) + archive_id_);
    }
  }
}

void ArchiveSlice::before_query() {
  if (status_ == st_closed) {
    LOG(DEBUG) << "Opening archive slice " << db_path_;
    td::RocksDbOptions db_options;
    db_options.statistics = statistics_.rocksdb_statistics;
    kv_ = std::make_unique<td::RocksDb>(td::RocksDb::open(db_path_, std::move(db_options)).move_as_ok());
    std::string value;
    auto R2 = kv_->get("status", value);
    R2.ensure();
    sliced_mode_ = false;
    slice_size_ = 100;

    if (R2.move_as_ok() == td::KeyValue::GetStatus::Ok) {
      if (value == "sliced") {
        sliced_mode_ = true;
        R2 = kv_->get("slices", value);
        R2.ensure();
        auto tot = td::to_integer<td::uint32>(value);
        R2 = kv_->get("slice_size", value);
        R2.ensure();
        slice_size_ = td::to_integer<td::uint32>(value);
        CHECK(slice_size_ > 0);
        R2 = kv_->get("shard_split_depth", value);
        R2.ensure();
        if (R2.move_as_ok() == td::KeyValue::GetStatus::Ok) {
          shard_split_depth_ = td::to_integer<td::uint32>(value);
          CHECK(shard_split_depth_ <= 60);
          shard_separated_ = true;
        } else {
          shard_split_depth_ = 0;
          shard_separated_ = false;
        }
        for (td::uint32 i = 0; i < tot; i++) {
          R2 = kv_->get(PSTRING() << "status." << i, value);
          R2.ensure();
          CHECK(R2.move_as_ok() == td::KeyValue::GetStatus::Ok);
          auto len = td::to_integer<td::uint64>(value);
          R2 = kv_->get(PSTRING() << "version." << i, value);
          R2.ensure();
          td::uint32 ver = 0;
          if (R2.move_as_ok() == td::KeyValue::GetStatus::Ok) {
            ver = td::to_integer<td::uint32>(value);
          }
          BlockSeqno seqno;
          std::optional<ShardIdFull> shard_or_extra;
          if (shard_separated_) {
            R2 = kv_->get(PSTRING() << "info." << i, value);
            R2.ensure();
            CHECK(R2.move_as_ok() == td::KeyValue::GetStatus::Ok);
            std::tie(seqno, shard_or_extra) = parse_package_info(std::move(value)).ensure().move_as_ok();
          } else {
            seqno = archive_id_ + slice_size_ * i;
            shard_or_extra = ShardIdFull{masterchainId};
          }
          add_package(seqno, shard_or_extra, len, ver);
        }
      } else {
        auto len = td::to_integer<td::uint64>(value);
        add_package(archive_id_, ShardIdFull{masterchainId}, len, 0);
      }
    } else {
      if (!temp_ && !key_blocks_only_) {
        sliced_mode_ = true;
        kv_->begin_transaction().ensure();
        kv_->set("status", "sliced").ensure();
        kv_->set("slices", "1").ensure();
        kv_->set("slice_size", td::to_string(slice_size_)).ensure();
        kv_->set("status.0", "0").ensure();
        kv_->set("version.0", td::to_string(default_package_version())).ensure();
        shard_separated_ = true;
        kv_->set("info.0", package_info_to_str(archive_id_, ShardIdFull{masterchainId})).ensure();
        kv_->set("shard_split_depth", td::to_string(shard_split_depth_)).ensure();
        kv_->commit_transaction().ensure();
        add_package(archive_id_, ShardIdFull{masterchainId}, 0, default_package_version());
      } else {
        kv_->begin_transaction().ensure();
        kv_->set("status", "0").ensure();
        kv_->commit_transaction().ensure();
        add_package(archive_id_, ShardIdFull{masterchainId}, 0, 0);
        if (temp_) {
          temp_max_seqnos_ready_ = true;
        }
      }
    }
  }
  status_ = st_open;
  if (!archive_lru_.empty()) {
    td::actor::send_closure(archive_lru_, &ArchiveLru::on_query, actor_id(this), p_id_,
                            packages_.size() + ESTIMATED_DB_OPEN_FILES);
  }
}

void ArchiveSlice::open_files() {
  before_query();
}

void ArchiveSlice::close_files() {
  if (status_ == st_open) {
    if (active_queries_ == 0) {
      do_close();
    } else {
      status_ = st_want_close;
    }
  }
}

void ArchiveSlice::iterate_block_handles(std::function<void(const BlockHandleInterface &)> f) {
  before_query();
  td::uint32 range_start = ton_api::db_blockdb_key_value::ID;
  td::uint32 range_end = td::bswap32(td::bswap32(ton_api::db_blockdb_key_value::ID) + 1);
  kv_->for_each_in_range(td::Slice{(char *)&range_start, 4}, td::Slice{(char *)&range_end, 4},
                         [&](td::Slice key, td::Slice value) -> td::Status {
                           auto r_key = fetch_tl_object<ton_api::db_blockdb_key_value>(key, true);
                           if (r_key.is_error()) {
                             return td::Status::OK();
                           }
                           auto r_handle = create_block_handle(value);
                           if (r_handle.is_ok()) {
                             f(*r_handle.ok());
                           }
                           return td::Status::OK();
                         });
}

void ArchiveSlice::get_temp_max_seqnos(td::Promise<std::map<ShardIdFull, BlockSeqno>> promise) {
  if (!temp_) {
    promise.set_error(td::Status::Error("not a temporary package"));
    return;
  }
  before_query();
  if (!temp_max_seqnos_ready_) {
    temp_max_seqnos_ready_ = true;
    td::uint32 range_start = ton_api::db_blockdb_key_value::ID;
    td::uint32 range_end = ton_api::db_blockdb_key_value::ID + 1;
    kv_->for_each_in_range(td::Slice{(char *)&range_start, 4}, td::Slice{(char *)&range_end, 4},
                           [this](td::Slice key, td::Slice) -> td::Status {
                             auto r_key = fetch_tl_object<ton_api::db_blockdb_key_value>(key, true);
                             if (r_key.is_ok()) {
                               update_temp_max_seqno(create_block_id(r_key.ok()->id_).id);
                             }
                             return td::Status::OK();
                           });
    for (auto &pack : packages_) {
      pack->package->iterate([this](std::string name, td::BufferSlice, td::uint64) -> bool {
        auto F = FileReference::create(name);
        if (F.is_ok()) {
          update_temp_max_seqno(F.ok_ref());
        }
        return true;
      });
    }
  }
  promise.set_result(temp_max_seqnos_);
}

void ArchiveSlice::update_temp_max_seqno(BlockId id) {
  if (temp_ && temp_max_seqnos_ready_) {
    BlockSeqno &x = temp_max_seqnos_[id.shard_full()];
    x = std::max(x, id.seqno);
  }
}

void ArchiveSlice::update_temp_max_seqno(FileReference &ref) {
  ref.ref().visit(td::overloaded([&](const fileref::Proof &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::ProofLink &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::Block &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::Signatures &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::Candidate &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::CandidateRef &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const fileref::BlockInfo &p) { update_temp_max_seqno(p.block_id.id); },
                                 [&](const auto &) {}));
}

void ArchiveSlice::do_close() {
  if (destroyed_) {
    return;
  }
  commit_transaction_now();
  CHECK(status_ != st_closed && active_queries_ == 0);
  LOG(DEBUG) << "Closing archive slice " << db_path_;
  status_ = st_closed;
  kv_ = {};
  if (statistics_.pack_statistics) {
    statistics_.pack_statistics->record_close(packages_.size());
  }
  packages_.clear();
  id_to_package_.clear();
}

template <typename T>
td::Promise<T> ArchiveSlice::begin_async_query(td::Promise<T> promise) {
  begin_async_query_impl();
  return [SelfId = actor_id(this), promise = std::move(promise)](td::Result<T> R) mutable {
    td::actor::send_closure(SelfId, &ArchiveSlice::end_async_query);
    promise.set_result(std::move(R));
  };
}

void ArchiveSlice::begin_async_query_impl() {
  ++active_queries_;
}

void ArchiveSlice::end_async_query() {
  CHECK(active_queries_ > 0);
  --active_queries_;
  if (active_queries_ == 0) {
    auto waiters = std::move(query_finish_waiters_);
    query_finish_waiters_.clear();
    for (auto &p : waiters) {
      p.set_value({});
    }
  }
  if (active_queries_ == 0 && status_ == st_want_close) {
    do_close();
  }
}

void ArchiveSlice::begin_transaction() {
  if (transaction_started_) {
    return;
  }
  transaction_started_ = true;
  kv_->begin_transaction().ensure();
}

void ArchiveSlice::commit_transaction(td::Promise<td::Unit> promise) {
  if (!transaction_started_ || !async_mode_) {
    commit_transaction_now();
    promise.set_value(td::Unit{});
    return;
  }
  transaction_commit_waiters_.push_back(std::move(promise));
  if (!transaction_commit_pending_) {
    transaction_commit_pending_ = true;
    td::actor::send_closure_later(actor_id(this), &ArchiveSlice::commit_transaction_now);
  }
}

td::actor::Task<> ArchiveSlice::commit_transaction_coro() {
  auto [task, promise] = td::actor::StartedTask<>::make_bridge();
  commit_transaction(std::move(promise));
  co_return co_await std::move(task);
}

void ArchiveSlice::commit_transaction_now() {
  if (!transaction_started_) {
    return;
  }
  kv_->commit_transaction().ensure();
  transaction_started_ = false;
  transaction_commit_pending_ = false;
  auto waiters = std::move(transaction_commit_waiters_);
  transaction_commit_waiters_.clear();
  if (!waiters.empty()) {
    LOG(DEBUG) << "Huge transaction size = " << waiters.size();
  }
  for (auto &promise : waiters) {
    promise.set_value(td::Unit{});
  }
}

void ArchiveSlice::set_async_mode(bool mode, td::Promise<td::Unit> promise) {
  async_mode_ = mode;
  if (!async_mode_) {
    commit_transaction_now();
  }

  td::MultiPromise mp;
  auto ig = mp.init_guard();
  ig.add_promise(std::move(promise));

  for (auto &p : packages_) {
    td::actor::send_closure(p->writer, &PackageWriter::set_async_mode, mode, ig.get_promise());
  }
}

ArchiveSlice::ArchiveSlice(td::uint32 archive_id, bool key_blocks_only, bool temp, bool finalized,
                           td::uint32 shard_split_depth, std::string db_root,
                           td::actor::ActorId<ArchiveLru> archive_lru, DbStatistics statistics)
    : archive_id_(archive_id)
    , key_blocks_only_(key_blocks_only)
    , temp_(temp)
    , finalized_(finalized)
    , p_id_(archive_id_, key_blocks_only_, temp_)
    , shard_split_depth_(temp || key_blocks_only ? 0 : shard_split_depth)
    , db_root_(std::move(db_root))
    , archive_lru_(std::move(archive_lru))
    , statistics_(statistics) {
  db_path_ = PSTRING() << db_root_ << p_id_.path() << p_id_.name() << ".index";
}

td::Result<ArchiveSlice::PackageInfo *> ArchiveSlice::choose_package(BlockSeqno masterchain_seqno,
                                                                     std::optional<ShardIdFull> shard_or_extra,
                                                                     bool force) {
  if (temp_ || key_blocks_only_ || !sliced_mode_) {
    return packages_[0].get();
  }
  if (masterchain_seqno < archive_id_) {
    return td::Status::Error(ErrorCode::notready, "too small masterchain seqno");
  }
  masterchain_seqno -= (masterchain_seqno - archive_id_) % slice_size_;
  CHECK((masterchain_seqno - archive_id_) % slice_size_ == 0);
  if (!shard_separated_) {
    shard_or_extra = ShardIdFull{masterchainId};
  } else if (shard_or_extra && !shard_or_extra.value().is_masterchain()) {
    shard_or_extra.value().shard |= 1;  // In case length is < split depth
    shard_or_extra = ton::shard_prefix(shard_or_extra.value(), shard_split_depth_);
  }
  auto it = id_to_package_.find({masterchain_seqno, shard_or_extra});
  if (it == id_to_package_.end()) {
    if (!force) {
      return td::Status::Error(ErrorCode::notready, "no such package");
    }
    begin_transaction();
    size_t v = packages_.size();
    kv_->set("slices", td::to_string(v + 1)).ensure();
    kv_->set(PSTRING() << "status." << v, "0").ensure();
    kv_->set(PSTRING() << "version." << v, td::to_string(default_package_version())).ensure();
    if (shard_separated_) {
      kv_->set(PSTRING() << "info." << v, package_info_to_str(masterchain_seqno, shard_or_extra)).ensure();
    }
    commit_transaction_now();
    add_package(masterchain_seqno, shard_or_extra, 0, default_package_version());
    return packages_[v].get();
  } else {
    return packages_[it->second].get();
  }
}

td::Result<ArchiveSlice::PackageInfo *> ArchiveSlice::choose_package(const ConstBlockHandle &handle, bool force) {
  if (handle) {
    return choose_package(handle->id().is_masterchain() ? handle->id().seqno() : handle->masterchain_ref_block(),
                          handle->id().shard_full(), force);
  }
  return choose_package(0, ShardIdFull{masterchainId}, true);
}

td::Result<ArchiveSlice::PackageInfo *> ArchiveSlice::choose_extra_package(const ConstBlockHandle &handle, bool force) {
  if (handle) {
    return choose_package(handle->id().is_masterchain() ? handle->id().seqno() : handle->masterchain_ref_block(), {},
                          force);
  }
  return choose_package(0, {}, true);
}

td::Result<std::pair<ArchiveSlice::PackageInfo *, td::uint64>> ArchiveSlice::get_file_location(ConstBlockHandle handle,
                                                                                               FileReference ref_id) {
  std::string value;
  auto status = kv_->get(ref_id.hash().to_hex(), value).ensure().move_as_ok();
  if (status == td::KeyValue::GetStatus::NotFound) {
    return td::Status::Error(ErrorCode::notready,
                             PSTRING() << "file " << ref_id.filename() << " not in archive slice " << get_name());
  }
  PackageInfo *p;
  td::uint64 offset;
  if (value.starts_with("extra.")) {
    TRY_RESULT_ASSIGN(offset, td::to_integer_safe<td::uint64>(td::as_slice(value).substr(strlen("extra."))));
    TRY_RESULT_ASSIGN(p, choose_extra_package(handle, false));
  } else {
    TRY_RESULT_ASSIGN(offset, td::to_integer_safe<td::uint64>(value));
    TRY_RESULT_ASSIGN(p, choose_package(handle, false));
  }
  return std::make_pair(p, offset);
}

void ArchiveSlice::add_package(td::uint32 seqno, std::optional<ShardIdFull> shard_or_extra, td::uint64 size,
                               td::uint32 version) {
  PackageId p_id{seqno, key_blocks_only_, temp_};
  std::string path_legacy = PSTRING() << db_root_ << p_id.path() << get_package_file_name(p_id, shard_or_extra, true);
  std::string path_new = PSTRING() << db_root_ << p_id.path() << get_package_file_name(p_id, shard_or_extra, false);
  if (path_legacy != path_new && td::stat(path_legacy).is_ok() && td::stat(path_new).is_ok()) {
    auto S = repair_pack_files(path_new, path_legacy, version, size);
    if (S.is_error()) {
      LOG(ERROR) << "Repair pack file '" << path_new << "' : " << S;
    } else {
      LOG(ERROR) << "Repair pack file '" << path_new << "' : DONE";
    }
  }
  std::string path;
  if (td::stat(path_legacy).is_ok()) {
    path = path_legacy;
  } else {
    path = path_new;
  }
  auto R = Package::open(path, false, true);
  if (R.is_error()) {
    LOG(FATAL) << "failed to open/create archive '" << path << "': " << R.move_as_error();
    return;
  }
  if (statistics_.pack_statistics) {
    statistics_.pack_statistics->record_open();
  }
  auto idx = td::narrow_cast<td::uint32>(packages_.size());
  id_to_package_[{seqno, shard_or_extra}] = idx;
  if (finalized_) {
    packages_.push_back(std::make_unique<PackageInfo>(nullptr, td::actor::ActorOwn<PackageWriter>(), seqno,
                                                      shard_or_extra, path, idx, version));
    return;
  }
  auto pack = std::make_shared<Package>(R.move_as_ok());
  if (version >= 1) {
    pack->truncate(size).ensure();
  }
  auto writer = td::actor::create_actor<PackageWriter>(PSTRING() << "writer." << td::PathView(path).file_name(), pack,
                                                       async_mode_, statistics_.pack_statistics);
  packages_.push_back(
      std::make_unique<PackageInfo>(std::move(pack), std::move(writer), seqno, shard_or_extra, path, idx, version));
}

namespace {

void destroy_db(std::string name, td::uint32 attempt, td::Promise<td::Unit> promise) {
  auto S = td::RocksDb::destroy(name);
  if (S.is_ok()) {
    promise.set_value(td::Unit());
    return;
  }
  if (attempt > 0 && attempt % 64 == 0) {
    LOG(ERROR) << "failed to destroy index " << name << ": " << S;
  } else {
    LOG(DEBUG) << "failed to destroy index " << name << ": " << S;
  }
  delay_action(
      [name, attempt, promise = std::move(promise)]() mutable { destroy_db(name, attempt + 1, std::move(promise)); },
      td::Timestamp::in(1.0));
}
}  // namespace

void ArchiveSlice::destroy(td::Promise<td::Unit> promise) {
  commit_transaction_now();
  before_query();
  destroyed_ = true;

  for (auto &p : packages_) {
    td::unlink(p->path).ensure();
  }
  if (statistics_.pack_statistics) {
    statistics_.pack_statistics->record_close(packages_.size());
  }
  packages_.clear();
  id_to_package_.clear();
  kv_ = nullptr;

  delay_action([name = db_path_, attempt = 0,
                promise = std::move(promise)]() mutable { destroy_db(name, attempt, std::move(promise)); },
               td::Timestamp::in(0.0));
}

BlockSeqno ArchiveSlice::max_masterchain_seqno() {
  auto key = get_db_key_lt_desc(ShardIdFull{masterchainId});
  std::string value;
  auto F = kv_->get(key, value);
  F.ensure();
  if (F.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
    return 0;
  }
  auto G = fetch_tl_object<ton_api::db_lt_desc_value>(value, true);
  G.ensure();
  auto g = G.move_as_ok();
  if (g->first_idx_ == g->last_idx_) {
    return 0;
  }
  auto last_idx = g->last_idx_ - 1;
  auto db_key = get_db_key_lt_el(ShardIdFull{masterchainId}, last_idx);
  F = kv_->get(db_key, value);
  F.ensure();
  CHECK(F.move_as_ok() == td::KeyValue::GetStatus::Ok);
  auto E = fetch_tl_object<ton_api::db_lt_el_value>(td::BufferSlice{value}, true);
  E.ensure();
  auto e = E.move_as_ok();
  return e->id_->seqno_;
}

void ArchiveSlice::delete_file(FileReference ref_id) {
  std::string value;
  auto R = kv_->get(ref_id.hash().to_hex(), value);
  R.ensure();
  if (R.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
    return;
  }
  kv_->erase(ref_id.hash().to_hex());
}

void ArchiveSlice::delete_handle(ConstBlockHandle handle) {
  delete_file(fileref::Proof{handle->id()});
  delete_file(fileref::ProofLink{handle->id()});
  delete_file(fileref::Block{handle->id()});
  delete_file(fileref::BlockHashes{handle->id()});
  kv_->erase(get_db_key_block_info(handle->id()));
}

void ArchiveSlice::move_file(FileReference ref_id, Package *old_pack, Package *pack) {
  LOG(DEBUG) << "moving " << ref_id.filename_short();
  std::string value;
  auto status = kv_->get(ref_id.hash().to_hex(), value).ensure().move_as_ok();
  if (status == td::KeyValue::GetStatus::NotFound) {
    return;
  }
  if (value.starts_with("extra.")) {
    return;
  }
  auto offset = td::to_integer_safe<td::uint64>(value).ensure().move_as_ok();
  auto V = old_pack->read(offset);
  V.ensure();
  auto data = std::move(V.move_as_ok().second);
  auto r = pack->append(ref_id.filename(), std::move(data), false);
  kv_->set(ref_id.hash().to_hex(), td::to_string(r));
}

void ArchiveSlice::move_handle(ConstBlockHandle handle, Package *old_pack, Package *pack) {
  move_file(fileref::Proof{handle->id()}, old_pack, pack);
  move_file(fileref::ProofLink{handle->id()}, old_pack, pack);
  move_file(fileref::Block{handle->id()}, old_pack, pack);
  move_file(fileref::BlockHashes{handle->id()}, old_pack, pack);
}

bool ArchiveSlice::truncate_block(BlockSeqno masterchain_seqno, BlockIdExt block_id, td::uint32 cutoff_seqno,
                                  Package *pack) {
  std::string value;
  auto R = kv_->get(get_db_key_block_info(block_id), value);
  R.ensure();
  CHECK(R.move_as_ok() == td::KeyValue::GetStatus::Ok);
  auto E = create_block_handle(value);
  E.ensure();
  auto handle = E.move_as_ok();
  auto seqno = handle->id().is_masterchain() ? handle->id().seqno() : handle->masterchain_ref_block();
  if (seqno > masterchain_seqno) {
    delete_handle(std::move(handle));
    return false;
  }

  auto S = choose_package(seqno, block_id.shard_full(), false);
  S.ensure();
  auto p = S.move_as_ok();
  CHECK(p->seqno <= cutoff_seqno);
  if (p->seqno == cutoff_seqno) {
    move_handle(std::move(handle), p->package.get(), pack);
  }

  return true;
}

void ArchiveSlice::truncate_shard(BlockSeqno masterchain_seqno, ShardIdFull shard, td::uint32 cutoff_seqno,
                                  Package *pack) {
  auto key = get_db_key_lt_desc(shard);
  std::string value;
  auto F = kv_->get(key, value);
  F.ensure();
  if (F.move_as_ok() == td::KeyValue::GetStatus::NotFound) {
    return;
  }
  auto G = fetch_tl_object<ton_api::db_lt_desc_value>(value, true);
  G.ensure();
  auto g = G.move_as_ok();
  if (g->first_idx_ == g->last_idx_) {
    return;
  }

  int new_last_idx = g->first_idx_;
  for (int i = g->first_idx_; i < g->last_idx_; i++) {
    auto db_key = get_db_key_lt_el(shard, i);
    F = kv_->get(db_key, value);
    F.ensure();
    CHECK(F.move_as_ok() == td::KeyValue::GetStatus::Ok);
    auto E = fetch_tl_object<ton_api::db_lt_el_value>(value, true);
    E.ensure();
    auto e = E.move_as_ok();

    if (truncate_block(masterchain_seqno, create_block_id(e->id_), cutoff_seqno, pack)) {
      CHECK(new_last_idx == i);
      new_last_idx = i + 1;
    }
  }

  if (g->last_idx_ != new_last_idx) {
    g->last_idx_ = new_last_idx;
    kv_->set(key, serialize_tl_object(g, true)).ensure();
  }
}

void ArchiveSlice::truncate(BlockSeqno masterchain_seqno, ConstBlockHandle handle, td::Promise<td::Unit> promise) {
  if (temp_ || archive_id_ > masterchain_seqno) {
    destroy(std::move(promise));
    return;
  }
  before_query();
  if (active_queries_ > 0) {
    LOG(INFO) << "TRUNCATE: wait for queries to finish";
    query_finish_waiters_.push_back(
        [this, masterchain_seqno, handle, promise = std::move(promise)](td::Result<> R) mutable {
          if (R.is_ok()) {
            truncate(masterchain_seqno, handle, std::move(promise));
          }
        });
    return;
  }
  LOG(INFO) << "TRUNCATE: slice " << archive_id_ << " maxseqno= " << max_masterchain_seqno()
            << " truncate_upto=" << masterchain_seqno;
  if (max_masterchain_seqno() <= masterchain_seqno) {
    promise.set_value(td::Unit());
    return;
  }

  std::map<std::optional<ShardIdFull>, PackageInfo *> old_packages;
  std::map<std::optional<ShardIdFull>, std::shared_ptr<Package>> new_packages;

  std::string value;
  auto status_key = create_serialize_tl_object<ton_api::db_lt_status_key>();
  auto R = kv_->get(status_key, value);
  R.ensure();

  auto F = fetch_tl_object<ton_api::db_lt_status_value>(value, true);
  F.ensure();
  auto f = F.move_as_ok();

  kv_->begin_transaction().ensure();
  for (int i = 0; i < f->total_shards_; i++) {
    auto shard_key = create_serialize_tl_object<ton_api::db_lt_shard_key>(i);
    R = kv_->get(shard_key, value);
    R.ensure();
    CHECK(R.move_as_ok() == td::KeyValue::GetStatus::Ok);

    auto G = fetch_tl_object<ton_api::db_lt_shard_value>(value, true);
    G.ensure();
    auto g = G.move_as_ok();
    ShardIdFull shard{g->workchain_, static_cast<td::uint64>(g->shard_)};

    auto package_r = choose_package(masterchain_seqno, shard, false);
    if (package_r.is_error()) {
      continue;
    }
    auto package = package_r.move_as_ok();
    CHECK(package);
    CHECK(!package->is_extra());
    if (!old_packages.contains(package->shard_or_extra)) {
      old_packages[package->shard_or_extra] = package;
      auto new_package_r = Package::open(package->path + ".new", false, true);
      new_package_r.ensure();
      auto new_package = std::make_shared<Package>(new_package_r.move_as_ok());
      new_package->truncate(0).ensure();
      new_packages[package->shard_or_extra] = std::move(new_package);
    }
    truncate_shard(masterchain_seqno, shard, package->seqno, new_packages[package->shard_or_extra].get());
  }

  for (auto &[shard_prefix, package] : old_packages) {
    auto new_package = new_packages[shard_prefix];
    CHECK(new_package);
    package->package = new_package;
    package->writer.reset();
    td::unlink(package->path).ensure();
    td::rename(package->path + ".new", package->path).ensure();
    package->writer = td::actor::create_actor<PackageWriter>(
        PSTRING() << "writer." << td::PathView(package->path).file_name(), new_package, async_mode_);
  }

  std::vector<std::unique_ptr<PackageInfo>> new_packages_info;

  if (!sliced_mode_) {
    kv_->set("status", td::to_string(packages_.at(0)->package->size())).ensure();
  } else {
    for (auto &package : packages_) {
      if (package->seqno <= masterchain_seqno) {
        new_packages_info.push_back(std::move(package));
      } else {
        td::unlink(package->path).ensure();
      }
    }
    id_to_package_.clear();
    for (td::uint32 i = 0; i < new_packages_info.size(); ++i) {
      PackageInfo &package = *new_packages_info[i];
      package.idx = i;
      kv_->set(PSTRING() << "status." << i, td::to_string(package.package->size())).ensure();
      kv_->set(PSTRING() << "version." << i, td::to_string(package.version)).ensure();
      if (shard_separated_) {
        kv_->set(PSTRING() << "info." << i, package_info_to_str(package.seqno, package.shard_or_extra)).ensure();
      }
      id_to_package_[{package.seqno, package.shard_or_extra}] = i;
    }
    for (size_t i = new_packages_info.size(); i < packages_.size(); i++) {
      kv_->erase(PSTRING() << "status." << i);
      kv_->erase(PSTRING() << "version." << i);
      kv_->erase(PSTRING() << "info." << i);
    }
    kv_->set("slices", td::to_string(new_packages_info.size()));
    if (statistics_.pack_statistics) {
      statistics_.pack_statistics->record_close(packages_.size() - new_packages_info.size());
    }
    packages_ = std::move(new_packages_info);
  }

  kv_->commit_transaction().ensure();
  promise.set_value(td::Unit());
}

td::Status ArchiveSlice::repair_pack_files(std::string path_new, std::string path_old, td::uint32 version,
                                           td::uint64 trunc_size) {
  /*
   * Old file is the file in format archive.xxx.0:8000000000000000.pack
   * New file is the file in format archive.xxx.0_8000000000000000.pack
   * After the update that changed files from old to new names, rollback of the node to the previous version
   * results in both files being present in DB.
   * This function merges their contents (or deletes one of them if it has no meaningful data).
   *
   * What happens after node rollback:
   * Node on the newer version appends data to package `file_new`.
   * After rollback, node creates package `file_old` and starts to append data to it, but starting from the same offset.
   * I.e. `file_old` starts with 4-byte package tag, followed by a bunch of zeroes, followed by package data.
   * How to merge: fill these zeroes with data from `file_new`.
   **/
  TRY_RESULT(file_new, td::FileFd::open(path_new, td::FileFd::Flags::Read));
  TRY_RESULT(file_old, td::FileFd::open(path_old, td::FileFd::Flags::Read));
  auto is_valid_package = [&](td::FileFd &f) -> td::Result<bool> {
    TRY_RESULT(size, f.get_size());
    if (size < 4) {
      return false;
    }
    td::uint32 header[1];
    TRY_RESULT(s, f.pread(td::MutableSlice(reinterpret_cast<td::uint8 *>(header), 4), 0));
    if (s != 4) {
      return td::Status::Error("read failed");
    }
    if (header[0] != Package::package_header_magic()) {
      return false;
    }
    return true;
  };

  TRY_RESULT(valid_new, is_valid_package(file_new));
  if (!valid_new) {
    LOG(ERROR) << "Repair pack file '" << path_new << "' : remove invalid new file";
    file_new.close();
    return td::unlink(path_new);
  }
  TRY_RESULT(valid_old, is_valid_package(file_old));
  if (!valid_old) {
    LOG(ERROR) << "Repair pack file '" << path_new << "' : remove invalid old file";
    file_old.close();
    return td::unlink(path_old);
  }

  td::uint8 buf[1 << 17];
  td::int64 split_offset = 0;
  TRY_RESULT(size_old, file_old.get_size());
  TRY_RESULT(size_new, file_new.get_size());
  for (td::int64 offset = 4; offset < size_old && split_offset == 0;) {
    TRY_RESULT(s, file_old.pread(td::MutableSlice(buf, std::min<td::int64>(sizeof(buf), size_old - offset)), offset));
    if (s == 0) {
      return td::Status::Error("read failed: unexpected EOF");
    }
    for (size_t i = 0; i < s; ++i) {
      if (buf[i] != 0) {
        split_offset = offset + i;
        break;
      }
    }
    offset += s;
  }
  if (split_offset == 0) {
    LOG(ERROR) << "Repair pack file '" << path_new << "' : remove old file (no actual data)";
    file_old.close();
    return td::unlink(path_old);
  }
  if (split_offset > size_new) {
    return td::Status::Error("unexpected old/new file sizes");
  }

  std::string path_tmp = path_old + ".tmp";
  SCOPE_EXIT {
    td::unlink(path_tmp).ignore();
  };
  TRY_RESULT(file_tmp, td::FileFd::open(path_tmp, td::FileFd::Truncate | td::FileFd::Create | td::FileFd::Write));
  for (td::int64 offset = 0; offset < split_offset;) {
    TRY_RESULT(s,
               file_new.pread(td::MutableSlice(buf, std::min<td::int64>(sizeof(buf), split_offset - offset)), offset));
    if (s == 0) {
      return td::Status::Error("read failed: unexpected EOF");
    }
    TRY_STATUS(file_tmp.write_all(td::Slice(buf, s)));
    offset += s;
  }
  for (td::int64 offset = split_offset; offset < size_old;) {
    TRY_RESULT(s, file_old.pread(td::MutableSlice(buf, std::min<td::int64>(sizeof(buf), size_old - offset)), offset));
    if (s == 0) {
      return td::Status::Error("read failed: unexpected EOF");
    }
    TRY_STATUS(file_tmp.write_all(td::Slice(buf, s)));
    offset += s;
  }
  TRY_STATUS(file_tmp.sync());
  file_tmp.close();
  file_new.close();
  file_old.close();

  TRY_RESULT(pack, Package::open(path_tmp, false, false));
  if (version >= 1) {
    pack.truncate(trunc_size);
  }
  pack.sync();

  TRY_STATUS(pack.iterate([&](std::string, td::BufferSlice, td::uint64) -> bool { return true; }));

  pack.fd().close();
  TRY_STATUS(td::rename(path_tmp, path_old));
  TRY_STATUS(td::unlink(path_new));
  return td::Status::OK();
}

static std::tuple<td::uint32, bool, bool> to_tuple(const PackageId &id) {
  return {id.id, id.temp, id.key};
}

void ArchiveLru::on_query(td::actor::ActorId<ArchiveSlice> slice, PackageId id, size_t files_count) {
  SliceInfo &info = slices_[to_tuple(id)];
  if (info.opened_idx != 0) {
    total_files_ -= info.files_count;
    lru_.erase(info.opened_idx);
  }
  info.actor = std::move(slice);
  total_files_ += (info.files_count = files_count);
  info.opened_idx = current_idx_++;
  if (!info.is_permanent) {
    lru_.emplace(info.opened_idx, id);
  }
  enforce_limit();
}

void ArchiveLru::set_permanent_slices(std::vector<PackageId> ids) {
  for (auto id : permanent_slices_) {
    SliceInfo &info = slices_[to_tuple(id)];
    if (!info.is_permanent) {
      continue;
    }
    info.is_permanent = false;
    if (info.opened_idx) {
      lru_.emplace(info.opened_idx, id);
    }
  }
  permanent_slices_ = std::move(ids);
  for (auto id : permanent_slices_) {
    SliceInfo &info = slices_[to_tuple(id)];
    if (info.is_permanent) {
      continue;
    }
    info.is_permanent = true;
    if (info.opened_idx) {
      lru_.erase(info.opened_idx);
    }
  }
  enforce_limit();
}

void ArchiveLru::enforce_limit() {
  while (total_files_ > max_total_files_ && lru_.size() > 1) {
    auto it = lru_.begin();
    auto it2 = slices_.find(to_tuple(it->second));
    lru_.erase(it);
    total_files_ -= it2->second.files_count;
    td::actor::send_closure(it2->second.actor, &ArchiveSlice::close_files);
    it2->second.opened_idx = 0;
  }
}

}  // namespace validator

}  // namespace ton
