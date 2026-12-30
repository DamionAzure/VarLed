# VarLed - Variable Ledger

A daemon-free shared-memory variable store. Processes in any language register named variables and
read/write each other's. Storage only; ADS (messaging) cooperates through an optional bridge.

- 65,536 variables max, one 64-byte slot each (seqlock reads, CAS writes, many writers per variable).
- Strings/bytes live in a shared chunk arena (index-linked, Qalloc-derived); size limited only by arena space (default 1 GB reserved, sparse).
- Self-describing: ABI version, slot size and field offsets are checked at `VarLed_Attach` (C) and attach (Python).
- Optional text/markdown snapshot log; optional ADS bridge (`bridge/`).

## Architecture

### Overview

![Overview](docs/diagrams/varled-overview.svg)

### Consistent reads

![Consistent reads](docs/diagrams/varled-read-write.svg)

### ADS bridge

![ADS bridge](docs/diagrams/varled-ads-bridge.svg)

## Build and test
    cmake -S . -B build [-DVL_SAN=address|thread] [-DADS_DIR=/path/to/ads]   # ADS_DIR enables the bridge
    cmake --build build && (cd build && ctest)

## Examples
Rust, Java (JDK-only and JNA) clients that share one region: see `examples/README.md`.

## Use (C)
    VarLed *v; VarLed_Create("game", 0, &v);        /* or VarLed_Attach */
    uint16_t hp; VarLed_Register(v, "boss_hp", VL_I64, &hp);   /* slow path, once; cache the address */
    VarLed_SetI64(v, hp, 900); int64_t x; VarLed_GetI64(v, hp, &x);  /* hot path */

Python: `python/varled.py` (`VarLed.create/attach`, `register`, `set`, `get`).

## Notes
- **Platforms.** Linux is fully tested (plain, ASan+UBSan, TSan). Windows is supported in two ways:
  - *MSYS2/Cygwin* (POSIX layer, has `fork`): the exact same test suite should run unchanged. Untested.
  - *Native Windows, Visual Studio (MSVC) or MinGW*: the library and `libvarled.dll` cross-compile cleanly (verified with mingw-w64 from Linux), via the small OS shim `src/varled_os.h`; only the single-process tests are registered there (`ctest -C Release` on Visual Studio). Verified on native Windows with Visual Studio 2026 (MSVC 19.51): the library builds, and a Java (JDK 25) client and a Rust client exchanged values through one region, with the publisher already exited. Never run on real Windows. On native Windows a region is a sparse file `%TEMP%\varled-<name>.shm` (persists until `VarLed_Destroy`; Destroy fails while any process has it mapped). The DLL is `varled.dll` + `varled.lib`. That Windows path is cross-compile-checked only.
- The registry lock is a pid word in the shared header (no pthread mutex), so a crashed registrar is detected by a dead pid and cannot wedge the region.
- Dead-writer recovery assumes a writer stuck more than 50 ms is dead (`VL_RECOVER_MS`); the slot reports `VL_ERR_TORN` until the next write.
- The ADS bridge needs its own dedicated `VarLed_Attach` handle (see `bridge/varled_ads_bridge.h`).
- Design: `docs/2026-12-07-varled-design.md`; plan: `docs/superpowers/plans/`.

## Leftover regions and benchmarks

A region lives until `VarLed_Destroy`, even after every process detaches. Use `VarLed_CreateOrAttach(name, arena_max, &v)` (Python `VarLed.create_or_attach`) to start without failing on a leftover region; existing data is kept.

Optional benchmark (POSIX, use Release): `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DVL_BENCH=ON && cmake --build build && build/bench_varled 2 4`. It prints the CPU count; compare numbers only across the same machine and build type.

## Access keys and idle expiry (both optional)

- **Keys:** `VarLed_CreateKeyed / AttachKeyed / CreateOrAttachKeyed` (Python: `key="..."`). Attaching with the wrong or no key returns `VL_ERR_KEY`. This is a courtesy lock stored as a hash, not a security boundary: a process that can open the mapping can read it. The real gate is the OS: POSIX regions are created owner-only (0600) and the Windows file lives in your private `%TEMP%`.
- **Idle expiry:** `VarLed_SetIdleTimeout(v, ms)`. When the last live attacher detaches (or its process dies) and `ms` pass with nobody attaching, the region is freed. Attaching in time cancels it. `VarLed_Detach` is the "I'm done" signal. Off by default, so regions persist until `VarLed_Destroy` as before.
- **How it frees on time:** POSIX: `VarLed_SetIdleTimeout` starts a small detached janitor process (don't rely on this inside a program that forbids `fork`). It watches attachers by pid, so a program that exits or is killed without calling `Detach` still lets the region expire. It removes the name only if the name still refers to the same region (checked by inode), so destroying and re-creating a region under one name is safe. It wakes about 10 times a second while the region is in use. Windows: no reaper; the region is freed by the next `Attach` or `VarLed_SweepExpired(name)` that finds the deadline passed. If every attacher crashes, the first Attach/Sweep to notice starts the grace clock.
- Up to 256 live handles per region (`VL_ERR_FULL` beyond that); slots of dead processes are reclaimed automatically.
- **Windows / no-fork cleanup:** `varled_ctl sweep <name>...` frees expired regions, `varled_ctl watch <name>` polls until the region is freed (run it as a background "reaper" on Windows), `varled_ctl destroy <name>` removes one unconditionally.

## Long names and ADS ABI 4

Variable names may be up to 4096 characters. Names of 35 chars or fewer are stored as they are. A longer name takes **one slot** under the ADS ABI 4 short form (first 18 chars + `~` + 16 hex digits of FNV-1a-64 over the whole name), so the ADS key for the same long name is byte-identical. `VarLed_ShortenKey(name, out)` gives that form (same as `ADS_ShortenKey`).

The full text of each long name is kept in the arena and indexed by a name table in the region, so two different long names whose 64-bit hashes collide are reported as `VL_ERR_NAME_CLASH` and not silently merged. Register writes the name entry first and the slot second, so a crash in between leaves a harmless stale entry. Short names never touch the table. A variable that arrived through the bridge under its short form (no table entry) is still found by its long name.

This changed the region layout, so the VarLed ABI version is now **2**; regions created by older builds refuse to attach (`VL_ERR_ABI`) and must be destroyed and recreated. `tests/test_ads_keys.c` (built with `-DADS_DIR=`) compares VarLed's short keys with the ADS ABI 4 library's and checks long names through the bridge in both directions.

## Known limits

- **Containers and PID namespaces:** liveness is tracked by a process token (PID-namespace id + pid). A holder in a namespace the checker cannot see is presumed alive, so idle expiry never frees a region, and Register never steals the lock or a snapshot, from under it. If such a holder crashes, its region is not freed by expiry from outside its namespace. The namespace id comes from `/proc/self/ns/pid` (Linux); elsewhere it is 0.
- **Containers without an init process:** the idle-expiry janitor is double-forked, so on a system whose PID 1 never reaps orphans its exited zombie stays until the container stops (it uses no resources beyond a pid). Run with `docker run --init`.
- **Leaked arena chunks:** a writer killed mid-write leaves its half-built value behind. When a process attaches as the only live attacher after another process has died, the arena is swept automatically and unowned chunks go back to the free list (`VarLed_ReclaimLeaks` does the same on demand, and returns `VL_ERR_BUSY` if anyone else is attached). An Attach that races with a sweep waits for it. Handles in the same process count as attached, so reclaim needs a single handle.
- **Janitors:** at most one idle-expiry janitor runs per region (it holds an flock the kernel drops if it dies). A multithreaded parent forks it. The fork child uses only plain system calls (`stat`, `kill`, `fstat`, `flock`, `nanosleep`, `unlink`, `shm_open`) and atomics: no `malloc`, no stdio, no locks. So the usual fork-in-a-threaded-program hazard does not apply in practice, though it is not formally guaranteed. Starting a separate helper process instead would remove even that, at the cost of having to locate it, so it is not done.
- **Unlink window:** before removing a name, VarLed checks the name still refers to the region it freed (by inode). POSIX has no unlink-by-inode, so a gap of a few microseconds remains between that check and the unlink.
- **Half-made regions:** if a creator dies during setup, `CreateOrAttach` and `VarLed_SweepExpired` remove the leftover once it is older than 2 seconds (never while younger, in case the creator is just slow). Plain `Attach` still reports `NOT_FOUND` and plain `Create` `EXISTS` until then.
- **Long names that arrive over ADS** are registered under the short form without a name-table entry, so there is no clash check on that path. ADS messages carry only the short form and the full name cannot be recovered from it, so this cannot be fixed on the VarLed side. A later Lookup by the full name still finds the variable.
- **Windows:** the Windows branch is syntax-checked with MinGW and was built and used by hand with MSVC. The automated suite there is `test_dirty`, `test_longnames`, `test_register_full` and the Python test (run `ctest -C Release`); the other tests use `fork`/POSIX calls. The three C tests are cross-compiled with MinGW but have not been executed (wine does not start in the build sandbox). Timed idle expiry needs `varled_ctl watch <name>` there, and none of the janitor, flock or reclaim-on-attach tests run on Windows.
- Snapshot logs escape variable names (`\n`, `\|`, spaces in TXT as `\x20`) so a hostile name cannot forge a row.
- ABI version is **3**. Regions from older builds refuse to attach and must be recreated.

## Small behaviors worth knowing

- Region names must be 1-63 characters with no `/` or `\`; longer names used to be silently truncated, so two long names could share one region. They now return `VL_ERR_ARGS`.
- `VarLed_SetPublish(v, addr, 1)` on a variable that already holds a value queues that value for the bridge (it used to sync only on the next write). A variable that has never been written queues nothing.
- Python names containing a NUL character raise `VarLedError(-8)` (C would have used the text before the NUL).

## Shared-memory atomics

Atomics in a shared region must be lock-free: a compiler's fallback lock would live in each process, not in the region, and
processes would stop excluding each other. `varled_internal.h` therefore refuses to compile unless 8/16/32/64-bit atomics
are always lock-free (`ATOMIC_*_LOCK_FREE == 2`; on MSVC the check is "building for x64 or ARM64", because its `<stdatomic.h>` doesn't report the macros as 2), atomic types have no extra size, and every section of the region starts on a
64-byte boundary. Attach also rejects a mapping whose base is not 64-byte aligned. Targets without always-lock-free 64-bit
atomics (for example 32-bit MIPS, riscv32 without the A extension) fail at build time. `test_atomics` checks real mapped addresses.

`test_reclaim_crash` SIGKILLs a process at random points inside a reclaim sweep (120 rounds, ~95% land mid-sweep) and checks
that the next attach recovers, no variable's data changes, and new allocations never alias live data.
