#pragma once

#include <list>
#include <string>
#include <utility>

#include "adnl/adnl-peer-table.h"
#include "adnl/adnl-sender-ex.h"
#include "keyring/keyring.h"
#include "metrics/collectors.h"
#include "metrics/well-known.h"
#include "td/actor/coro_task.h"
#include "td/utils/HashMap.h"
#include "td/utils/Heap.h"
#include "td/utils/Timer.h"

#include "quic-server.h"

namespace ton::quic {

class QuicSender : public adnl::AdnlSenderEx {
 public:
  using AdnlPath = std::pair<adnl::AdnlNodeIdShort, adnl::AdnlNodeIdShort>;

  explicit QuicSender(td::actor::ActorId<adnl::AdnlPeerTable> adnl, td::actor::ActorId<keyring::Keyring> keyring,
                      QuicServer::Options options = {}, FloodLimits flood_limits = {});
  ~QuicSender() override = default;

  void send_message(adnl::AdnlNodeIdShort src, adnl::AdnlNodeIdShort dst, td::BufferSlice data) override;
  void send_query(adnl::AdnlNodeIdShort src, adnl::AdnlNodeIdShort dst, std::string name,
                  td::Promise<td::BufferSlice> promise, td::Timestamp timeout, td::BufferSlice data) override;
  void send_query_ex(adnl::AdnlNodeIdShort src, adnl::AdnlNodeIdShort dst, std::string name,
                     td::Promise<td::BufferSlice> promise, td::Timestamp timeout, td::BufferSlice data,
                     td::uint64 max_answer_size) override;
  void get_conn_ip_str(adnl::AdnlNodeIdShort l_id, adnl::AdnlNodeIdShort p_id,
                       td::Promise<td::string> promise) override;
  void get_known_peer_ip_str(adnl::AdnlNodeIdShort local_id, adnl::AdnlNodeIdShort peer_id,
                             td::Promise<td::string> promise) override;

  void set_quic_options(QuicServer::Options options);
  void set_transport_isolation(bool isolated, QuicServer::IpAllowlist ips);
  void set_custom_overlay_ips(QuicServer::IpAllowlist ips) override;
  // Emergency lever: shed all untrusted connections and refuse new ones; trusted peers keep working.
  void set_reserved_only(bool reserved_only);
  void add_id(adnl::AdnlNodeIdShort local_id) override;
  td::actor::Task<> add_id_and_wait(adnl::AdnlNodeIdShort local_id);
  void log_stats(std::string reason = "stats");

  td::actor::Task<> collect(metrics::Context ctx);

  // True while a connection to peer_id (either direction) is still held. Per-peer presence, which
  // the metrics path deliberately does not expose — it reports aggregates, not a per-peer table.
  td::actor::Task<bool> has_peer_connection(adnl::AdnlNodeIdShort peer_id);

 protected:
  void on_mtu_updated(td::optional<adnl::AdnlNodeIdShort> local_id,
                      td::optional<adnl::AdnlNodeIdShort> peer_id) override;

 private:
  friend struct QuicSenderTest;

  struct Waiter : td::HeapNode {
    using Queue = std::list<Waiter>;

    Waiter(Queue& queue, td::Promise<td::Unit> promise) : queue(queue), promise(std::move(promise)) {
    }

    Queue& queue;
    Queue::iterator position;
    td::Promise<td::Unit> promise;
  };

  struct Connection {
    struct PendingQuery {
      td::Promise<td::BufferSlice> promise;
      Trust trust;
    };

    // An outbound message awaiting transport acknowledgement on a uni stream or the legacy empty
    // receipt on a bidi stream.
    struct PendingMessage {
      td::int32 magic;
      td::Timer timer;
      Trust trust;
    };

    bool init_started = false;
    bool is_ready = false;
    bool is_outbound = false;
    Trust trust = Trust::untrusted;
    QuicConnectionId cid{};
    AdnlPath path{};
    td::actor::ActorId<QuicServer> server;
    // Live callers only; overflow evicts the oldest.
    static constexpr size_t MAX_WAITERS = 1024;
    Waiter::Queue waiting_ready;
    std::optional<td::Status> init_error{};
    std::unordered_map<QuicStreamID, PendingQuery> responses{};
    std::unordered_map<QuicStreamID, PendingMessage> messages{};

    ~Connection();
  };
  class ServerCallback;

  td::actor::ActorId<adnl::AdnlPeerTable> adnl_;
  td::actor::ActorId<keyring::Keyring> keyring_;
  QuicServer::Options server_options_;
  QuicServer::IpAllowlist registry_ips_;
  QuicServer::IpAllowlist custom_ips_;
  void update_ip_allowlist(bool isolated);
  FloodLimits flood_limits_;
  bool reserved_only_ = false;  // emergency mode: keep only trusted/outbound connections

  metrics::Labeled<PeerMetrics, Trust> peer_metrics_;

  std::map<AdnlPath, std::shared_ptr<Connection>> outbound_;
  std::map<AdnlPath, std::shared_ptr<Connection>> inbound_;
  td::HashMap<QuicConnectionId, std::shared_ptr<Connection>> by_cid_;
  // Destroy raw heap pointers before their owning connections.
  td::KHeap<td::Timestamp> waiter_timeouts_;

  // Per-peer dial backoff: after a dial that was attempted and closed before becoming ready, we refuse
  // to re-dial before the backoff window elapses (failures before a connection exists do not count);
  // while backed off, queries fail fast (not queued to wait it out) and a completed handshake with
  // the peer in either direction clears it. See DialBackoff in quic-flood-guard.h.
  DialBackoff<AdnlPath> dial_backoff_{flood_limits_.dial_backoff_initial, flood_limits_.dial_backoff_max};

  std::map<int, td::actor::ActorOwn<QuicServer>> servers_by_port_;
  std::map<int, ServerStats> last_server_stats_;
  std::map<adnl::AdnlNodeIdShort, td::actor::ActorId<QuicServer>> servers_by_id_;
  std::map<adnl::AdnlNodeIdShort, td::Ed25519::PrivateKey> local_keys_;

  void start_up() override;
  void alarm() override;  // caller deadlines and periodic DialBackoff GC
  static constexpr double kDialBackoffGcPeriod = 60.0;
  td::Timestamp next_dial_backoff_gc_ = td::Timestamp::never();

  td::actor::Task<td::Unit> send_message_coro(adnl::AdnlNodeIdShort src, adnl::AdnlNodeIdShort dst,
                                              td::BufferSlice data);
  td::actor::Task<td::Unit> send_message_coro_inner(std::shared_ptr<Connection> connection, td::BufferSlice data,
                                                    td::int32 magic, Trust trust);
  td::actor::Task<td::BufferSlice> send_query_coro(adnl::AdnlNodeIdShort src, adnl::AdnlNodeIdShort dst,
                                                   std::string name, td::Timestamp timeout, td::BufferSlice data,
                                                   std::optional<td::uint64> limit);
  // Takes a ready connection: the round-trip timer is already running by the time it is entered.
  td::actor::Task<td::BufferSlice> send_query_coro_inner(std::shared_ptr<Connection> conn, StreamOptions options,
                                                         td::BufferSlice data, Trust trust);
  td::actor::Task<> add_local_id_coro(adnl::AdnlNodeIdShort local_id);

  std::shared_ptr<Connection> get_or_create_connection(AdnlPath path);
  td::actor::Task<std::shared_ptr<Connection>> wait_connection_ready(std::shared_ptr<Connection> connection,
                                                                     td::Timestamp timeout = {});
  td::Promise<td::Unit> take_waiter(Waiter& waiter);
  void update_waiter_alarm();
  td::actor::Task<td::Unit> init_connection(AdnlPath path, std::shared_ptr<Connection> connection);
  td::actor::Task<td::Unit> init_connection_inner(AdnlPath path, std::shared_ptr<Connection> conn);
  void finish_connection_init(const std::shared_ptr<Connection>& connection, td::Result<td::Unit> result);

  // `reject_reason` classifies the failure for QuicServer's transport_dropped counter; it is
  // meaningless when the call succeeds.
  td::Result<td::Unit> on_connected_inner(td::actor::ActorId<QuicServer> server, QuicConnectionId cid,
                                          adnl::AdnlNodeIdShort local_id, adnl::AdnlNodeIdShort peer_id,
                                          bool is_outbound, std::shared_ptr<Connection>& connection,
                                          metrics::Reason& reject_reason);

  void on_connected(td::actor::ActorId<QuicServer> server, QuicConnectionId cid, adnl::AdnlNodeIdShort local_id,
                    adnl::AdnlNodeIdShort peer_id, bool is_outbound, QuicServer::PeerMtuInfo peer_info);
  void invalid_message(std::shared_ptr<Connection> connection, QuicStreamID stream_id, td::Slice data);
  void on_stream_complete_inbound(std::shared_ptr<Connection> connection, QuicStreamID stream_id,
                                  td::Result<td::BufferSlice> r_data);
  void on_stream_complete_outbound(std::shared_ptr<Connection> connection, QuicStreamID stream_id,
                                   td::Result<td::BufferSlice> r_data);
  void on_stream_complete(td::actor::ActorId<QuicServer> server, QuicConnectionId cid, QuicStreamID stream_id,
                          td::Result<td::BufferSlice> data);
  void return_peer_uni_stream_credit(td::actor::ActorId<QuicServer> server, QuicConnectionId cid);
  void on_local_uni_stream_closed(QuicConnectionId cid, QuicStreamID sid, bool clean);
  void on_local_bidi_stream_closed(QuicConnectionId cid, QuicStreamID sid);
  void on_closed(QuicConnectionId cid);

  void on_request(std::shared_ptr<Connection> connection, QuicStreamID stream_id, ton_api::quic_query& query);
  void on_request(std::shared_ptr<Connection> connection, QuicStreamID stream_id, ton_api::quic_message& message);
  td::actor::Task<> on_inbound_message(std::shared_ptr<Connection> connection, QuicStreamID stream_id,
                                       td::BufferSlice data);
  td::actor::Task<> on_inbound_query(std::shared_ptr<Connection> connection, QuicStreamID stream_id,
                                     td::BufferSlice query);
  // Closes an outbound message's confirmation entry, if the stream carried one.
  void record_message_confirmation(Connection& connection, QuicStreamID stream_id, bool ok);

  Trust peer_trust(const AdnlPath& path);
};

}  // namespace ton::quic
