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
*/
#include <memory>
#include <openssl/err.h>
#include <openssl/evp.h>

#include "openssl/mldsa.h"
#include "td/utils/logging.h"

#if !defined(EVP_PKEY_ML_DSA_44) || defined(OPENSSL_NO_ML_DSA)
#error "TVM requires OpenSSL 3.5 or later with ML-DSA enabled"
#endif

namespace td::mldsa44 {
namespace {

auto init_verifier(const PublicKey &public_key) {
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
      EVP_PKEY_new_raw_public_key_ex(nullptr, "ML-DSA-44", nullptr, public_key.data(), public_key.size()),
      EVP_PKEY_free);
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  // Pure ML-DSA (FIPS 204), default empty context, no prehash.
  if (!key || !ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1) {
    ctx.reset();
  }
  return ctx;
}

}  // namespace

bool is_available() {
  // Exercise both key import and signature provider selection once, before running contracts.
  static const bool available = init_verifier(PublicKey{}) != nullptr;
  return available;
}

bool verify(Slice message, const Signature &signature, const PublicKey &public_key) {
  // FIPS 204 pkDecode accepts every 1312-byte string. A provider failure is a local
  // error, not an invalid signature that can be returned to consensus code.
  auto ctx = init_verifier(public_key);
  LOG_CHECK(ctx != nullptr) << "Failed to initialize ML-DSA-44 verification";
  int result = EVP_DigestVerify(ctx.get(), signature.data(), signature.size(), message.ubegin(), message.size());
  LOG_CHECK(result >= 0) << "ML-DSA-44 provider error";
  if (result == 0) {
    ERR_clear_error();
  }
  return result == 1;
}

}  // namespace td::mldsa44
