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

#include "absl/functional/internal/any_invocable.h"
#include "td/db/RocksDb.h"
#include "td/utils/Random.h"
#include "td/utils/crypto.h"
#include "td/utils/tl_parsers.h"
#include "td/utils/tl_storers.h"

#include "adnl-channel.h"
#include "adnl-ext-client.h"
#include "adnl-peer-table.hpp"
#include "adnl-peer.h"
#include "adnl-query.h"
#include "adnl-tunnel.h"
#include "utils.hpp"

namespace ton {

namespace adnl {

td::int32 Adnl::adnl_start_time() {
  static td::int32 start_time = [] {
    auto init_start_time = static_cast<td::int32>(td::Clocks::system());
    CHECK(init_start_time > 0);
    return init_start_time;
  }();
  return start_time;
}

td::actor::ActorOwn<Adnl> Adnl::create(std::string db, td::actor::ActorId<keyring::Keyring> keyring) {
  adnl_start_time();
  return td::actor::ActorOwn<Adnl>(td::actor::create_actor<AdnlPeerTableImpl>("PeerTable", db, keyring));
}

void AdnlPeerTableImpl::receive_packet(td::IPAddress addr, AdnlCategoryMask cat_mask, td::BufferSlice data) {
  metrics_.transport.inbound_packets.inc();
  if (data.size() < 32) {
    record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
    VLOG(adnl, WARNING) << this << ": dropping IN message [?->?]: message too short: len=" << data.size();
    return;
  }

  AdnlNodeIdShort dst{data.as_slice().truncate(32)};
  data.confirm_read(32);

  auto it = local_ids_.find(dst);
  if (it != local_ids_.end()) {
    if (!native_adnl_ingress_ids_.contains(dst)) {
      record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
      VLOG(adnl, DEBUG) << this << ": dropping IN message [?->" << dst << "]: native ADNL ingress is disabled";
      return;
    }
    if (!cat_mask.test(it->second.cat)) {
      record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
      VLOG(adnl, WARNING) << this << ": dropping IN message [?->" << dst << "]: category mismatch";
      return;
    }
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::receive, addr, std::move(data));
    return;
  }

  AdnlChannelIdShort dst_chan_id{dst.pubkey_hash()};
  auto it2 = channels_.find(dst_chan_id);
  if (it2 != channels_.end()) {
    if (!cat_mask.test(it2->second.second)) {
      record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
      VLOG(adnl, WARNING) << this << ": dropping IN message to channel [?->" << dst << "]: category mismatch";
      return;
    }
    td::actor::send_closure(it2->second.first, &AdnlChannel::receive, addr, std::move(data));
    return;
  }

  record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
  VLOG(adnl, DEBUG) << this << ": dropping IN message [?->" << dst << "]: unknown dst " << dst
                    << " (len=" << (data.size() + 32) << ")";
}

void AdnlPeerTableImpl::update_id(AdnlPeerTableImpl::PeerInfo &peer_info, AdnlNodeIdFull &&peer_id) {
  if (peer_info.peer_id.empty()) {
    peer_info.peer_id = std::move(peer_id);
    for (auto &e : peer_info.peers) {
      td::actor::send_closure(e.second.actor, &AdnlPeerPair::update_peer_id, peer_info.peer_id);
    }
  }
}

td::actor::ActorOwn<AdnlPeerPair> &AdnlPeerTableImpl::get_peer_pair(AdnlNodeIdShort peer_id,
                                                                    AdnlPeerTableImpl::PeerInfo &peer_info,
                                                                    AdnlNodeIdShort local_id,
                                                                    AdnlPeerTableImpl::LocalIdInfo &local_id_info) {
  auto it = peer_info.peers.find(local_id);
  if (it == peer_info.peers.end()) {
    it = peer_info.peers
             .emplace(local_id, AdnlPeerPair::create(network_manager_, actor_id(this), local_id_info.mode,
                                                     local_id_info.local_id.get(), dht_node_, local_id, peer_id))
             .first;
    if (!peer_info.peer_id.empty()) {
      td::actor::send_closure(it->second.actor, &AdnlPeerPair::update_peer_id, peer_info.peer_id);
    }
  }
  set_peer_pair_idle(local_id, peer_id, it->second, false);
  return it->second.actor;
}

AdnlPeerTableImpl::PeerPair *AdnlPeerTableImpl::get_peer_pair_if_exists(AdnlNodeIdShort peer_id,
                                                                        AdnlNodeIdShort local_id) {
  auto p_it = peers_.find(peer_id);
  if (p_it == peers_.end()) {
    return nullptr;
  }
  auto l_it = p_it->second.peers.find(local_id);
  return l_it == p_it->second.peers.end() ? nullptr : &l_it->second;
}

void AdnlPeerTableImpl::receive_decrypted_packet(AdnlNodeIdShort dst, AdnlPacket packet, td::uint64 serialized_size) {
  metrics_.transport.decrypt_packets.inc();
  metrics_.transport.decrypt_bytes.inc(serialized_size);
  if (auto S = packet.run_basic_checks(); S.is_error()) {
    record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
    VLOG(adnl, INFO) << this << ": dropping IN message [?->" << dst << "]: " << S;
    return;
  }

  if (!packet.inited_from_short()) {
    record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
    VLOG(adnl, INFO) << this << ": dropping IN message [?->" << dst << "]: src not set";
    return;
  }
  AdnlNodeIdShort src = packet.from_short();

  auto it = peers_.find(src);
  if (it == peers_.end()) {
    if (!packet.inited_from()) {
      record_transport_dropped(metrics::Direction::in, metrics::Reason::invalid);
      VLOG(adnl, INFO) << this << ": dropping IN message [" << packet.from_short() << "->" << dst
                       << "]: unknown peer and no full src in packet";
      return;
    }
    if (network_manager_.empty()) {
      record_transport_dropped(metrics::Direction::in, metrics::Reason::internal);
      VLOG(adnl, INFO) << this << ": dropping IN message [" << packet.from_short() << "->" << dst
                       << "]: unknown peer and network manager uninitialized";
      return;
    }

    it = peers_.try_emplace(src).first;
  }

  auto it2 = local_ids_.find(dst);
  if (it2 == local_ids_.end()) {
    record_transport_dropped(metrics::Direction::in, metrics::Reason::internal);
    VLOG(adnl, ERROR) << this << ": dropping IN message [" << packet.from_short() << "->" << dst
                      << "]: unknown dst (but how did we decrypt message?)";
    return;
  }

  if (packet.inited_from()) {
    update_id(it->second, packet.from());
  }

  td::actor::send_closure(get_peer_pair(src, it->second, dst, it2->second), &AdnlPeerPair::receive_packet,
                          std::move(packet), serialized_size);
}

void AdnlPeerTableImpl::add_peer(AdnlNodeIdShort local_id, AdnlNodeIdFull id, AdnlAddressList addr_list) {
  auto id_short = id.compute_short_id();
  VLOG(adnl, DEBUG) << this << ": adding peer " << id_short << " for local id " << local_id;

  auto it2 = local_ids_.find(local_id);
  CHECK(it2 != local_ids_.end());

  auto &peer_info = peers_[id_short];
  update_id(peer_info, std::move(id));
  if (!addr_list.empty()) {
    td::actor::send_closure(get_peer_pair(id_short, peer_info, local_id, it2->second), &AdnlPeerPair::update_addr_list,
                            std::move(addr_list), false);
  }
}

void AdnlPeerTableImpl::add_static_nodes_from_config(AdnlNodesList nodes) {
  for (auto &node : nodes.nodes()) {
    auto id_short = node.compute_short_id();
    VLOG(adnl, INFO) << "[staticnodes] adding static node from config " << id_short;
    config_static_nodes_.emplace(id_short, std::move(node));
  }
}

void AdnlPeerTableImpl::add_static_peer(AdnlNode node) {
  auto id = node.compute_short_id();
  VLOG(adnl, DEBUG) << "[staticnodes] adding static node " << id;
  if (auto it = peers_.find(id); it != peers_.end()) {
    update_id(it->second, node.pub_id());
    for (auto &e : it->second.peers) {
      td::actor::send_closure(e.second.actor, &AdnlPeerPair::update_addr_list, node.addr_list(), true);
    }
  }
  if (auto it = static_nodes_.find(id); it != static_nodes_.end()) {
    it->second = std::move(node);
  } else {
    static_nodes_.emplace(id, std::move(node));
  }
}

void AdnlPeerTableImpl::del_static_peer(AdnlNodeIdShort id) {
  static_nodes_.erase(id);
}

std::set<td::uint32> AdnlPeerTableImpl::update_custom_quic_endpoints(AdnlNodeIdShort local_id, QuicEndpoints endpoints,
                                                                     bool add) {
  for (const auto &[peer_id, endpoint] : endpoints) {
    auto path = std::make_pair(local_id, peer_id);
    if (add) {
      custom_quic_endpoints_.emplace(path, endpoint);
    } else {
      auto [begin, end] = custom_quic_endpoints_.equal_range(path);
      auto it = std::find_if(begin, end, [&](const auto &entry) { return entry.second == endpoint; });
      if (it == end) {
        LOG(WARNING) << "Removing unknown custom QUIC endpoint " << local_id << " -> " << peer_id << " " << endpoint;
        continue;
      }
      custom_quic_endpoints_.erase(it);
    }
  }
  std::set<td::uint32> ips;
  for (const auto &[_, endpoint] : custom_quic_endpoints_) {
    ips.insert(endpoint.get_ipv4());
  }
  return ips;
}

void AdnlPeerTableImpl::send_message_in(AdnlNodeIdShort src, AdnlNodeIdShort dst, AdnlMessage message,
                                        td::uint32 flags) {
  auto it2 = local_ids_.find(src);
  if (it2 == local_ids_.end()) {
    record_transport_dropped(metrics::Direction::out, metrics::Reason::invalid);
    LOG(ERROR) << this << ": dropping OUT message [" << src << "->" << dst << "]: unknown src";
    return;
  }
  auto &peer_info = peers_[dst];

  std::vector<OutboundAdnlMessage> messages;
  messages.push_back(OutboundAdnlMessage{std::move(message), flags});
  td::actor::send_closure(get_peer_pair(dst, peer_info, src, it2->second), &AdnlPeerPair::send_messages,
                          std::move(messages));
}

void AdnlPeerTableImpl::answer_query(AdnlNodeIdShort src, AdnlNodeIdShort dst, AdnlQueryId query_id,
                                     td::BufferSlice data) {
  if (data.size() > get_mtu()) {
    metrics_.app.record_dropped(metrics::Direction::out, metrics::Reason::limited);
    LOG(ERROR) << this << ": dropping OUT message [" << src << "->" << dst
               << "]: message too big: size=" << data.size();
    return;
  }
  // App send traffic is accounted on the peer-pair (see AdnlPeerPairImpl::send_messages).
  send_message_in(src, dst, adnlmessage::AdnlMessageAnswer{query_id, std::move(data)}, 0);
}

void AdnlPeerTableImpl::send_query(AdnlNodeIdShort src, AdnlNodeIdShort dst, std::string name,
                                   td::Promise<td::BufferSlice> promise, td::Timestamp timeout, td::BufferSlice data) {
  if (data.size() > huge_packet_max_size()) {
    metrics_.app.record_dropped(metrics::Direction::out, metrics::Reason::limited);
    VLOG(adnl, WARNING) << "dropping too big packet [" << src << "->" << dst << "]: size=" << data.size();
    VLOG(adnl, WARNING) << "DUMP: " << td::buffer_to_hex(data.as_slice().truncate(128));
    return;
  }

  auto it2 = local_ids_.find(src);
  if (it2 == local_ids_.end()) {
    record_transport_dropped(metrics::Direction::out, metrics::Reason::invalid);
    LOG(ERROR) << this << ": dropping OUT message [" << src << "->" << dst << "]: unknown src";
    return;
  }
  auto &peer_info = peers_[dst];

  // Round trip starts here, where the peer pair takes the query: the early returns above never
  // handed it to the transport, so they are not round trips at all. The answer completes on the
  // query's own actor, hence the hop back to this thread.
  promise = [timer = td::Timer(), magic = metrics::resolve_tl_magic(data.as_slice()), dst, self = actor_id(this),
             promise = std::move(promise)](td::Result<td::BufferSlice> R) mutable {
    td::actor::send_closure(self, &AdnlPeerTableImpl::record_query_roundtrip, dst, magic, timer.elapsed(), R.is_ok());
    promise.set_result(std::move(R));
  };
  td::actor::send_closure(get_peer_pair(dst, peer_info, src, it2->second), &AdnlPeerPair::send_query, name,
                          std::move(promise), timeout, std::move(data), 0);
}

void AdnlPeerTableImpl::add_id_ex(AdnlNodeIdFull id, AdnlAddressList addr_list, td::uint8 cat, td::uint32 mode) {
  CHECK(id.pubkey().is_ed25519());
  auto a = id.compute_short_id();
  VLOG(adnl, INFO) << "adnl: adding local id " << a;

  auto it = local_ids_.find(a);

  if (it != local_ids_.end()) {
    if (it->second.cat != cat) {
      it->second.cat = cat;
      if (!network_manager_.empty()) {
        td::actor::send_closure(network_manager_, &AdnlNetworkManager::set_local_id_category, a, cat);
      }
    }
    it->second.address_list = addr_list;
    for (auto &cb : local_id_callbacks_) {
      cb->local_id_updated(a, addr_list);
    }
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::update_address_list, std::move(addr_list));
  } else {
    for (auto &cb : local_id_callbacks_) {
      cb->local_id_added(id, addr_list);
    }
    local_ids_.emplace(a, LocalIdInfo{td::actor::create_actor<AdnlLocalId>("localid", id, addr_list, mode,
                                                                           actor_id(this), keyring_, dht_node_),
                                      cat, mode, id, addr_list});
    if (!network_manager_.empty()) {
      td::actor::send_closure(network_manager_, &AdnlNetworkManager::set_local_id_category, a, cat);
    }
  }
}

void AdnlPeerTableImpl::del_id(AdnlNodeIdShort id, td::Promise<td::Unit> promise) {
  VLOG(adnl, INFO) << "adnl: deleting local id " << id;
  if (local_ids_.erase(id)) {
    for (auto &cb : local_id_callbacks_) {
      cb->local_id_deleted(id);
    }
  }
  promise.set_value(td::Unit());
}

void AdnlPeerTableImpl::enable_native_adnl_ingress(AdnlNodeIdShort id) {
  native_adnl_ingress_ids_.insert(id);
}

void AdnlPeerTableImpl::subscribe(AdnlNodeIdShort dst, std::string prefix, std::unique_ptr<Callback> callback) {
  auto it = local_ids_.find(dst);
  LOG_CHECK(it != local_ids_.end()) << "dst=" << dst;

  td::actor::send_closure(it->second.local_id, &AdnlLocalId::subscribe, prefix, std::move(callback));
}

void AdnlPeerTableImpl::unsubscribe(AdnlNodeIdShort dst, std::string prefix) {
  auto it = local_ids_.find(dst);

  if (it != local_ids_.end()) {
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::unsubscribe, prefix);
  }
}

void AdnlPeerTableImpl::add_local_id_callback(std::unique_ptr<LocalIdCallback> callback) {
  for (auto &[_, info] : local_ids_) {
    callback->local_id_added(info.id_full, info.address_list);
  }
  local_id_callbacks_.push_back(std::move(callback));
}

void AdnlPeerTableImpl::register_dht_node(td::actor::ActorId<dht::Dht> dht_node) {
  dht_node_ = dht_node;

  for (auto &e : peers_) {
    for (auto &e2 : e.second.peers) {
      td::actor::send_closure(e2.second.actor, &AdnlPeerPair::update_dht_node, dht_node_);
    }
  }
  for (auto &local_id : local_ids_) {
    td::actor::send_closure(local_id.second.local_id, &AdnlLocalId::update_dht_node, dht_node_);
  }
}

void AdnlPeerTableImpl::register_network_manager(td::actor::ActorId<AdnlNetworkManager> network_manager) {
  network_manager_ = std::move(network_manager);

  class Cb : public AdnlNetworkManager::Callback {
   public:
    void receive_packet(td::IPAddress addr, AdnlCategoryMask cat_mask, td::BufferSlice data) override {
      td::actor::send_closure(id_, &AdnlPeerTableImpl::receive_packet, addr, std::move(cat_mask), std::move(data));
    }
    Cb(td::actor::ActorId<AdnlPeerTableImpl> id) : id_(id) {
    }

   private:
    td::actor::ActorId<AdnlPeerTableImpl> id_;
  };

  auto cb = std::make_unique<Cb>(actor_id(this));
  td::actor::send_closure(network_manager_, &AdnlNetworkManager::install_callback, std::move(cb));

  for (auto &id : local_ids_) {
    td::actor::send_closure(network_manager_, &AdnlNetworkManager::set_local_id_category, id.first, id.second.cat);
  }
}

void AdnlPeerTableImpl::get_addr_list(AdnlNodeIdShort id, td::Promise<AdnlAddressList> promise) {
  auto it = local_ids_.find(id);
  if (it == local_ids_.end()) {
    promise.set_error(td::Status::Error(ErrorCode::notready));
    return;
  }
  td::actor::send_closure(it->second.local_id, &AdnlLocalId::get_addr_list_async, std::move(promise));
}

void AdnlPeerTableImpl::get_self_node(AdnlNodeIdShort id, td::Promise<AdnlNode> promise) {
  auto it = local_ids_.find(id);
  if (it == local_ids_.end()) {
    promise.set_error(td::Status::Error(ErrorCode::notready));
    return;
  }
  td::actor::send_closure(it->second.local_id, &AdnlLocalId::get_self_node, std::move(promise));
}

void AdnlPeerTableImpl::get_peer_node(AdnlNodeIdShort local_id, AdnlNodeIdShort peer_id,
                                      td::Promise<AdnlNode> promise) {
  auto it2 = local_ids_.find(local_id);
  if (it2 == local_ids_.end()) {
    promise.set_error(td::Status::Error("unknown local id"));
    return;
  }
  auto &peer_info = peers_[peer_id];
  td::actor::send_closure(get_peer_pair(peer_id, peer_info, local_id, it2->second), &AdnlPeerPair::get_peer_node,
                          /* cached_only = */ false, std::move(promise));
}

void AdnlPeerTableImpl::get_quic_endpoint(AdnlNodeIdShort local_id, AdnlNodeIdShort peer_id, bool allow_discovery,
                                          td::Promise<td::IPAddress> promise) {
  auto custom = custom_quic_endpoints_.find({local_id, peer_id});
  if (allow_discovery && custom == custom_quic_endpoints_.end()) {
    get_peer_node(local_id, peer_id, promise.wrap([](AdnlNode node) { return node.addr_list().get_quic_address(); }));
    return;
  }
  if (!local_ids_.contains(local_id)) {
    promise.set_error(td::Status::Error("unknown local id"));
    return;
  }
  // Isolated and explicitly configured paths never use cached peers, config static nodes or DHT.
  if (auto it = static_nodes_.find(peer_id); it != static_nodes_.end()) {
    auto endpoint = it->second.addr_list().get_quic_address();
    if (endpoint.is_ok() && AdnlAddressList::is_valid_ipv4_endpoint(endpoint.ok())) {
      promise.set_value(endpoint.move_as_ok());
      return;
    }
  }
  if (custom != custom_quic_endpoints_.end()) {
    promise.set_value(td::IPAddress{custom->second});
    return;
  }
  promise.set_error(td::Status::Error(ErrorCode::notready, "peer has no registry or configured QUIC endpoint"));
}

void AdnlPeerTableImpl::get_cached_peer_node(AdnlNodeIdShort local_id, AdnlNodeIdShort peer_id,
                                             td::Promise<AdnlNode> promise) {
  if (auto *pair = get_peer_pair_if_exists(peer_id, local_id)) {
    td::actor::send_closure(pair->actor, &AdnlPeerPair::get_peer_node, /* cached_only = */ true, std::move(promise));
  } else {
    promise.set_error(td::Status::Error(ErrorCode::notready));
  }
}

void AdnlPeerTableImpl::register_channel(AdnlChannelIdShort id, AdnlNodeIdShort local_id,
                                         td::actor::ActorId<AdnlChannel> channel) {
  auto it = local_ids_.find(local_id);
  auto cat = (it != local_ids_.end()) ? it->second.cat : 255;
  channels_.emplace(id, std::make_pair(channel, cat));
}

void AdnlPeerTableImpl::unregister_channel(AdnlChannelIdShort id) {
  channels_.erase(id);
}

void AdnlPeerTableImpl::start_up() {
}

void AdnlPeerTableImpl::write_new_addr_list_to_db(AdnlNodeIdShort local_id, AdnlNodeIdShort peer_id, AdnlDbItem node,
                                                  td::Promise<td::Unit> promise) {
  if (db_.empty()) {
    promise.set_value(td::Unit());
    return;
  }
  td::actor::send_closure(db_, &AdnlDb::update, local_id, peer_id, std::move(node), std::move(promise));
}

void AdnlPeerTableImpl::get_addr_list_from_db(AdnlNodeIdShort local_id, AdnlNodeIdShort peer_id,
                                              td::Promise<AdnlDbItem> promise) {
  if (db_.empty()) {
    promise.set_error(td::Status::Error(ErrorCode::notready, "db not inited"));
    return;
  }
  td::actor::send_closure(db_, &AdnlDb::get, local_id, peer_id, std::move(promise));
}

AdnlPeerTableImpl::AdnlPeerTableImpl(std::string db_root, td::actor::ActorId<keyring::Keyring> keyring) {
  keyring_ = keyring;
  if (!db_root.empty()) {
    db_ = AdnlDb::create(db_root + "/adnl");
  }
}

void AdnlPeerTableImpl::deliver(AdnlNodeIdShort src, AdnlNodeIdShort dst, td::BufferSlice data) {
  deliver_ex(src, dst, std::move(data), [](td::Result<td::Unit>) {});
}
void AdnlPeerTableImpl::deliver_ex(AdnlNodeIdShort src, AdnlNodeIdShort dst, td::BufferSlice data,
                                   td::Promise<td::Unit> promise) {
  auto it = local_ids_.find(dst);
  if (it != local_ids_.end()) {
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::deliver_ex, src, std::move(data), std::move(promise));
  } else {
    promise.set_error(td::Status::Error(ErrorCode::notready, "cannot deliver: unknown DST"));
  }
}
void AdnlPeerTableImpl::deliver_query(AdnlNodeIdShort src, AdnlNodeIdShort dst, td::BufferSlice data,
                                      td::Promise<td::BufferSlice> promise) {
  auto it = local_ids_.find(dst);
  if (it != local_ids_.end()) {
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::deliver_query, src, std::move(data), std::move(promise));
  } else {
    LOG(WARNING) << "deliver query: unknown dst " << dst;
    promise.set_error(td::Status::Error(ErrorCode::notready, "cannot deliver: unknown DST"));
  }
}

td::actor::Task<> AdnlPeerTableImpl::collect(metrics::Context ctx) {
  // Drain every peer-pair's inbound app-traffic delta into metrics_.app first (synchronous loop — the
  // maps are never mutated across a suspension), then wait for all the round-trips to land. A
  // peer-pair that dies mid-drain has already drained via its tear_down, so a failed ask is harmless.
  std::vector<td::actor::StartedTask<td::Unit>> drains;
  for (const auto &[peer_id, info] : peers_) {
    for (const auto &[local_id, pp] : info.peers) {
      drains.push_back(td::actor::ask(pp.actor.get(), &AdnlPeerPair::collect_metrics));
    }
  }
  co_await td::actor::all_wrap(std::move(drains));

  // Peers may have come and gone during the drain, so all five gauges are sampled here, after it.
  td::uint64 peer_pairs = 0;
  for (const auto &[peer_id, info] : peers_) {
    peer_pairs += info.peers.size();
  }
  metrics_.transport.local_ids.set(local_ids_.size());
  metrics_.transport.peers.set(peers_.size());
  metrics_.transport.peer_pairs.set(peer_pairs);
  metrics_.transport.channels.set(channels_.size());
  metrics_.transport.static_nodes.set(config_static_nodes_.size() + static_nodes_.size());
  ctx.with_name("adnl").collect(metrics_);
  co_return {};
}

void AdnlPeerTableImpl::absorb_metrics(AdnlPeerPairMetrics delta, td::Promise<td::Unit> done) {
  metrics_.app += delta.app;
  metrics_.transport.dropped += delta.transport_dropped;
  done.set_value(td::Unit());
}

void AdnlPeerTableImpl::decrypt_message(AdnlNodeIdShort dst, td::BufferSlice data,
                                        td::Promise<td::BufferSlice> promise) {
  auto it = local_ids_.find(dst);
  if (it != local_ids_.end()) {
    td::actor::send_closure(it->second.local_id, &AdnlLocalId::decrypt_message, std::move(data), std::move(promise));
  } else {
    LOG(WARNING) << "decrypt message: unknown dst " << dst;
    promise.set_error(td::Status::Error(ErrorCode::notready, "cannot decrypt: unknown DST"));
  }
}

void AdnlPeerTableImpl::create_ext_server(std::vector<AdnlNodeIdShort> ids, std::vector<td::uint16> ports,
                                          td::Promise<td::actor::ActorOwn<AdnlExtServer>> promise) {
  AdnlExtServerCreator::create(actor_id(this), std::move(ids), std::move(ports), std::move(promise));
}

void AdnlPeerTableImpl::create_tunnel(AdnlNodeIdShort dst, td::uint32 size,
                                      td::Promise<std::pair<td::actor::ActorOwn<AdnlTunnel>, AdnlAddress>> promise) {
}

void AdnlPeerTableImpl::get_conn_ip_str(AdnlNodeIdShort l_id, AdnlNodeIdShort p_id, td::Promise<td::string> promise) {
  auto it = peers_.find(p_id);
  if (it == peers_.end()) {
    promise.set_value("undefined");
    return;
  }
  auto it2 = it->second.peers.find(l_id);
  if (it2 == it->second.peers.end()) {
    promise.set_value("undefined");
    return;
  }
  td::actor::send_closure(it2->second.actor, &AdnlPeerPair::get_conn_ip_str, std::move(promise));
}

void AdnlPeerTableImpl::get_stats_peer(AdnlNodeIdShort peer_id, AdnlPeerTableImpl::PeerInfo &peer_info, bool all,
                                       td::Promise<std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>>> promise) {
  class Cb : public td::actor::Actor {
   public:
    explicit Cb(td::Promise<std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>>> promise)
        : promise_(std::move(promise)) {
    }

    void got_peer_pair_stats(tl_object_ptr<ton_api::adnl_stats_peerPair> peer_pair) {
      if (peer_pair) {
        result_.push_back(std::move(peer_pair));
      }
      dec_pending();
    }

    void inc_pending() {
      ++pending_;
    }

    void dec_pending() {
      CHECK(pending_ > 0);
      --pending_;
      if (pending_ == 0) {
        promise_.set_result(std::move(result_));
        stop();
      }
    }

   private:
    td::Promise<std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>>> promise_;
    size_t pending_ = 1;
    std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>> result_;
  };
  auto callback = td::actor::create_actor<Cb>("adnlpeerstats", std::move(promise)).release();

  for (auto &[local_id, peer_pair] : peer_info.peers) {
    td::actor::send_closure(callback, &Cb::inc_pending);
    td::actor::send_closure(
        peer_pair.actor, &AdnlPeerPair::get_stats, all,
        [local_id = local_id, peer_id = peer_id, callback](td::Result<tl_object_ptr<ton_api::adnl_stats_peerPair>> R) {
          if (R.is_error()) {
            VLOG(adnl, INFO) << "failed to get stats for peer pair " << peer_id << "->" << local_id << " : "
                             << R.move_as_error();
            td::actor::send_closure(callback, &Cb::dec_pending);
          } else {
            td::actor::send_closure(callback, &Cb::got_peer_pair_stats, R.move_as_ok());
          }
        });
  }
  td::actor::send_closure(callback, &Cb::dec_pending);
}

void AdnlPeerTableImpl::get_stats(bool all, td::Promise<tl_object_ptr<ton_api::adnl_stats>> promise) {
  class Cb : public td::actor::Actor {
   public:
    explicit Cb(td::Promise<tl_object_ptr<ton_api::adnl_stats>> promise) : promise_(std::move(promise)) {
    }

    void got_local_id_stats(tl_object_ptr<ton_api::adnl_stats_localId> local_id) {
      auto &local_id_stats = local_id_stats_[local_id->short_id_];
      if (local_id_stats) {
        local_id->peers_ = std::move(local_id_stats->peers_);
      }
      local_id_stats = std::move(local_id);
      dec_pending();
    }

    void got_peer_stats(std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>> peer_pairs) {
      for (auto &peer_pair : peer_pairs) {
        auto &local_id_stats = local_id_stats_[peer_pair->local_id_];
        if (local_id_stats == nullptr) {
          local_id_stats = create_tl_object<ton_api::adnl_stats_localId>();
          local_id_stats->short_id_ = peer_pair->local_id_;
        }
        local_id_stats->peers_.push_back(std::move(peer_pair));
      }
      dec_pending();
    }

    void inc_pending() {
      ++pending_;
    }

    void dec_pending() {
      CHECK(pending_ > 0);
      --pending_;
      if (pending_ == 0) {
        auto stats = create_tl_object<ton_api::adnl_stats>();
        stats->timestamp_ = td::Clocks::system();
        for (auto &[id, local_id_stats] : local_id_stats_) {
          stats->local_ids_.push_back(std::move(local_id_stats));
        }
        promise_.set_result(std::move(stats));
        stop();
      }
    }

   private:
    td::Promise<tl_object_ptr<ton_api::adnl_stats>> promise_;
    size_t pending_ = 1;

    std::map<td::Bits256, tl_object_ptr<ton_api::adnl_stats_localId>> local_id_stats_;
  };
  auto callback = td::actor::create_actor<Cb>("adnlstats", std::move(promise)).release();

  for (auto &[id, local_id] : local_ids_) {
    td::actor::send_closure(callback, &Cb::inc_pending);
    td::actor::send_closure(local_id.local_id, &AdnlLocalId::get_stats, all,
                            [id = id, callback](td::Result<tl_object_ptr<ton_api::adnl_stats_localId>> R) {
                              if (R.is_error()) {
                                VLOG(adnl, INFO)
                                    << "failed to get stats for local id " << id << " : " << R.move_as_error();
                                td::actor::send_closure(callback, &Cb::dec_pending);
                              } else {
                                td::actor::send_closure(callback, &Cb::got_local_id_stats, R.move_as_ok());
                              }
                            });
  }
  for (auto &[id, peer] : peers_) {
    td::actor::send_closure(callback, &Cb::inc_pending);
    get_stats_peer(id, peer, all,
                   [id = id, callback](td::Result<std::vector<tl_object_ptr<ton_api::adnl_stats_peerPair>>> R) {
                     if (R.is_error()) {
                       VLOG(adnl, INFO) << "failed to get stats for peer " << id << " : " << R.move_as_error();
                       td::actor::send_closure(callback, &Cb::dec_pending);
                     } else {
                       td::actor::send_closure(callback, &Cb::got_peer_stats, R.move_as_ok());
                     }
                   });
  }
  td::actor::send_closure(callback, &Cb::dec_pending);
}

void AdnlPeerTableImpl::set_peer_pair_idle(AdnlNodeIdShort l_id, AdnlNodeIdShort p_id, bool value) {
  if (PeerPair *peer_pair = get_peer_pair_if_exists(p_id, l_id)) {
    set_peer_pair_idle(l_id, p_id, *peer_pair, value);
  }
}

void AdnlPeerTableImpl::set_peer_pair_idle(AdnlNodeIdShort l_id, AdnlNodeIdShort p_id, PeerPair &peer_pair,
                                           bool value) {
  if (peer_pair.idle == value) {
    return;
  }
  auto l_it = local_ids_.find(l_id);
  if (l_it == local_ids_.end()) {
    return;
  }
  LocalIdInfo &local_id = l_it->second;
  if (peer_pair.marked_idle_at) {
    local_id.peers_gc_order.erase({peer_pair.marked_idle_at, p_id});
  }
  peer_pair.idle = value;
  peer_pair.marked_idle_at = (value ? td::Timestamp::now() : td::Timestamp::never());
  if (peer_pair.marked_idle_at && !local_id.protected_peers.contains(p_id)) {
    local_id.peers_gc_order.insert({peer_pair.marked_idle_at, p_id});
  }

  if (value) {
    gc_peer_pairs(l_id, local_id);
  }
}

void AdnlPeerTableImpl::gc_peer_pairs(AdnlNodeIdShort local_id, LocalIdInfo &local_id_info) {
  while (local_id_info.peers_gc_order.size() > MAX_IDLE_PEER_PAIRS) {
    auto it = local_id_info.peers_gc_order.begin();
    AdnlNodeIdShort gc_peer_id = it->second;
    VLOG(adnl, INFO) << "Removing idle peer pair l_id=" << local_id << " p_id=" << gc_peer_id;
    peers_[gc_peer_id].peers.erase(local_id);
    if (peers_[gc_peer_id].peers.empty()) {
      // FIXME: if PeerInfo is empty from the start, it won't be erased ever
      peers_.erase(gc_peer_id);
    }
    local_id_info.peers_gc_order.erase(it);
  }
}

void AdnlPeerTableImpl::add_protected_peers(AdnlNodeIdShort local_id, std::vector<AdnlNodeIdShort> peer_ids) {
  auto it = local_ids_.find(local_id);
  LOG_CHECK(it != local_ids_.end()) << local_id;
  LocalIdInfo &local_id_info = it->second;
  for (const AdnlNodeIdShort &peer_id : peer_ids) {
    if (local_id_info.protected_peers[peer_id]++ == 0) {
      if (PeerPair *peer_pair = get_peer_pair_if_exists(peer_id, local_id)) {
        if (peer_pair->marked_idle_at) {
          local_id_info.peers_gc_order.erase({peer_pair->marked_idle_at, peer_id});
        }
      }
    }
  }
}

void AdnlPeerTableImpl::remove_protected_peers(AdnlNodeIdShort local_id, std::vector<AdnlNodeIdShort> peer_ids) {
  auto it = local_ids_.find(local_id);
  if (it == local_ids_.end()) {
    return;
  }
  LocalIdInfo &local_id_info = it->second;
  for (const AdnlNodeIdShort &peer_id : peer_ids) {
    auto it2 = local_id_info.protected_peers.find(peer_id);
    if (it2 != local_id_info.protected_peers.end() && --it2->second == 0) {
      local_id_info.protected_peers.erase(it2);
      if (PeerPair *peer_pair = get_peer_pair_if_exists(peer_id, local_id)) {
        if (peer_pair->marked_idle_at) {
          local_id_info.peers_gc_order.insert({peer_pair->marked_idle_at, peer_id});
        }
      }
    }
  }
  gc_peer_pairs(local_id, local_id_info);
}

}  // namespace adnl

}  // namespace ton
