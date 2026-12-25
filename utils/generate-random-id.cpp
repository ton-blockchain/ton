/*
    This file is part of TON Blockchain source code.

    TON Blockchain is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public License
    as published by the Free Software Foundation; either version 2
    of the License, or (at your option) any later version.

    TON Blockchain is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with TON Blockchain.  If not, see <http://www.gnu.org/licenses/>.

    In addition, as a special exception, the copyright holders give permission
    to link the code of portions of this program with the OpenSSL library.
    You must obey the GNU General Public License in all respects for all
    of the code used other than OpenSSL. If you modify file(s) with this
    exception, you may extend this exception to your version of the file(s),
    but you are not obligated to do so. If you do not wish to do so, delete this
    exception statement from your version. If you delete this exception statement
    from all source files in the program, then also delete it here.

    Copyright 2017-2020 Telegram Systems LLP
*/
#include <iomanip>
#include <iostream>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <string>

#include "adnl/utils.hpp"
#include "auto/tl/ton_api.h"
#include "auto/tl/ton_api_json.h"
#include "dht/dht-node.hpp"
#include "keys/encryptor.h"
#include "td/utils/OptionParser.h"
#include "td/utils/Random.h"
#include "td/utils/ScopeGuard.h"
#include "td/utils/crypto.h"
#include "td/utils/filesystem.h"
#include "td/utils/misc.h"
#include "td/utils/port/FileFd.h"
#include "td/utils/port/Stat.h"
#include "tl/tl_json.h"

#include "git.h"

namespace {

constexpr size_t ml_dsa_44_seed_size = 32;
constexpr size_t slh_dsa_sha2_192s_seed_size = 72;
constexpr size_t pq_seeds_size = ml_dsa_44_seed_size + slh_dsa_sha2_192s_seed_size;
constexpr size_t max_pq_public_key_size = 1312;

td::Result<std::string> pq_public_key_sha512(const char *algorithm, td::MutableSlice seed) {
  OSSL_PARAM params[] = {OSSL_PARAM_construct_octet_string("seed", seed.data(), seed.size()),
                         OSSL_PARAM_construct_end()};
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(nullptr, algorithm, nullptr);
  SCOPE_EXIT {
    EVP_PKEY_CTX_free(ctx);
  };
  EVP_PKEY *key = nullptr;
  SCOPE_EXIT {
    EVP_PKEY_free(key);
  };
  unsigned char public_key[max_pq_public_key_size];
  size_t size = sizeof(public_key);
  if (!ctx || EVP_PKEY_keygen_init(ctx) != 1 || EVP_PKEY_CTX_set_params(ctx, params) != 1 ||
      EVP_PKEY_generate(ctx, &key) != 1 || EVP_PKEY_get_raw_public_key(key, public_key, &size) != 1) {
    return td::Status::Error(PSLICE() << "failed to derive " << algorithm << " public key");
  }
  return td::hex_encode(td::sha512(td::Slice(public_key, size)));
}

// The file holds the ML-DSA-44 seed followed by the SLH-DSA-SHA2-192s seed (SK.seed || SK.prf || PK.seed)
td::Result<td::SecureString> load_or_generate_pq_seeds(td::CSlice path) {
  if (td::stat(path).is_error()) {
    td::SecureString seeds(pq_seeds_size);
    td::Random::secure_bytes(seeds.as_mutable_slice());
    TRY_RESULT_PREFIX(file, td::FileFd::open(path, td::FileFd::Write | td::FileFd::CreateNew),
                      "failed to create post-quantum seeds: ");
    TRY_STATUS_PREFIX(file.write_all(seeds.as_slice()), "failed to write post-quantum seeds: ");
    TRY_STATUS_PREFIX(file.sync(), "failed to write post-quantum seeds: ");
    return std::move(seeds);
  }
  TRY_RESULT_PREFIX(seeds, td::read_file_secure(path, pq_seeds_size + 1), "failed to read post-quantum seeds: ");
  if (seeds.size() != pq_seeds_size) {
    return td::Status::Error(PSLICE() << "post-quantum seeds must be exactly " << pq_seeds_size << " bytes");
  }
  return std::move(seeds);
}

td::Status print_pq_public_key_hashes(td::CSlice path) {
  TRY_RESULT(seeds, load_or_generate_pq_seeds(path));
  auto data = seeds.as_mutable_slice();
  TRY_RESULT(ml_dsa_hash, pq_public_key_sha512("ML-DSA-44", data.substr(0, ml_dsa_44_seed_size)));
  TRY_RESULT(slh_dsa_hash, pq_public_key_sha512("SLH-DSA-SHA2-192s", data.substr(ml_dsa_44_seed_size)));
  std::cout << ml_dsa_hash << "\n" << slh_dsa_hash << std::endl;
  return td::Status::OK();
}

}  // namespace

int main(int argc, char *argv[]) {
  ton::PrivateKey pk;
  td::optional<ton::adnl::AdnlAddressList> addr_list;
  td::optional<td::int32> network_id_opt;

  td::OptionParser p;
  p.set_description("generate random id");

  std::string mode = "";

  std::string name = "id_ton";

  p.add_option('m', "mode", "sets mode (one of id/adnl/dht/keys/adnlid/pq)", [&](td::Slice key) { mode = key.str(); });
  p.add_option('h', "help", "prints this help", [&]() {
    char b[10240];
    td::StringBuilder sb(td::MutableSlice{b, 10000});
    sb << p;
    std::cout << sb.as_cslice().c_str();
    std::exit(2);
  });
  p.add_option('V', "version", "shows generate-random-id build information", [&]() {
    std::cout << "generate-random-id build information: [ Commit: " << GitMetadata::CommitSHA1()
              << ", Date: " << GitMetadata::CommitDate() << "]\n";
    std::exit(0);
  });
  p.add_option('n', "name", "path to save private keys to (mode pq keeps an existing file and uses its seeds)",
               [&](td::Slice arg) { name = arg.str(); });
  p.add_checked_option('k', "key", "path to private key to import", [&](td::Slice key) {
    if (!pk.empty()) {
      return td::Status::Error("duplicate '-k' option");
    }

    TRY_RESULT_PREFIX(data, td::read_file_secure(key.str()), "failed to read private key: ");
    TRY_RESULT_PREFIX_ASSIGN(pk, ton::PrivateKey::import(data.as_slice()), "failed to import private key: ");
    return td::Status::OK();
  });
  p.add_checked_option('a', "addr-list", "addr list to sign", [&](td::Slice key) {
    if (addr_list) {
      return td::Status::Error("duplicate '-a' option");
    }

    td::BufferSlice bs(key);
    TRY_RESULT_PREFIX(as_json_value, td::json_decode(bs.as_slice()), "bad addr list JSON: ");
    ton::tl_object_ptr<ton::ton_api::adnl_addressList> addr_list_tl;
    TRY_STATUS_PREFIX(td::from_json(addr_list_tl, std::move(as_json_value)), "bad addr list TL: ");
    TRY_RESULT_PREFIX_ASSIGN(addr_list, ton::adnl::AdnlAddressList::create(addr_list_tl), "bad addr list: ");
    return td::Status::OK();
  });
  p.add_checked_option('f', "path to file with addr-list", "addr list to sign", [&](td::Slice key) {
    if (addr_list) {
      return td::Status::Error("duplicate '-f' option");
    }

    td::BufferSlice bs(key);
    TRY_RESULT_PREFIX(data, td::read_file(key.str()), "failed to read addr-list: ");
    TRY_RESULT_PREFIX(as_json_value, td::json_decode(data.as_slice()), "bad addr list JSON: ");
    ton::tl_object_ptr<ton::ton_api::adnl_addressList> addr_list_tl;
    TRY_STATUS_PREFIX(td::from_json(addr_list_tl, std::move(as_json_value)), "bad addr list TL: ");
    TRY_RESULT_PREFIX_ASSIGN(addr_list, ton::adnl::AdnlAddressList::create(addr_list_tl), "bad addr list: ");
    return td::Status::OK();
  });
  p.add_checked_option('i', "network-id", "dht network id (default: -1)", [&](td::Slice key) {
    if (network_id_opt) {
      return td::Status::Error("duplicate '-i' option");
    }
    TRY_RESULT_PREFIX_ASSIGN(network_id_opt, td::to_integer_safe<td::int32>(key), "bad network id: ");
    return td::Status::OK();
  });

  auto S = p.run(argc, argv);

  if (S.is_error()) {
    std::cerr << S.move_as_error().message().str() << std::endl;
    return 2;
  }

  if (mode.size() == 0) {
    std::cerr << "'--mode' option missing" << std::endl;
    return 2;
  }

  if (pk.empty()) {
    pk = ton::privkeys::Ed25519::random();
  }

  auto pub_key = pk.compute_public_key();
  auto short_key = pub_key.compute_short_id();

  if (mode == "id") {
    std::string v;
    v = td::json_encode<std::string>(td::ToJson(pk.tl()));
    std::cout << v << std::endl;
    v = td::json_encode<std::string>(td::ToJson(pub_key.tl()));
    std::cout << v << std::endl;
    v = td::json_encode<std::string>(td::ToJson(ton::adnl::AdnlNodeIdShort{short_key}.tl()));
    std::cout << v << std::endl;
  } else if (mode == "adnl") {
    if (!addr_list) {
      std::cerr << "'-a' option missing" << std::endl;
      return 2;
    }
    auto x = ton::create_tl_object<ton::ton_api::adnl_node>(pub_key.tl(), addr_list.value().tl());
    auto e = pk.create_decryptor().move_as_ok();
    auto r = e->sign(ton::serialize_tl_object(x, true).as_slice()).move_as_ok();

    auto v = td::json_encode<std::string>(td::ToJson(x));
    std::cout << v << std::endl;
  } else if (mode == "dht") {
    if (!addr_list) {
      std::cerr << "'-a' option missing" << std::endl;
      return 2;
    }
    td::int32 network_id = network_id_opt ? network_id_opt.value() : -1;
    td::BufferSlice to_sign = ton::serialize_tl_object(
        ton::dht::DhtNode{ton::adnl::AdnlNodeIdFull{pub_key}, addr_list.value(), -1, network_id, td::BufferSlice{}}
            .tl(),
        true);
    auto e = pk.create_decryptor().move_as_ok();
    auto signature = e->sign(to_sign.as_slice()).move_as_ok();
    auto node =
        ton::dht::DhtNode{ton::adnl::AdnlNodeIdFull{pub_key}, addr_list.value(), -1, network_id, std::move(signature)};

    auto v = td::json_encode<std::string>(td::ToJson(node.tl()));
    std::cout << v << "\n";
  } else if (mode == "keys") {
    td::write_file(name, pk.export_as_slice()).ensure();
    td::write_file(name + ".pub", pub_key.export_as_slice().as_slice()).ensure();

    std::cout << short_key.bits256_value().to_hex() << " " << td::base64_encode(short_key.as_slice()) << std::endl;
  } else if (mode == "adnlid") {
    auto n = pk.compute_short_id();
    name = n.bits256_value().to_hex();
    td::write_file(name, pk.export_as_slice()).ensure();

    std::cout << name << " " << ton::adnl::AdnlNodeIdShort{n}.serialize() << std::endl;
  } else if (mode == "pq") {
    auto status = print_pq_public_key_hashes(name);
    if (status.is_error()) {
      std::cerr << status.message().str() << std::endl;
      return 2;
    }
  } else {
    std::cerr << "unknown mode " << mode;
    return 2;
  }
  return 0;
}
