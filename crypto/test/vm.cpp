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
#include "common/bigint.hpp"
#include "fift/utils.h"
#include "td/utils/PathView.h"
#include "td/utils/ScopeGuard.h"
#include "td/utils/StringBuilder.h"
#include "td/utils/base64.h"
#include "td/utils/filesystem.h"
#include "td/utils/port/path.h"
#include "td/utils/tests.h"
#include "vm/boc.h"
#include "vm/cp0.h"
#include "vm/dict.h"
#include "vm/vm.h"

std::string run_vm(td::Ref<vm::Cell> cell) {
  vm::init_vm().ensure();
  vm::DictionaryBase::get_empty_dictionary();

  class Logger : public td::LogInterface {
   public:
    void append(td::CSlice slice) override {
      res.append(slice.data(), slice.size());
    }
    std::string res;
  };
  static Logger logger;
  logger.res = "";
  td::set_log_fatal_error_callback([](td::CSlice message) { td::default_log_interface->append(logger.res); });
  vm::VmLog log{&logger, td::LogOptions::plain()};
  log.log_options.level = 4;
  log.log_options.fix_newlines = true;
  log.log_mask |= vm::VmLog::DumpStack;

  auto total_data_cells_before = vm::DataCell::get_total_data_cells();
  SCOPE_EXIT {
    auto total_data_cells_after = vm::DataCell::get_total_data_cells();
    ASSERT_EQ(total_data_cells_before, total_data_cells_after);
  };

  vm::Stack stack;
  try {
    vm::GasLimits gas_limit(1000, 1000);

    vm::run_vm_code(vm::load_cell_slice_ref(cell), stack, 0 /*flags*/, nullptr /*data*/, std::move(log) /*VmLog*/,
                    nullptr, &gas_limit);
  } catch (...) {
    LOG(FATAL) << "catch unhandled exception";
  }
  return logger.res;  // must be a copy
}

td::Ref<vm::Cell> to_cell(const unsigned char *buff, int bits) {
  return vm::CellBuilder().store_bits(buff, bits, 0).finalize();
}
void test_run_vm(td::Ref<vm::Cell> code) {
  auto a = run_vm(code);
  auto b = run_vm(code);
  ASSERT_EQ(a, b);
  REGRESSION_VERIFY(a);
}

void test_run_vm(td::Slice code_hex) {
  unsigned char buff[128];
  int bits = (int)td::bitstring::parse_bitstring_hex_literal(buff, sizeof(buff), code_hex.begin(), code_hex.end());
  CHECK(bits >= 0);
  test_run_vm(to_cell(buff, bits));
}

void test_run_vm_raw(td::Slice code64) {
  auto code = td::base64_decode(code64).move_as_ok();
  if (code.size() > 127) {
    code.resize(127);
  }
  test_run_vm(vm::CellBuilder().store_bytes(code).finalize());
}

TEST(VM, simple) {
  test_run_vm("ABCBABABABA");
}

namespace {

// Independent, deterministic FIPS 204 vector: @noble/post-quantum 0.8.0, ml_dsa44.keygen(00..1f),
// sign(00..1f, secretKey, {extraEntropy: false}). BoC: hash:uint256 signature:^Cell publicKey:^Cell.
struct MlDsa44Vector {
  td::RefInt256 hash;
  td::Ref<vm::Cell> signature, key;

  MlDsa44Vector() {
    vm::init_vm().ensure();
    auto dir = td::PathView(td::realpath(__FILE__).move_as_ok()).parent_dir().str();
    auto boc = td::read_file_str(dir + "mldsa44.boc").move_as_ok();
    auto cs = vm::load_cell_slice(vm::std_boc_deserialize(boc).move_as_ok());
    hash = cs.fetch_int256(256, false);
    signature = cs.fetch_ref();
    key = cs.fetch_ref();
  }

  void push(vm::Stack &stack) const {
    stack.push_int(hash);
    stack.push_cell(signature);
    stack.push_cell(key);
  }

  vm::VmState make_vm(int version = 19) const {
    auto code = vm::CellBuilder().store_long(0xf917, 16).finalize();
    vm::VmState state{code, version, td::Ref<vm::Stack>{true}, vm::GasLimits{10000}};
    push(state.get_stack());
    return state;
  }
};

td::Ref<vm::Cell> flip_first_bit(td::Ref<vm::Cell> cell) {
  auto cs = vm::load_cell_slice(cell);
  return vm::CellBuilder().store_long(cs.fetch_ulong(1) ^ 1, 1).append_cellslice(cs).finalize();
}

}  // namespace

TEST(VM, mldsa44) {
  MlDsa44Vector v;
  auto code = fift::compile_asm("MLDSA44_CHKSIGNU").move_as_ok();
  auto cs = vm::load_cell_slice(code);
  ASSERT_EQ(16u, cs.size());
  ASSERT_EQ(0xf917u, cs.fetch_ulong(16));
  ASSERT_EQ(6, ~v.make_vm(18).run());
  auto check = [](const MlDsa44Vector &input, int expected, bool ignore = false) {
    auto state = input.make_vm();
    state.set_chksig_always_succeed(ignore);
    ASSERT_EQ(0, ~state.run());
    ASSERT_EQ(1, state.get_stack().depth());
    ASSERT_EQ(expected, state.get_stack().pop_long());
  };
  check(v, -1);
  auto modified = v;
  modified.hash = td::make_refint(0);
  check(modified, 0);
  check(modified, -1, true);
  modified = v;
  modified.signature = flip_first_bit(v.signature);
  check(modified, 0);
  modified = v;
  modified.key = flip_first_bit(v.key);
  check(modified, 0);
  auto limited = v.make_vm();
  limited.set_gas_limits(3100, 3100);
  ASSERT_EQ(-14, ~limited.run());
}

TEST(VM, mldsa44_invalid_arguments) {
  MlDsa44Vector v;
  auto bad = v;
  bad.hash = td::make_refint(-1);
  ASSERT_EQ(5, ~bad.make_vm().run());
  auto wrong_type = v.make_vm();
  wrong_type.get_stack().pop();
  wrong_type.get_stack().push_smallint(0);
  ASSERT_EQ(7, ~wrong_type.run());
  auto truncated = v.make_vm();
  truncated.get_stack().pop();
  ASSERT_EQ(2, ~truncated.run());

  bad = v;
  bad.key = v.signature;
  ASSERT_EQ(9, ~bad.make_vm().run());
  bad = v;
  bad.signature = v.key;
  ASSERT_EQ(9, ~bad.make_vm().run());
  auto tail = vm::load_cell_slice(v.signature).fetch_ref();
  for (auto cell : {vm::CellBuilder().store_zeroes(1016).finalize(),
                    vm::CellBuilder().store_zeroes(1015).store_ref(tail).finalize(),
                    vm::CellBuilder().store_zeroes(1016).store_ref(tail).store_ref(tail).finalize(),
                    vm::CellBuilder().store_long(2, 8).store_zeroes(256).finalize(true)}) {
    bad.signature = cell;
    auto state = bad.make_vm();
    state.set_chksig_always_succeed(true);
    ASSERT_EQ(9, ~state.run());
  }
}

TEST(VM, mldsa44_shared_gas) {
  MlDsa44Vector v;
  vm::CellBuilder code;
  for (int i = 0; i < 9; ++i) {
    code.store_long(0xf910, 16);
  }
  code.store_long(0xf917, 16).store_long(0xf917, 16).store_long(0xf911, 16);
  vm::VmState state{code.finalize(), 19, td::Ref<vm::Stack>{true}, vm::GasLimits{20000}};
  auto ed = vm::load_cell_slice_ref(vm::CellBuilder().store_zeroes(512).finalize());
  vm::VmStateInterface::Guard guard(&state);
  auto &stack = state.get_stack();
  auto step = [&](int expected_gas, int expected_result) {
    auto before = state.gas_consumed();
    ASSERT_EQ(0, state.step());
    ASSERT_EQ(expected_gas, state.gas_consumed() - before);
    ASSERT_EQ(expected_result, stack.pop_long());
  };
  for (int i = 0; i < 9; ++i) {
    stack.push_smallint(0);
    stack.push_cellslice(ed);
    stack.push_smallint(0);
    step(26, 0);
  }
  v.push(stack);
  step(26 + 31 * 100, -1);
  v.hash = td::make_refint(0);
  v.push(stack);
  step(26 + 31 * 25 + 4000, 0);
  stack.push_cellslice(ed);
  stack.push_cellslice(ed);
  stack.push_smallint(0);
  step(26 + 4000, 0);
}

TEST(VM, mldsa44_runvm) {
  MlDsa44Vector v;
  auto child = fift::compile_asm("MLDSA44_CHKSIGNU").move_as_ok();
  auto run = [&](bool isolated) {
    td::Slice program{isolated ? "MLDSA44_CHKSIGNU DROP 136 RUNVM" : "MLDSA44_CHKSIGNU DROP 8 RUNVM"};
    auto code = fift::compile_asm(program).move_as_ok();
    vm::VmState state{code, 19, td::Ref<vm::Stack>{true}, vm::GasLimits{20000}};
    auto &stack = state.get_stack();
    v.push(stack);
    stack.push_smallint(3);
    stack.push_cellslice(vm::load_cell_slice_ref(child));
    stack.push_smallint(10000);
    v.push(stack);
    ASSERT_EQ(0, ~state.run());
    ASSERT_EQ(26 + 31 * (isolated ? 100 : 25) + 5, stack.pop_long());  // includes implicit RET
    ASSERT_EQ(0, stack.pop_long());
    ASSERT_EQ(-1, stack.pop_long());
    return state.gas_consumed();
  };
  // Isolation charges the parent's previously discounted crypto and resets the cell cache.
  ASSERT_EQ(4000 + 31 * (100 - 25), run(true) - run(false));
}

TEST(VM, memory_leak_old) {
  test_run_vm("90787FDB3B");
}

TEST(VM, memory_leak) {
  test_run_vm("90707FDB3B");
}

TEST(VM, bug_div_short_any) {
  test_run_vm("6883FF73A98D");
}
TEST(VM, assert_pfx_dict_lookup) {
  test_run_vm("778B04216D73F43E018B04591277F473");
}

TEST(VM, assert_lookup_prefix) {
  test_run_vm("78E58B008B028B04010000016D90ED5272F43A755D77F4A8");
}

TEST(VM, assert_code_not_null) {
  test_run_vm("76ED40DE");
}

TEST(VM, bug_exec_dict_getnear) {
  test_run_vm("8B048B00006D72F47573655F6D656D6D656D8B007F");
}

TEST(VM, bug_stack_overflow) {
  test_run_vm("72A93AF8");
}

TEST(VM, assert_extract_minmax_key) {
  test_run_vm("6D6DEB21807AF49C2180EB21807AF41C");
}

TEST(VM, memory_leak_new) {
  test_run_vm("72E5ED40DB3603");
}

TEST(VM, unhandled_exception_1) {
  test_run_vm("70EDA2ED00");
}

TEST(VM, unhandled_exception_2) {
  // infinite loop now
  test_run_vm("EBEDB4");
}

TEST(VM, unhandled_exception_3) {
  // infinite loop now
  test_run_vm("EBEDC0");
}

TEST(VM, unhandled_exception_4) {
  test_run_vm("7F853EA1C8CB3E");
}

TEST(VM, unhandled_exception_5) {
  test_run_vm("738B04016D21F41476A721F49F");
}

TEST(VM, infinity_loop_1) {
  test_run_vm_raw("f3r4AJGQ6rDraIQ=");
}
TEST(VM, infinity_loop_2) {
  test_run_vm_raw("kpTt7ZLrig==");
}

TEST(VM, oom_1) {
  test_run_vm_raw("bXflX/BvDw==");
}

TEST(VM, bigint) {
  td::StringBuilder sb({}, true);

  using word_t = td::BigIntInfo::word_t;
  std::vector<word_t> numbers{1,
                              -1,
                              2,
                              -2,
                              100,
                              -100,
                              std::numeric_limits<word_t>::max(),
                              std::numeric_limits<word_t>::min(),
                              std::numeric_limits<word_t>::max() - 1,
                              std::numeric_limits<word_t>::min() + 1};
  for (auto x : numbers) {
    for (auto y : numbers) {
      word_t a;
      word_t b;
      td::BigIntInfo::set_mul(&a, &b, x, y);
      sb << "set_mul " << x << " * " << y << " = " << a << " " << b << "\n";
      td::BigIntInfo::add_mul(&a, &b, x, y);
      sb << "add_mul " << x << " " << y << " = " << a << " " << b << "\n";
      td::BigIntInfo::sub_mul(&a, &b, x, y);
      sb << "sub_mul " << x << " " << y << " = " << a << " " << b << "\n";
    }
  }
  auto base = td::BigIntInfo::Base;
  std::vector<word_t> lo_numbers{1, -1, 2, -2, 100, -100, base - 1, base - 2, -base + 1, -base + 2};
  for (auto x : numbers) {
    for (auto y : lo_numbers) {
      for (auto z : numbers) {
        word_t a;
        word_t b;
        td::BigIntInfo::dbl_divmod(&a, &b, x, y, z);
        sb << "dbl_divmod " << x << " " << y << " / " << z << " = " << a << " " << b << "\n";
      }
    }
  }

  REGRESSION_VERIFY(sb.as_cslice());
}

TEST(VM, report3_1) {
  //WA: expect (1, 2, 6, 3)
  td::Slice test1 =
      R"A(
CONT:<{
DEPTH
}>
3 SETNUMARGS
c0 POPCTR
1 INT
2 INT
3 INT
4 INT
5 INT
6 INT
4 RETURNARGS
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_2) {
  td::Slice test1 =
      R"A(
CONT:<{
DEPTH
}>
2 SETNUMARGS
c0 POPCTR
1 INT
2 INT
3 INT
4 INT
2 RETARGS
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_3) {
  // WA: expect (9)
  td::Slice test1 =
      R"A(
CONT:<{
 8 INT
}>
c0 POPCTR
CONT:<{
 9 INT
}>
c1 POPCTR
0 INT
BRANCH
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_4) {
  td::Slice test1 =
      R"A(
CONT:<{
1 INT
2 INT
3 INT
2 RETARGS
}>
CALLX
ADD
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_6) {
  // WA: expect StackOverflow
  td::Slice test1 =
      R"A(
10 INT
20 INT
30 INT
CONT:<{
  DEPTH
  40 INT
  SWAP
}>
2 SETNUMARGS
3 1 CALLXARGS
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

//TEST(VM, report3_ce) {
//td::Slice test1 =
//R"A(
//s16 POP
//s16 PUSH
//s0 s16 XCHG
//)A";
//test_run_vm(fift::compile_asm(test1).move_as_ok());
//}

TEST(VM, report3_int_overflow_1) {
  td::Slice test1 =
      R"A(
4 INT
16 INT
-115792089237316195423570985008687907853269984665640564039457584007913129639936 INT
MULDIVMOD
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}
TEST(VM, report3_int_overflow_2) {
  td::Slice test1 =
      R"A(
4 INT
16 INT
-115792089237316195423570985008687907853269984665640564039457584007913129639936 INT
MULDIVR
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_qnot) {
  td::Slice test1 =
      R"A(
PUSHNAN
QNOT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_loop_1) {
  //WA
  td::Slice test1 =
      R"A(
CONT:<{
  2 INT
}>
ATEXITALT
CONT:<{
 1 INT
 RETALT
 -1 INT
}>
AGAIN
3 INT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_loop_2) {
  //WA
  td::Slice test1 =
      R"A(
CONT:<{
  2 INT
}>
ATEXITALT
CONT:<{
 1 INT
 RETALT
 -1 INT
}>
UNTIL
3 INT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_loop_3) {
  //WA
  td::Slice test1 =
      R"A(
1 INT
CONT:<{
  UNTILEND
  RET
  -1 INT
}>
CALLX
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_loop_4) {
  //WA
  td::Slice test1 =
      R"A(
CONT:<{
  2 INT
}>
ATEXITALT
CONT:<{
  1 INT
  RETALT
  -1 PUSHINT
}>
CONT:<{
  -1 INT
}>
WHILE
3 INT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}
TEST(VM, report3_loop_5) {
  //WA
  td::Slice test1 =
      R"A(
CONT:<{
  1 INT
  2 INT
}>
ATEXITALT
3 INT
AGAINEND
DEC
DUP
IFRET
DROP
RETALT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}

TEST(VM, report3_loop_6) {
  //WA
  td::Slice test1 =
      R"A(
CONT:<{
  1 INT
  2 INT
}>
3 INT
AGAINEND
DEC
DUP
IFRET
DROP
ATEXITALT
RETALT
)A";
  test_run_vm(fift::compile_asm(test1).move_as_ok());
}
