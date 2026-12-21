#pragma once

#include <compare>
#include <cstdint>
#include <cstring>
#include <string>

#include "adnl/adnl-node-id.hpp"
#include "crypto/Ed25519.h"
#include "td/utils/Random.h"
#include "td/utils/SipHash.h"
#include "td/utils/Slice.h"
#include "td/utils/Status.h"
#include "td/utils/StringBuilder.h"
#include "td/utils/misc.h"
#include "td/utils/port/IPAddress.h"

namespace ton::quic {
using QuicStreamID = int64_t;

enum class StreamDirection : uint8_t {
  Bidirectional,
  Unidirectional,
};

// Relative to the endpoint emitting the event.
enum class StreamInitiator : uint8_t {
  Local,
  Peer,
};

struct StreamCloseEvent {
  QuicStreamID sid;
  StreamInitiator initiator;
  StreamDirection direction;
  // The stream completed without an application error such as RESET_STREAM or STOP_SENDING.
  bool clean;
};

struct ServerIdentity {
  [[nodiscard]] static std::string sni(adnl::AdnlNodeIdShort local_id) {
    auto hex = td::to_lower(local_id.bits256_value().to_hex());
    return hex.substr(0, 32) + "." + hex.substr(32) + ".adnl";
  }

  [[nodiscard]] std::string sni() const {
    return sni(local_id);
  }

  adnl::AdnlNodeIdShort local_id;
  td::Ed25519::PrivateKey key;
};

enum class CongestionControlAlgo {
  Cubic,  // default
  Reno,
  Bbr,
};

struct QuicConnectionId {
  static constexpr size_t MAX_SIZE = 20;

  bool empty() const {
    return datalen_ == 0;
  }
  td::Slice as_slice() const {
    return {data_, datalen_};
  }

  static td::Result<QuicConnectionId> from_raw(const td::uint8* data, size_t datalen) {
    if (datalen == 0) {
      return QuicConnectionId{};
    }
    if (datalen > MAX_SIZE) {
      return td::Status::Error("CID too large");
    }
    QuicConnectionId cid;
    cid.datalen_ = datalen;
    cid.as_mutable_slice().copy_from(td::Slice(data, datalen));
    return cid;
  }

  static QuicConnectionId random(size_t size = MAX_SIZE) {
    CHECK(size <= MAX_SIZE);
    QuicConnectionId cid;
    cid.datalen_ = size;
    td::Random::secure_bytes(cid.as_mutable_slice());
    return cid;
  }

  std::strong_ordering operator<=>(const QuicConnectionId& other) const {
    if (auto cmp = datalen_ <=> other.datalen_; cmp != 0) {
      return cmp;
    }
    int cmp = std::memcmp(data_, other.data_, datalen_);
    if (cmp < 0) {
      return std::strong_ordering::less;
    }
    if (cmp > 0) {
      return std::strong_ordering::greater;
    }
    return std::strong_ordering::equal;
  }

  bool operator==(const QuicConnectionId& other) const {
    return as_slice() == other.as_slice();
  }

  friend td::Slice table_hash_bytes(const QuicConnectionId& cid) {
    return cid.as_slice();
  }

 private:
  td::MutableSlice as_mutable_slice() {
    return {data_, datalen_};
  }

  size_t datalen_{};
  uint8_t data_[MAX_SIZE]{};

  friend struct QuicConnectionIdAccess;
};

struct UdpMessageBuffer {
  td::MutableSlice storage;
  td::IPAddress address;
  size_t gso_size{0};
};

inline td::StringBuilder& operator<<(td::StringBuilder& sb, const QuicConnectionId& cid) {
  return sb << td::hex_encode(cid.as_slice());
}

inline td::StringBuilder& operator<<(td::StringBuilder& sb, CongestionControlAlgo algo) {
  switch (algo) {
    case CongestionControlAlgo::Cubic:
      return sb << "cubic";
    case CongestionControlAlgo::Reno:
      return sb << "reno";
    case CongestionControlAlgo::Bbr:
      return sb << "bbr";
  }
  return sb << "unknown";
}

// Keyed: the ids we store are our own random ones, but a lookup key comes straight off the wire, and
// an unkeyed hash there is a bucket-flooding DoS. Found by ADL, so every hash table of connection
// ids gets it without naming a hasher -- there is no way to end up with the unkeyed default.
template <class H>
H AbslHashValue(H state, const QuicConnectionId& cid) {
  return H::combine(std::move(state), td::sip_hash13(cid.as_slice()));
}

}  // namespace ton::quic
