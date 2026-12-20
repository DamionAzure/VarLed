# VarLed cross-language examples (Rust, Java x2)

All three clients use the same region schema, so any language can publish and any can read:

| Name | Type | Meaning |
|---|---|---|
| `counter` | `VL_I64` | 64-bit integer |
| `temperature` | `VL_F64` | 64-bit float |
| `status` | `VL_STRING` | UTF-8 bytes (length-delimited) |

Each client takes `publish|read|destroy <region>`. Use a new region name per `publish`
(`VarLed_Create` never overwrites), and `destroy` only after every client has detached.

## 0. Build the library (from the repo root)
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build
Linux/macOS/WSL/MSYS2 give `build/libvarled.so`. Native Windows gives `varled.dll` + `varled.lib`:
- Visual Studio (MSVC): `cmake -S . -B build` then `cmake --build build --config Release`, DLL in `build\Release\`.
  (VarLed turns on MSVC's C11 atomics itself. Needs a recent Visual Studio; not yet tested on one by the author.)
- MinGW: DLL directly in `build\`.

## 1. Rust  (`examples/rust`)
    cargo run -- publish demo1
    cargo run -- read demo1
Needs no `LD_LIBRARY_PATH`/`PATH`: `build.rs` bakes in an rpath on Linux and copies `varled.dll` next to the
exe on Windows. Set `VARLED_LIB_DIR` if your build folder is elsewhere. Windows: use the **GNU** Rust target
(`rustup default stable-x86_64-pc-windows-gnu`) if the MSVC linker rejects the MinGW-built `varled.lib`.

## 2. Java, JDK only  (`examples/java-ffm`)  recommended: no Maven, no JNA
JDK 21 (preview flags) or 22+ (drop `--enable-preview --source 21`):
    java --enable-preview --source 21 --enable-native-access=ALL-UNNAMED -Dvarled.lib=../../build/libvarled.so VarLedFfm.java publish demo2
    java --enable-preview --source 21 --enable-native-access=ALL-UNNAMED -Dvarled.lib=../../build/libvarled.so VarLedFfm.java read demo1
On Windows use `-Dvarled.lib=..\..\build\Release\varled.dll` (MSVC) or `..\..\build\varled.dll` (MinGW).

## 3. Java with JNA  (`examples/java`)  needs Maven + internet for JNA
    mvn compile exec:java -Djna.library.path=../../build -Dexec.args="read demo1"
JNA loads `varled` as `varled.dll` on Windows, which is why the DLL is now named that.

## 4. Live system monitor  (`examples/live/sysmon.py`, Python only, no extra packages)
Two kinds of independent process share one region, with no server and no sockets:

    python sysmon.py publish                 # terminal 1: writes this machine's real CPU / memory ~10x per second
    python sysmon.py watch                   # terminal 2 (and 3, 4 ...): live dashboard, any number of them

Start either side first, stop and restart either: the dashboard waits for a publisher, and shows STALE if the publisher dies.
Add `--key secret` to both sides to lock the region (a dashboard with the wrong key is refused with VL_ERR_KEY).
The publisher sets a 15 s idle timeout, so the region frees itself after everyone is gone (POSIX; on Windows the next
`publish` re-attaches to a leftover region, or run `varled_ctl destroy sysmon`). The library is found automatically in
`build/`, `build/Release/`; otherwise set `VARLED_LIB`. Windows: use a terminal that renders Unicode (Windows Terminal).

## Region lifetime
A region outlives the process that created it: a file in `/dev/shm` on Linux, a file in `%TEMP%` on Windows
(`varled-<name>.shm`). It stays until `destroy`. On Windows, `destroy` fails while any process has it mapped.
