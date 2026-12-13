# Global versions
Global version is a parameter specified in `ConfigParam 8` ([block.tlb](https://github.com/ton-blockchain/ton/blob/master/crypto/block/block.tlb#L595)).
Various features are enabled depending on the global version.

## Version 4
__Enabled in mainnet on 2023-12-20__

New features of version 4 are described in detail in [the documentation](https://docs.ton.org/v3/documentation/tvm/changelog/tvm-upgrade-2023-07).

### New TVM instructions
* `PREVMCBLOCKS`, `PREVKEYBLOCK`
* `GLOBALID`
* `HASHEXT(A)(R)`
* `ECRECOVER`
* `SENDMSG`
* `RUNVM`, `RUNVMX`
* `GASCONSUMED`
* `RIST255_...` instructions
* `BLS_...` instructions
* `P256_CHKSIGNS`, `P256_CHKSIGNU`

### Division
[Division instruction](https://ton.org/docs/learn/tvm-instructions/instructions#52-division) can add a number to the
intermediate value before division (e.g. `(xy+w)/z`).

### Stack operations
* Arguments of `PICK`, `ROLL`, `ROLLREV`, `BLKSWX`, `REVX`, `DROPX`, `XCHGX`, `CHKDEPTH`, `ONLYTOPX`, `ONLYX` are now unlimited.
* `ROLL`, `ROLLREV`, `BLKSWX`, `REVX`, `ONLYTOPX` consume more gas when arguments are big.

### c7 tuple
**c7** tuple extended from 10 to 14 elements:
* **10**: code of the smart contract.
* **11**: value of the incoming message.
* **12**: fees collected in the storage phase.
* **13**: information about previous blocks.

### Action phase
* If "send message" action fails, the account is required to pay for processing cells of the message.
* Flag +16 in actions "Send message", "Reserve", "Change library" causes bounce if action fails.

### Storage phase
* Unpaid storage fee is now saved to `due_payment`

## Version 5
__Enabled in mainnet on 2024-02-03__

### Gas limits
Version 5 enables higher gas limits for special contracts.

* Gas limit for all transactions on special contracts is set to `special_gas_limit` from `ConfigParam 20` (which is 35M at the moment of writing).
Previously only ticktock transactions had this limit, while ordinary transactions had a default limit of `gas_limit` gas (1M).
* Gas usage of special contracts is not taken into account when checking block limits. This allows keeping masterchain block limits low
while having high gas limits for elector.
* Gas limit on `EQD_v9j1rlsuHHw2FIhcsCFFSD367ldfDdCKcsNmNpIRzUlu` is increased to 70M (`special_gas_limit * 2`) until 2024-02-29.
See [this post](https://t.me/tonstatus/88) for details.

### Loading libraries
* Loading "nested libraries" (i.e. a library cell that points to another library cell) throws an exception.
* Loading a library consumes gas for cell load only once (for the library cell), not twice (both for the library cell and the cell in the library).
* `XLOAD` now works differently. When it takes a library cell, it returns the cell that it points to. This allows loading "nested libraries", if needed.

## Version 6
__Enabled in mainnet on 2024-03-16__

### c7 tuple
**c7** tuple extended from 14 to 17 elements:
* **14**: tuple that contains some config parameters as cell slices. If the parameter is absent from the config, the value is null. Asm opcode: `UNPACKEDCONFIGTUPLE`.
  * **0**: `StoragePrices` from `ConfigParam 18`. Not the whole dict, but only the one StoragePrices entry (one which corresponds to the current time).
  * **1**: `ConfigParam 19` (global id).
  * **2**: `ConfigParam 20` (mc gas prices).
  * **3**: `ConfigParam 21` (gas prices).
  * **4**: `ConfigParam 24` (mc fwd fees).
  * **5**: `ConfigParam 25` (fwd fees).
  * **6**: `ConfigParam 43` (size limits).
* **15**: "[due payment](https://github.com/ton-blockchain/ton/blob/8a9ff339927b22b72819c5125428b70c406da631/crypto/block/block.tlb#L237)" - current debt for storage fee (nanotons). Asm opcode: `DUEPAYMENT`.
* **16**: "precompiled gas usage" - gas usage for the current contract if it is precompiled (see `ConfigParam 45`), `null` otherwise. Asm opcode: `GETPRECOMPILEDGAS`.

### New TVM instructions

#### Fee calculation
* `GETGASFEE` (`gas_used is_mc - price`) - calculates gas fee.
* `GETSTORAGEFEE` (`cells bits seconds is_mc - price`) - calculates storage fees (only current StoragePrices entry is used).
* `GETFORWARDFEE` (`cells bits is_mc - price`) - calculates forward fee.
* `GETPRECOMPILEDGAS` (`- x`) - returns gas usage for the current contract if it is precompiled, `null` otherwise.
* `GETORIGINALFWDFEE` (`fwd_fee is_mc - orig_fwd_fee`) - calculate `fwd_fee * 2^16 / (2^16 - first_frac)`. Can be used to get the original `fwd_fee` of the message.
* `GETGASFEESIMPLE` (`gas_used is_mc - price`) - same as `GETGASFEE`, but without flat price (just `(gas_used * price) / 2^16`).
* `GETFORWARDFEESIMPLE` (`cells bits is_mc - price`) - same as `GETFORWARDFEE`, but without lump price (just `(bits*bit_price + cells*cell_price) / 2^16`).

`gas_used`, `cells`, `bits`, `time_delta` are integers in range `0..2^63-1`.

#### Cell operations
Operations for working with Merkle proofs, where cells can have non-zero level and multiple hashes.
* `CLEVEL` (`cell - level`) - returns level of the cell.
* `CLEVELMASK` (`cell - level_mask`) - returns level mask of the cell.
* `i CHASHI` (`cell - hash`) - returns `i`th hash of the cell.
* `i CDEPTHI` (`cell - depth`) - returns `i`th depth of the cell.
* `CHASHIX` (`cell i - hash`) - returns `i`th hash of the cell.
* `CDEPTHIX` (`cell i - depth`) - returns `i`th depth of the cell.

`i` is in range `0..3`.

### Other changes
* `GLOBALID` gets `ConfigParam 19` from the tuple, not from the config dict. This decreases gas usage.
* `SENDMSG` gets `ConfigParam 24/25` (message prices) from the tuple, not from the config dict, and also uses `ConfigParam 43` to get max_msg_cells.


## Version 7
__Enabled in mainnet on 2024-04-18__

[Explicitly nullify](https://github.com/ton-blockchain/ton/pull/957/files) `due_payment` after due reimbursment.

## Version 8
__Enabled in mainnet on 2024-08-25__

- Check mode on invalid `action_send_msg`. Ignore action if `IGNORE_ERROR` (+2) bit is set, bounce if `BOUNCE_ON_FAIL` (+16) bit is set.
- Slightly change random seed generation to fix mix of `addr_rewrite` and `addr`.
- Fill in `skipped_actions` for both invalid and valid messages with `IGNORE_ERROR` mode that can't be sent.
- Allow unfreeze through external messages.
- Don't use user-provided `fwd_fee` and `ihr_fee` for internal messages.

## Version 9
__Enabled in mainnet on 2025-02-13__

### c7 tuple
c7 tuple parameter number **13** (previous blocks info tuple) now has the third element. It contains ids of the 16 last masterchain blocks with seqno divisible by 100.
Example: if the last masterchain block seqno is `19071` then the list contains block ids with seqnos `19000`, `18900`, ..., `17500`.

### New TVM instructions
- `SECP256K1_XONLY_PUBKEY_TWEAK_ADD` (`key tweak - 0 or f x y -1`) - performs [`secp256k1_xonly_pubkey_tweak_add`](https://github.com/bitcoin-core/secp256k1/blob/master/include/secp256k1_extrakeys.h#L120).
`key` and `tweak` are 256-bit unsigned integers. 65-byte public key is returned as `uint8 f`, `uint256 x, y` (as in `ECRECOVER`). Gas cost: `1276`.
- `mask SETCONTCTRMANY` (`cont - cont'`) - takes continuation, performs the equivalent of `c[i] PUSHCTR SWAP c[i] SETCONTCNR` for each `i` that is set in `mask` (mask is in `0..255`).
- `SETCONTCTRMANYX` (`cont mask - cont'`) - same as `SETCONTCTRMANY`, but takes `mask` from stack.
- `PREVMCBLOCKS_100` returns the third element of the previous block info tuple (see above).

### Other changes
- Fix `RAWRESERVE` action with flag `4` (use original balance of the account) by explicitly setting `original_balance` to `balance - msg_balance_remaining`.
  - Previously it did not work if storage fee was greater than the original balance.
- Jumps to nested continuations of depth more than 8 consume 1 gas for eact subsequent continuation (this does not affect most of TVM code).
- Support extra currencies in reserve action with `+2` mode.
- Fix exception code in some TVM instructions: now `stk_und` has priority over other error codes.
  - `PFXDICTADD`, `PFXDICTSET`, `PFXDICTREPLACE`, `PFXDICTDEL`, `GETGASFEE`, `GETSTORAGEFEE`, `GETFORWARDFEE`, `GETORIGINALFWDFEE`, `GETGASFEESIMPLE`, `GETFORWARDFEESIMPLE`, `HASHEXT`
- Now setting the contract code to a library cell does not consume additional gas on execution of the code.
- Temporary increase gas limit for some accounts (see [this post](https://t.me/tondev_news/129) for details, `override_gas_limit` in `transaction.cpp` for the list of accounts).
- Fix recursive jump to continuations with non-null control data.

## Version 10
__Enabled in mainnet on 2025-05-07__

### Extra currencies
- Internal messages cannot carry more than 2 different extra currencies. The limit can be changed in size limits config (`ConfigParam 43`).
- Amount of an extra currency in an output action "send message" can be zero.
  - In action phase zero values are automatically deleted from the dictionary before sending.
  - However, the size of the extra currency dictionary in the "send message" action should not be greater than 2 (or the value in size limits config).
- Extra currency dictionary is not counted in message size and does not affect message fees.
- Message mode `+64` (carry all remaining message balance) is now considered as "carry all remaining TONs from message balance".
- Message mode `+128` (carry all remaining account balance) is now considered as "carry all remaining TONs from account balance".
- Message mode `+32` (delete account if balance is zero) deletes account if it has zero TONs, regardless of extra currencies.
  - Deleted accounts with extra currencies become `account_uninit`, extra currencies remain on the account.
- `SENDMSG` in TVM calculates message size and fees without extra currencies, uses new `+64` and `+128` mode behavior.
  - `SENDMSG` does not check the number of extra currencies.
- Extra currency dictionary is not counted in the account size and does not affect storage fees.
  - Accounts with already existing extra currencies will get their sizes recomputed without EC only after modifying `AccountState`.
- Reserve action cannot reserve extra currencies.
Reserve modes `+1`, `+4` and `+8` ("reserve all except", "add original balance" and "negate amount") now only affect TONs, but not extra currencies.

### Anycast addresses and address rewrite
- Anycast addresses are not allowed in `dest` of internal and external messages.
- `addr_var` are not allowed in `dest` of external messages.
  - Note: as before, `addr_var` in `dest` of internal messages are automatically replaced with `addr_std`.
- TVM instructions `LDMSGADDR(Q)`, `PARSEMSGADDR(Q)`, `REWRITESTDADDR(Q)`, `REWRITEVARADDR(Q)` no more support anycast addresses and `addr_var`.
- `addr:MsgAddressInt` in `Account` cannot be an anycast address.
  - Therefore, `src` of outbound messages cannot be an anycast address.
  - Existing accounts with anycast addresses change to non-anycast addresses in the first transaction.
- When deploying an account with `fixed_prefix_length` in `StateInit` of the message (it was called `split_depth` before), the first `fixed_prefix_length` bits of the address are not compared against the state hash.
  - This allows deploying an account to an arbitrary shard regardless of the hash of state init.
  - `fixed_prefix_length` remains in the account state.
  - `fixed_prefix_length` of the account can be at most 8. The limit can be changed in size limits config (`ConfigParam 43`).

### TVM changes
- `SENDMSG` calculates messages size and fees without extra currencies, uses new +64 and +128 mode behavior.
  - `SENDMSG` does not check the number of extra currencies.
- New instruction `GETEXTRABALANCE` (`id - amount`). Takes id of the extra currency (integer in range `0..2^32-1`), returns the amount of this extra currency on the account balance.
  - This is equivalent to taking the extra currency dictionary (`BALANCE SECOND`), loading value (`UDICTGET`) and parsing it (`LDVARUINT32`). If `id` is not present in the dictionary, `0` is returned.
  - `GETEXTRABALANCE` has special gas cost that allows writing gas-efficient code with predictable gas usage even if there are a lot of different extra currencies.
  - The full gas cost of `GETEXTRABALANCE` is `26` (normal instruction cost) plus gas for loading cells (up to `3300` if the dictionary has maximum depth).
  - However, the first `5` executions of `GETEXTRABALANCE` cost at most `26+200` gas units. All subsequent executions cost the full price.
  - `RUNVM` interacts with this instructions in the following way:
    - Without "isolate gas" mode, the child VM shares `GETEXTRABALANCE` counter with the parent vm.
    - With "isolate gas" mode, in the beginning of `RUNVM` the parent VM spends full gas for all already executed `GETEXTRABALANCE` and resets the counter.
- `LDMSGADDR(Q)`, `PARSEMSGADDR(Q)`, `REWRITESTDADDR(Q)`, `REWRITEVARADDR(Q)` no more support anycast addresses and `addr_var`.
- Fixed bug in `RUNVM` caused by throwing out-of-gas exception with "isolate gas" enabled.
- Fixed setting gas limits in `RUNVM` after consuming "free gas" (e.g. after `CHKSIGN` instructions).

### Other changes
- Exceeding state limits in transaction now reverts `end_lt` back to `start_lt + 1` and collects action fines.

## Version 11
__Enabled in mainnet on 2025-07-05__

### c7 tuple
**c7** tuple extended from 17 to 18 elements:
* **17**: tuple with inbound message parameters. Asm opcode: `INMSGPARAMS`.
  * The tuple contains:
    * `bounce` (boolean)
    * `bounced` (boolean)
    * `src_addr` (slice)
    * `fwd_fee` (int)
    * `created_lt` (int)
    * `created_at` (int)
    * `orig_value` (int) - this is sometimes different from the value in `INCOMINGVALUE` and TVM stack because of storage fees
    * `value` (int) - same as in `INCOMINGVALUE` and TVM stack.
    * `value_extra` (cell or null) - same as in `INCOMINGVALUE`.
    * `state_init` (cell or null)
  * For external messages, tick-tock transactions and get methods: `bounce`, `bounced`, `fwd_fee`, `created_lt`, `created_at`, `orig_value`, `value` are 0, `value_extra` is null.
  * For tick-tock transactions and get methods: `src_addr` is `addr_none`.

### New TVM instructions
- `x GETPARAMLONG` - same as `x GETPARAM`, but `x` is in range `[0..254]`. Gas cost: `34`.
- `x INMSGPARAM` - equivalent to `INMSGPARAMS` `x INDEX`. Gas cost: `26`.
  - Aliases: `INMSG_BOUNCE`, `INMSG_BOUNCED`, `INMSG_SRC`, `INMSG_FWDFEE`, `INMSG_LT`, `INMSG_UTIME`, `INMSG_ORIGVALUE`, `INMSG_VALUE`, `INMSG_VALUEEXTRA`, `INMSG_STATEINIT`.

### New account storage stat
Along with the storage stat (cells and bits count), each account now stores the hash of the **storage dict**.

**Storage dict** is the dictionary that stores refcnt for each cell in the account state.
This is required to help computing storage stats in the future, after collator-validator separation.

### Other changes
- Fix returning `null` as `c4` and `c5` (when VM state is not committed) in `RUNVM`.
- In new internal messages `ihr_disabled` is automatically set to `1`, `ihr_fee` is always zero.

## Version 12
__Enabled in mainnet on 2025-11-13__

### Extra message flags and new bounce format
Field `ihr_fee:Grams` in internal message is now called `extra_flags:(VarUInteger 16)` (it's the same format).
This field does not represent fees. `ihr_fee` is always zero since version 11, so this field was essentially unused.

`(extra_flags & 1) = 1` enables the new bounce format for the message. The bounced message contains information about the transaction.
If `(extra_flags & 3) = 3`, the bounced message contains the whole body of the original message. Otherwise, only the bits from the root of the original body are returned.

All other bits in `extra_flags` are reserved for future use and are not allowed now (internal messages with flags other than `0..3` are invalid).

When the message with new bounce flag is bounced, the bounced message body has the following format (`new_bounce_body`):
```
_ value:CurrencyCollection created_lt:uint64 created_at:uint32 = NewBounceOriginalInfo;
_ gas_used:uint32 vm_steps:uint32 = NewBounceComputePhaseInfo;

new_bounce_body#fffffffe
    original_body:^Cell
    original_info:^NewBounceOriginalInfo
    bounced_by_phase:uint8 exit_code:int32
    compute_phase:(Maybe NewBounceComputePhaseInfo)
    = NewBounceBody;
```
- `original_body` - cell that contains the body of the original message. If `extra_flags & 2` then the whole body is returned, otherwise it is only the root without refs.
- `original_info` - value, lt and unixtime of the original message.
- `bounced_by_phase`:
  - `0` - compute phase was skipped. `exit_code` denotes the skip reason:
    - `exit_code = -1` - no state (account is uninit or frozen, and no state init is present in the message).
    - `exit_code = -2` - bad state (account is uninit or frozen, and state init in the message has the wrong hash).
    - `exit_code = -3` - no gas.
    - `exit_code = -4` - account is suspended.
  - `1` - compute phase failed. `exit_code` is the value from the compute phase.
  - `2` - action phase failed. `exit_code` is the value from the action phase.
- `exit_code` - 32-bit exit code, see above.
- `compute_phase` - exists if it was not skipped (`bounced_by_phase > 0`):
  - `gas_used`, `vm_steps` - same as in `TrComputePhase` of the transaction.

The bounced message has the same 0th and 1st bits in `extra_flags` as the original message.

### New TVM instructions
- `BTOS` (`b - s`) - same as `ENDC CTOS`, but without gas cost for cell creation and loading. Gas cost: `26`.
- `HASHBU` (`b - hash`) - same as `ENDC HASHCU`, but without gas cost for cell creation. Gas cost: `26`.
- `LDSTDADDR` (`s - a s'`) - loads `addr_std$10`, if address is not `addr_std`, throws an error 9 (`cannot load a MsgAddressInt`). Gas cost: `26`.
- `LDSTDADDRQ` (`s - a s' -1 or s 0`) - quiet version of `LDSTDADDR`. Gas cost: `26`.
- `LDOPTSTDADDR` (`s - a s or null s`) - loads `addr_std$10` or `addr_none$00`, if address is `addr_none$00` pushes a Null, if address is not `addr_std` or `addr_none`, throws an error 9 (`cannot load a MsgAddressInt`). Gas cost: `26`.
- `LDOPTSTDADDRQ` (`s - (a s' -1 or null s' -1) or s 0`) - quiet version of `LDOPTSTDADDR`. Gas cost: `26`.
- `STSTDADDR` (`s b - b'`) - stores `addr_std$10`, if address is not `addr_std`, throws an error 9 (`cannot load a MsgAddressInt`). Gas cost: `26`.
- `STSTDADDRQ` (`s b - b' 0 or s b -1`) - quiet version of `STSTDADDR`. Gas cost: `26`.
- `STOPTSTDADDR` (`s b - b'`) - stores `addr_std$10` or Null. Null is stored as `addr_none$00`, if address is not `addr_std`, throws an error 9 (`cannot load a MsgAddressInt`). Gas cost: `26`.
- `STOPTSTDADDRQ` (`s b - b' 0 or s b -1`) - quiet version of `STOPTSTDADDR`. Gas cost: `26`.

### Other TVM changes
- `SENDMSG` instruction treats `extra_flags` field accordingly (see above).

### Other changes
- Account size in masterchain is now limited to `2048` cells. This can be configured in size limits config (`ConfigParam 43`).
  - The previous limit was the same as in basechain (`65536`).

## Version 13
__Enabled in mainnet on 2026-04-03__

### TVM changes
- Instructions `LSHIFT`, `RSHIFT`, `LSHIFTDIV`, `MULRSHIFT`, `POW2`, `AND`, `OR` now correctly return an error (or `NaN`, if quiet) when one of the arguments is `NaN` (or out of bounds for shifts).

### Transaction changes
- `end_status` of a transaction is now correctly set to `uninit` when the account is frozen with `frozen_hash` equal to its address.
- Message flag `+2` now correctly works when sending fails because of invalid `src` (code `35`), invalid libraries in `StateInit` or invalid mode.
- Fix `fwd_fee` for bounced messages with extra currencies: now extra currency dict is not charged.
- Correctly set `destroyed` flag in transaction when the account is deleted in storage phase.

### Other changes
- Block timestamps are now non-strictly increasing. Block timestamp now can be equal to the timestamp of:
  - Previous block
  - Reference masterchain block
  - Top shard block (in masterchain)

## Version 14
__Enabled in mainnet on 2026-06-05__

### TVM changes
- `SENDMSG` no longer uses user-provided `fwd_fee` / `ihr_fee` as a lower bound for the returned fee estimate of an internal message. This aligns the compute-phase estimate with action-phase behavior, which has been ignoring those fields since version 8 (`disable_custom_fess`). Previously a large `fwd_fee` written into the message cell could inflate the value returned by `SENDMSG` (and its estimate-only mode `+1024`) arbitrarily, while the action phase still charged only the recomputed network price.
- `RIST255_MUL` and `RIST255_QMUL` now accept the identity element (integer `0`) and return `0` in that case. They also validate point `x` and number `n` on all paths. Previously, libsodium's non-zero return code (which it also uses to signal "result is identity") was misinterpreted as "invalid x or n".
- `ECRECOVER` now accepts Ethereum legacy recovery bytes `v = 27` and `v = 28`, normalizing them to raw recovery ids `0` and `1`.
- `CHKSIGNS` and `CHKSIGNU` now reject the canonical Ed25519 identity public key (`01 00..00`, that is, `2^248`) and `0` public key before invoking the verifier and return `false`. The check is a fixed 32-byte comparison and does not affect gas.
- Quiet `RSHIFT`/`MODPOW2` compound opcodes now return `NaN` instead of throwing `range_chk` when their stack-provided shift argument is `NaN` or out of range.
- `LSHIFT` and similar invoked with `NaN` return `NaN`, not zero.
- The savelist-writing opcodes `SETCONTCTR`, `SETCONTCTRX`, `SETRETCTR`, `SETALTCTR`, `SAVECTR`, `SAVEALTCTR`, `SETCONTCTRMANY`, and `SETCONTCTRMANYX` now silently do nothing when the targeted savelist slot is already filled (as required by the TVM whitepaper). Earlier they threw `type_chk` in that case.

### Transaction changes
- When the action phase fails with bounce-on-fail, bounce now returns the whole remaining message balance before action phase.

## Version 15
__Enabled in mainnet on 2026-07-23__

### Transaction changes
- Libraries:
  - "Change library" action can only be performed by governance contracts.
  - Private libraries cannot be added and are not used in TVM library context.
  - Account cannot be deployed with non-null libraries dict.
- When action phase fails, action fine is now collected for all successful messages as well.
- Total bits/cells in outgoing messages of a transaction are now limited to `5242880`/`20480` (configured in `ConfigParam 43`).

## Version 16
__Enabled in mainnet on 2026-10-22__

### Transaction changes
- Fixed not being able to unfreeze accounts with non-zero fixed prefix length.

### Other changes
- Added total message value to dispatch queue augmentation data.
- Out message queue in a shard is now limited in size.
  - This is controlled by `out_msg_queue_size_hard_limit` (default `18000`) and `out_msg_queue_size_soft_limit`
    (default `12000`) in `ConfigParam 43`.
  - Queue size in a shard may never exceed hard limit (unless it was already exceeded when version 16 was enabled or
    after forced merge). This is achieved by sending all excess messages to the dispatch queue.
  - When queue size in the previous state exceeds soft limit, validation allows deferring all messages (including
    first message in a transaction and messages from governance accounts).
    - Note: processing dispatch queue before internal messages is already not required when queue size exceeds
      `defer_out_queue_size_limit` (default `256`).
  - When queue size exceeds `hard_limit / 2`, shard cannot be `want_merge` (and, therefore, cannot merge unless shard
    depth exceeds `max_split`).
  - Note: `hard_limit` and `soft_limit` should be set with enough gap between them so that one block cannot exceed
    hard limit when soft limit was not reached in the previous state.
- New format for proofs in collated data.

## Version 17
__Enabled in mainnet on 2026-11-04__

### Other changes
- Masterchain validators check global balance of grams in the blockchain.
  - The value is stored to `global_balance.grams` in `McStateExtra`.

## Version 18

### Transaction changes
- Storage stats are not calculated for governance contracts. `StorageUsed` is set to zero.
- Limits for total bits/cells in outgoing messages of a transaction now includes failed actions if their size was calculated.
  - Root cell is not counted.
- Libraries are not allowed in `StateInit` of messages.
- Changed action phase exit code for invalid messages in certain cases.

## Version 19 (experimental, this fork)

### ML-DSA-44 signature verification

`F917 MLDSA44_CHKSIGNU` (`hash signature public_key - ok`) verifies a
[FIPS 204](https://csrc.nist.gov/pubs/fips/204/final) pure ML-DSA-44 signature with the empty context.
The message is the unsigned 256-bit `hash` encoded as exactly 32 big-endian bytes, including leading zeroes.
There is no additional digest or HashML-DSA prehash. Returns `-1` for a valid signature and `0` otherwise.
Before version 19 the opcode is invalid (exit code 6).

Both `signature` and `public_key` are cells containing raw bytes without a length, tag or DER wrapper:

| Input | Bytes | Non-final cells | Final cell |
|---|---:|---:|---:|
| Signature | 2420 | 19 | 7 bytes |
| Public key | 1312 | 10 | 42 bytes |

Each chain consists of ordinary cells. Each non-final cell contains exactly 127 bytes and one reference
to the next cell. The final cell has no references. The VM checks the hash range first (exit code 5),
then reads the signature followed by the public key. An incorrectly shaped chain raises cell underflow
(exit code 9), including for exotic cells. Library references are not resolved.

Gas: 26 plus normal cell loads (100 per new cell hash, 25 on repeat). After decoding, the instruction
shares the signature counter with `CHKSIGNU` and `CHKSIGNS`. The first ten checks in total incur no
extra charge; each subsequent check costs an extra 4000 gas, including unsuccessful verifications.
A first check with 31 distinct, previously unloaded cells costs 3126 gas.

Tolk: `isMLDSA44SignatureValid(hash, signature, publicKey)`. FunC: `check_mldsa44_signature(hash, signature, public_key)`.
For a wallet storing just the key commitment, compare `publicKey.hash()` (the TON representation hash
of the canonical key chain) with the stored value before checking the signature. Bind the signed order
to the wallet, network, sequence number and expiry, and perform all checks before `ACCEPT`.
