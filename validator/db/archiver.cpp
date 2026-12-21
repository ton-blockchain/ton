/*
    This file is part of TON Blockchain Library.

    TON Blockchain Library is free software: you can redistribute it and/or modify
    it under the terms of the GNU Lesser General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    TON Blockchain Library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more etails.

    You should have received a copy of the GNU Lesser General Public License
    along with TON Blockchain Library.  If not, see <http://www.gnu.org/licenses/>.

    Copyright 2017-2020 Telegram Systems LLP
*/
#include "ton/ton-tl.hpp"

#include "archiver.hpp"
#include "rootdb.hpp"

namespace ton {

namespace validator {

BlockArchiver::BlockArchiver(BlockHandle handle, td::actor::ActorId<ArchiveManager> archive_db,
                             td::actor::ActorId<Db> db, td::Promise<td::Unit> promise)
    : handle_(std::move(handle)), archive_(archive_db), db_(std::move(db)), promise_(std::move(promise)) {
}

void BlockArchiver::start_up() {
  run().start().detach();
}

td::actor::Task<> BlockArchiver::run() {
  auto result = co_await run_inner().wrap();
  if (result.is_error()) {
    VLOG(validator, WARNING) << "failed to archive block " << handle_->id() << ": " << result.error();
  } else {
    VLOG(validator, DEBUG) << "finished archiving block in " << timer_.elapsed() << " s";
  }
  promise_.set_result(std::move(result));
  stop();
  co_return {};
}

td::actor::Task<> BlockArchiver::run_inner() {
  VLOG(validator, DEBUG) << "started block archiver for " << handle_->id();
  if (handle_->moved_to_archive()) {
    VLOG(validator, DEBUG) << "already moved";
    co_return {};
  }
  if (handle_->id().is_masterchain()) {
    auto state = td::Ref<MasterchainState>{co_await td::actor::ask(db_, &Db::get_block_state, handle_)};
    td::uint32 monitor_min_split = state->monitor_min_split_depth(basechainId);
    td::actor::send_closure(archive_, &ArchiveManager::set_current_shard_split_depth, monitor_min_split);
  }
  VLOG(validator, DEBUG) << "loading data";
  BlockFiles block_files;
  td::actor::StartedTask<td::BufferSlice> task_data, task_boc_hashes, task_proof, task_proof_link;
  std::vector<FileReference> file_refs;
  if (handle_->received()) {
    task_data = td::actor::ask(archive_, &ArchiveManager::get_file, handle_, fileref::Block{handle_->id()});
  }
  if (handle_->stored_boc_hashes()) {
    task_boc_hashes = td::actor::ask(archive_, &ArchiveManager::get_file, handle_, fileref::BlockHashes{handle_->id()});
  }
  if (handle_->inited_proof()) {
    task_proof = td::actor::ask(archive_, &ArchiveManager::get_file, handle_, fileref::Proof{handle_->id()});
  }
  if (handle_->inited_proof_link()) {
    task_proof_link = td::actor::ask(archive_, &ArchiveManager::get_file, handle_, fileref::ProofLink{handle_->id()});
  }
  if (task_data.valid()) {
    block_files.data = co_await std::move(task_data);
  }
  if (task_boc_hashes.valid()) {
    block_files.boc_hashes = co_await std::move(task_boc_hashes);
  }
  if (task_proof.valid()) {
    block_files.proof = co_await std::move(task_proof);
  }
  if (task_proof_link.valid()) {
    block_files.proof_link = co_await std::move(task_proof_link);
  }
  VLOG(validator, DEBUG) << "loaded data";
  co_await td::actor::ask(archive_, &ArchiveManager::move_block_to_archive, handle_, std::move(block_files));
  co_return {};
}

}  // namespace validator

}  // namespace ton
