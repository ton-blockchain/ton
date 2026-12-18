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
#pragma once

#include <array>

#include "td/utils/Slice.h"

namespace td::mldsa44 {

using PublicKey = std::array<unsigned char, 1312>;
using Signature = std::array<unsigned char, 2420>;

bool is_available();
bool verify(Slice message, const Signature &signature, const PublicKey &public_key);

}  // namespace td::mldsa44
