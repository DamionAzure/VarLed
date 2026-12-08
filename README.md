# VarLed: Variable Ledger

A daemon-free shared-memory variable store. Processes written in any language register named variables and read and write each other's. VarLed is storage only; ADS (messaging) cooperates with it through an optional bridge.

> **Status: in development, not my current focus.**
> VarLed works and is tested (see [Platforms](#platforms)), but I'm not actively working on it right now. Some design decisions still need to be settled before I take it further. Expect the API and region layout to change, and expect the ABI version to bump when they do.

## Highlights

- **65,536 variables**, one 64-byte slot each. Reads use a seqlock, writes use CAS, and many writers can share one variable.
- **Strings and bytes** live in a shared chunk arena (index-linked, Qalloc-derived). Size is limited only by arena space (default 1 GB reserved, sparse).
- **Self-describing.** The ABI version, slot size and field offsets are checked on `VarLed_Attach` (C) and on attach (Python).
- **Long names** up to 4096 characters, with an ADS-compatible short form.
- **Optional** access keys, idle expiry, a text/markdown snapshot log, and an ADS bridge (`bridge/`).

## Quick start

Build and test:

    cmake -S . -B build [-DVL_SAN=address|thread] [-DADS_DIR=/path/to/ads]   # ADS_DIR enables the bridge
    cmake --build build && (cd build && ctest)

C:

    VarLed *v; VarLed_Create("game", 0, &v);                        /* or VarLed_Attach */
    uint16_t hp; VarLed_Register(v, "boss_hp", VL_I64, &hp);        /* slow path, once; cache the address */
    VarLed_SetI64(v, hp, 900); int64_t x; VarLed_GetI64(v, hp, &x); /* hot path */

Python (`python/varled.py`): `VarLed.create / attach / create_or_attach`, `register`, `set`, `get`, `reclaim_leaks`.

Rust and Java (JDK-only and JNA) clients that share one region are in `examples/README.md`. Design notes are in `docs/2026-12-07-varled-design.md`.

## Platforms

| Platform | State |
|---|---|
| Linux | Fully tested: plain, ASan+UBSan and TSan. |
| Windows, MSYS2/Cygwin | POSIX layer with `fork`, so the same suite should run unchanged. Untested. |
| Windows, native (MSVC or MinGW) | Builds via the OS shim `src/varled_os.h`. Built with Visual Studio 2026 (MSVC 19.51); a Java (JDK 25) client and a Rust client exchanged values through one region. The automated suite there is `test_dirty`, `test_longnames`, `test_register_full` and the Python test (`ctest -C Release`). The three C tests cross-compile with MinGW but have **not been executed** (wine does not start in the build sandbox). The other tests need `fork`. |

On native Windows a region is a sparse file `%TEMP%\varled-<name>.shm` that persists until `VarLed_Destroy`. Destroy fails while any process has it mapped. The DLL is `varled.dll` plus `varled.lib`. There is no janitor, flock or reclaim-on-attach on Windows.

## Lifetime of a region

A region lives until `VarLed_Destroy`, even after every process detaches, unless you turn on idle expiry (below). Use `VarLed_CreateOrAttach(name, arena_max, &v)` (Python `VarLed.create_or_attach`) to start without failing on a leftover region. Existing data is kept.

### Idle expiry (optional)

`VarLed_SetIdleTimeout(v, ms)`: when the last live attacher detaches (or its process dies) and `ms` pass with nobody attaching, the region is freed. Attaching in time cancels it. `VarLed_Detach` is the "I'm done" signal. It is off by default.

- **POSIX.** `SetIdleTimeout` starts a small detached janitor process. Don't rely on this inside a program that forbids `fork`. It watches attachers by pid, so a program that exits or is killed without calling `Detach` still lets the region expire. It removes the name only if the name still refers to the same region (checked by inode), so destroying and re-creating a region under one name is safe. It wakes about 10 times a second while the region is in use. At most one janitor runs per region.
- **Windows.** There is no janitor. The region is freed by the next `Attach` or `VarLed_SweepExpired(name)` that finds the deadline passed. If every attacher crashes, the first Attach or Sweep to notice starts the grace clock.
- **No-fork or Windows cleanup.** `varled_ctl sweep <name>...` frees expired regions. `varled_ctl watch <name>` polls until the region is freed (run it as a background reaper). `varled_ctl destroy <name>` removes one unconditionally.
- Up to 256 live handles per region (`VL_ERR_FULL` beyond that). Slots of dead processes are reclaimed automatically.

### Access keys (optional)

`VarLed_CreateKeyed / AttachKeyed / CreateOrAttachKeyed` (Python: `key="..."`). Attaching with the wrong key, or none, returns `VL_ERR_KEY`. This is a courtesy lock stored as a hash, **not a security boundary**: a process that can open the mapping can read it. The real gate is the OS. POSIX regions are created owner-only (0600), and the Windows file lives in your private `%TEMP%`.

## Long names and ADS

Variable names may be up to 4096 characters. Names of 35 characters or fewer are stored as they are. A longer name takes **one slot** under the ADS ABI 4 short form: the first 18 characters, `~`, then 16 hex digits of FNV-1a-64 over the whole name. The ADS key for the same long name is byte-identical. `VarLed_ShortenKey(name, out)` gives that form (same as `ADS_ShortenKey`).

The full text of each long name is kept in the arena and indexed by a name table in the region. Two different long names whose 64-bit hashes collide are reported as `VL_ERR_NAME_CLASH` instead of being silently merged. Register writes the name entry first and the slot second, so a crash in between leaves a harmless stale entry. Short names never touch the table. A variable that arrived through the bridge under its short form (no table entry) is still found by its long name.

`tests/test_ads_keys.c` (built with `-DADS_DIR=`) compares VarLed's short keys with the ADS ABI 4 library's and checks long names through the bridge in both directions.

## Design notes

- The registry lock is a pid word in the shared header (no pthread mutex), so a crashed registrar is detected by a dead pid and cannot wedge the region.
- Dead-writer recovery assumes a writer stuck for more than 50 ms is dead (`VL_RECOVER_MS`). The slot reports `VL_ERR_TORN` until the next write.
- The ADS bridge needs its own dedicated `VarLed_Attach` handle (see `bridge/varled_ads_bridge.h`).
- Snapshot logs escape variable names (`\n`, `\|`, and spaces in TXT as `\x20`), so a hostile name cannot forge a row.
- `VarLed_SetPublish(v, addr, 1)` on a variable that already holds a value queues that value for the bridge. A variable that has never been written queues nothing.
- Region names must be 1-63 characters with no `/` or `\`. Longer names return `VL_ERR_ARGS`. Python names containing a NUL raise `VarLedError(-8)`.

## Known limits

- **Containers and PID namespaces.** Liveness is tracked by a process token (PID-namespace id plus pid). A holder in a namespace the checker cannot see is presumed alive, so idle expiry never frees a region, and Register never steals the lock or a snapshot, from under it. If such a holder crashes, its region is not freed by expiry from outside its namespace. The namespace id comes from `/proc/self/ns/pid` (Linux). Elsewhere it is 0.
- **Containers without an init process.** The janitor is double-forked, so where PID 1 never reaps orphans its exited zombie stays until the container stops (it uses no resources beyond a pid). Run with `docker run --init`.
- **Leaked arena chunks.** A writer killed mid-write leaves its half-built value behind. When a process attaches as the only live attacher after another process has died, the arena is swept and unowned chunks return to the free list. `VarLed_ReclaimLeaks` does the same on demand and returns `VL_ERR_BUSY` if anyone else is attached. An Attach that races with a sweep waits for it. Handles in the same process count as attached, so reclaim needs a single handle.
- **Janitor and fork.** A multithreaded parent forks the janitor. The child uses only plain system calls (`stat`, `kill`, `fstat`, `flock`, `nanosleep`, `unlink`, `shm_open`) and atomics: no `malloc`, no stdio, no locks. The usual fork-in-a-threaded-program hazard therefore does not apply in practice, though it is not formally guaranteed. A separate helper program would remove even that, at the cost of having to locate it, so it is not done.
- **Unlink window.** Before removing a name, VarLed checks that it still refers to the region it freed (by inode). POSIX has no unlink-by-inode, so a gap of a few microseconds remains between the check and the unlink.
- **Half-made regions.** If a creator dies during setup, `CreateOrAttach` and `VarLed_SweepExpired` remove the leftover once it is older than 2 seconds. Plain `Attach` reports `NOT_FOUND` and plain `Create` reports `EXISTS` until then.
- **Long names over ADS** are registered under the short form without a name-table entry, so there is no clash check on that path. ADS messages carry only the short form, and the full name cannot be recovered from it. A later lookup by the full name still finds the variable.
- **Windows.** See [Platforms](#platforms). Timed idle expiry needs `varled_ctl watch <name>`, and none of the janitor, flock or reclaim tests run there.

## ABI

The current VarLed ABI version is **3**. Regions created by older builds refuse to attach (`VL_ERR_ABI`) and must be destroyed and recreated.

## Optional benchmark

POSIX, use Release: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DVL_BENCH=ON && cmake --build build && build/bench_varled 2 4`. It prints the CPU count. Compare numbers only across the same machine and build type.
