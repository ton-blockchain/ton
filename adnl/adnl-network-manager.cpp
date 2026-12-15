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
#include <algorithm>

#include "td/actor/coro_utils.h"

#include "adnl-network-manager.hpp"
#include "adnl-peer-table.h"

namespace ton {

namespace adnl {

td::actor::ActorOwn<AdnlNetworkManager> AdnlNetworkManager::create() {
  return td::actor::create_actor<AdnlNetworkManagerImpl>("NetworkManager");
}

AdnlNetworkManagerImpl::OutDesc *AdnlNetworkManagerImpl::choose_out_iface(td::uint8 cat, td::uint32 priority) {
  auto it = out_desc_.upper_bound(priority);
  while (true) {
    if (it == out_desc_.begin()) {
      return nullptr;
    }
    it--;

    auto &v = it->second;
    for (auto &x : v) {
      if (x.cat_mask.test(cat)) {
        return &x;
      }
    }
  }
}

size_t AdnlNetworkManagerImpl::add_listening_udp_port(td::uint16 port) {
  auto it = port_2_socket_.find(port);
  if (it != port_2_socket_.end()) {
    return it->second;
  }
  auto idx = udp_sockets_.size();
  port_2_socket_[port] = idx;
  udp_sockets_.emplace_back(port);
  if (enabled_) {
    open_socket(idx);
  }
  return idx;
}

void AdnlNetworkManagerImpl::open_socket(size_t idx) {
  class Callback : public td::UdpServer::Callback {
   public:
    Callback(td::actor::ActorShared<AdnlNetworkManagerImpl> manager, size_t idx)
        : manager_(std::move(manager)), idx_(idx) {
    }

   private:
    td::actor::ActorShared<AdnlNetworkManagerImpl> manager_;
    size_t idx_;
    void on_udp_message(td::UdpMessage udp_message) override {
      td::actor::send_closure_later(manager_, &AdnlNetworkManagerImpl::receive_udp_message, std::move(udp_message),
                                    idx_);
    }
    void on_udp_socket_closed() override {
      td::actor::send_closure_later(manager_, &AdnlNetworkManagerImpl::on_udp_socket_closed, idx_);
    }
  };

  auto &socket = udp_sockets_[idx];
  socket.server = td::UdpServer::create("udp server", socket.port, std::make_unique<Callback>(actor_shared(this), idx))
                      .move_as_ok();
  socket.reflected = {};
}

void AdnlNetworkManagerImpl::set_enabled(bool enabled) {
  if (enabled_ == enabled) {
    return;
  }
  enabled_ = enabled;
  for (size_t idx = 0; idx < udp_sockets_.size(); ++idx) {
    auto &socket = udp_sockets_[idx];
    if (enabled_) {
      if (socket.server.empty() && !socket.closing) {
        open_socket(idx);
      }
    } else if (!socket.server.empty()) {
      socket.closing = true;
      socket.server.reset();
    }
  }
}

void AdnlNetworkManagerImpl::on_udp_socket_closed(size_t idx) {
  udp_sockets_[idx].closing = false;
  if (enabled_) {
    open_socket(idx);
  }
}

void AdnlNetworkManagerImpl::add_self_addr(td::IPAddress addr, AdnlCategoryMask cat_mask, td::uint32 priority) {
  auto port = td::narrow_cast<td::uint16>(addr.get_port());
  size_t idx = add_listening_udp_port(port);
  add_in_addr(InDesc{port, cat_mask}, idx);
  auto d = OutDesc{port, idx};
  for (auto &it : out_desc_[priority]) {
    if (it == d) {
      it.cat_mask |= cat_mask;
      return;
    }
  }

  d.cat_mask = cat_mask;
  out_desc_[priority].push_back(std::move(d));
}

void AdnlNetworkManagerImpl::receive_udp_message(td::UdpMessage message, size_t idx) {
  if (!enabled_) {
    return;
  }
  if (!callback_) {
    record_dropped(metrics::Direction::in, metrics::Reason::internal);
    LOG(ERROR) << this << ": dropping IN message [?->?]: peer table unitialized";
    return;
  }
  if (message.error.is_error()) {
    record_dropped(metrics::Direction::in, metrics::Reason::internal);
    VLOG(adnl, WARNING) << this << ": dropping ERROR message: " << message.error;
    return;
  }
  if (message.data.size() < 32) {
    record_dropped(metrics::Direction::in, metrics::Reason::invalid);
    VLOG(adnl, WARNING) << this << ": received too small packet of size " << message.data.size();
    return;
  }
  if (message.data.size() >= get_mtu() + 128) {
    VLOG(adnl, INFO) << this << ": received huge packet of size " << message.data.size();
  }
  if (idx >= udp_sockets_.size()) {
    VLOG(adnl, ERROR) << this << ": dropping message to unknown socket #" << idx;
    return;
  }
  auto &socket = udp_sockets_[idx];
  if (socket.server.empty()) {
    return;
  }
  if (socket.in_desc == std::numeric_limits<size_t>::max()) {
    record_dropped(metrics::Direction::in, metrics::Reason::internal);
    VLOG(adnl, WARNING) << this << ": received packet to port without InDesc";
    return;
  }
  AdnlCategoryMask cat_mask = in_desc_[socket.in_desc].cat_mask;
  if (message.data.size() >= get_mtu()) {
    VLOG(adnl, INFO) << this << ": received huge packet of size " << message.data.size();
  }
  received_messages_++;
  if (received_messages_ % 64 == 0) {
    VLOG(adnl, DEBUG) << this << ": received " << received_messages_ << " udp messages";
  }

  VLOG(adnl, DEBUG) << this << ": received message of size " << message.data.size();
  callback_->receive_packet(message.address, cat_mask, std::move(message.data));
}

void AdnlNetworkManagerImpl::send_udp_packet(AdnlNodeIdShort src_id, AdnlNodeIdShort dst_id, td::IPAddress dst_addr,
                                             td::uint32 priority, td::BufferSlice data) {
  if (!enabled_) {
    return;
  }
  auto it = adnl_id_2_cat_.find(src_id);
  if (it == adnl_id_2_cat_.end()) {
    record_dropped(metrics::Direction::out, metrics::Reason::internal);
    VLOG(adnl, WARNING) << this << ": dropping OUT message [" << src_id << "->" << dst_id << "]: unknown src";
    return;
  }

  auto out = choose_out_iface(it->second, priority);
  if (!out) {
    record_dropped(metrics::Direction::out, metrics::Reason::internal);
    VLOG(adnl, WARNING) << this << ": dropping OUT message [" << src_id << "->" << dst_id << "]: no out rules";
    return;
  }

  auto &v = *out;
  auto &socket = udp_sockets_[v.socket_idx];
  if (socket.server.empty()) {
    return;
  }

  td::UdpMessage M;
  M.address = dst_addr;
  M.data = std::move(data);

  if (M.data.size() > get_mtu()) {
    VLOG(adnl, ERROR) << this << ": dropping OUT message [" << src_id << "->" << dst_id
                      << "]: too big: size=" << M.data.size() << " mtu=" << get_mtu();
    return;
  }

  td::actor::send_closure(socket.server, &td::UdpServer::send, std::move(M));
}

td::actor::Task<> AdnlNetworkManagerImpl::collect(metrics::Context ctx) {
  // Fold the socket-level counters (send/receive calls, kernel drops) into the wire tier as deltas
  // against the last scrape. A socket at the same index may have been reopened since the ask.
  std::vector<td::actor::StartedTask<td::UdpServerStats>> asks;
  std::vector<std::pair<size_t, td::actor::ActorId<td::UdpServer>>> sockets;
  for (size_t i = 0; i < udp_sockets_.size(); ++i) {
    auto server = udp_sockets_[i].server.get();
    if (!server.empty()) {
      sockets.emplace_back(i, server);
      asks.push_back(td::actor::ask(server, &td::UdpServer::collect));
    }
  }
  auto stats = co_await td::actor::all_wrap(std::move(asks));
  // Socket counters only grow, so an inversion means this ask completed out of order against a newer
  // one. Such a snapshot is stale as a whole: folding nothing but keeping it as `reflected` would
  // re-fold the difference against the newer one on the next scrape.
  auto regressed = [](const td::UdpDirCounters &cur, const td::UdpDirCounters &prev) {
    return cur.syscalls < prev.syscalls || cur.dropped < prev.dropped || cur.bytes < prev.bytes ||
           cur.packets < prev.packets;
  };
  for (size_t i = 0; i < stats.size(); i++) {
    auto [socket_idx, server] = sockets[i];
    auto &socket = udp_sockets_[socket_idx];
    if (stats[i].is_error() || socket.server.get() != server) {
      continue;
    }
    const auto &cur = stats[i].ok();
    auto &prev = socket.reflected;
    if (regressed(cur.in, prev.in) || regressed(cur.out, prev.out)) {
      continue;
    }
    auto &in = metrics_.dir.at(metrics::Direction::in);
    auto &out = metrics_.dir.at(metrics::Direction::out);
    // The socket is the only honest source for what actually crossed it: it counts bytes/packets for
    // the datagrams the kernel accepted, and a datagram it refuses is a drop, not wire traffic.
    in.data.bytes.inc(cur.in.bytes - prev.in.bytes);
    in.data.packets.inc(cur.in.packets - prev.in.packets);
    out.data.bytes.inc(cur.out.bytes - prev.out.bytes);
    out.data.packets.inc(cur.out.packets - prev.out.packets);
    in.syscalls.inc(cur.in.syscalls - prev.in.syscalls);
    out.syscalls.inc(cur.out.syscalls - prev.out.syscalls);
    // Inbound loss is the kernel's receive queue overflowing; outbound loss is the kernel refusing
    // a datagram we handed it (EMSGSIZE/EACCES/EPERM).
    in.dropped.at(metrics::Reason::limited).inc(cur.in.dropped - prev.in.dropped);
    out.dropped.at(metrics::Reason::internal).inc(cur.out.dropped - prev.out.dropped);
    prev = cur;
  }

  metrics_.listening_sockets.set(std::count_if(udp_sockets_.begin(), udp_sockets_.end(),
                                               [](const auto &socket) { return !socket.server.empty(); }));
  ctx.with_name("adnl").with_name("wire").collect(metrics_);
  co_return {};
}

}  // namespace adnl

}  // namespace ton
