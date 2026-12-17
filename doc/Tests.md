# Running TON tests

## Build and run

From a configured native build directory, build the test executables and the tools used by the compiler tests.

```sh
cmake --build . --target all-tests fift func tolk
ctest --parallel 3 --output-on-failure --timeout 1800
```

If the build directory is outside the checkout, set `TOLK_STDLIB` to the absolute path of `crypto/smartcont/tolk-stdlib` in the checkout.

## Select a group

CTest splits `test-db`, `test-quic-sender` and `test-tdutils` into correctness and stress groups. The default run includes both. Each group has a suite label and a workload label.

| Selection | Command |
| --- | --- |
| List the groups in one suite | `ctest -N -L '^test-db$'` |
| Run only the three correctness groups | `ctest -j 3 -L '^correctness$'` |
| Run everything except the stress groups | `ctest -j 3 -LE '^stress$'` |
| Run all stress groups | `ctest -j 3 -L '^stress$'` |
| Run one group | `ctest -V -R '^test-quic-sender-restart$'` |

The three binaries still run their full suites when invoked directly. Repeated `--include-test` arguments select a union of exact case names. `--exclude-test` removes exact names. The existing substring filters still apply, including CTest's case-sensitive `--filter -Bench` for `test-db`.

To move a slow case into a stress group, add its exact name to `test/db-tests.cmake`, `test/net/quic-sender-tests.cmake` or `test/tdutils-tests.cmake`. CMake rejects duplicate assignments and puts every remaining case in the correctness group. Reserve separate port ranges for new QUIC groups, including the QUIC offset of 1000.

## Parallel execution and timings

Use one CTest invocation per build directory. CTest coordinates CPU-intensive groups and gives each split group and regression test a private `test-work/<name>/` directory. CMake seeds the regression directories from `test/regression-tests.ans`. New answers and caches stay in the build tree. Review any new answers there before updating the source fixture.

Each isolated runner writes `case-times.tsv` with the case name, elapsed seconds and outcome. These durations use the unadjusted clock, including when tests advance simulated time.

Linux and macOS CI jobs publish a summary and a `ctest-*` artifact containing JUnit results and `history.json`. The report compares each duration with the median of up to nine prior successful runs for the same runner image and build variant. The artifact includes individual case timings, while the summary shows the 20 slowest cases and all CTest entries. Failed runs publish available results without updating the baseline. History starts fresh on a cache miss.
