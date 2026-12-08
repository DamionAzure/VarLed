use std::{env, fs, path::PathBuf};

fn main() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    // Find the folder that actually CONTAINS the library: $VARLED_LIB_DIR, else the CMake build dir
    // (multi-config generators such as Visual Studio put it in build/Release or build/Debug).
    let has_lib = |d: &PathBuf| {
        ["varled.lib", "libvarled.dll.a", "libvarled.so", "libvarled.dylib"].iter().any(|n| d.join(n).exists())
    };
    let lib_dir = env::var_os("VARLED_LIB_DIR").map(PathBuf::from).unwrap_or_else(|| {
        let cands = ["../../build/Release", "../../build", "../../build/Debug", "../../build/RelWithDebInfo",
                     "../../VarLed/build/Release", "../../VarLed/build"];
        cands.iter().map(|r| manifest.join(r)).find(|d| has_lib(d)).unwrap_or_else(|| {
            panic!("could not find the VarLed library (varled.lib / libvarled.so). Build VarLed first, \
                    or set VARLED_LIB_DIR to the folder containing it (e.g. ...\\build\\Release).")
        })
    });
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:rustc-link-lib=dylib=varled");
    println!("cargo:rerun-if-env-changed=VARLED_LIB_DIR");

    let os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if os == "windows" {
        // Windows finds DLLs next to the .exe (or on PATH). Copy varled.dll beside the built binary
        // so `cargo run` works without touching PATH (otherwise: exit code 0xc0000135).
        let out = PathBuf::from(env::var("OUT_DIR").unwrap());
        if let Some(profile_dir) = out.ancestors().nth(3) {
            for name in ["varled.dll", "libvarled.dll"] {
                let src = lib_dir.join(name);
                if src.exists() { let _ = fs::copy(&src, profile_dir.join(name)); }
            }
        }
    } else {
        // Linux/macOS: bake the lib dir into the binary so LD_LIBRARY_PATH is not needed.
        if let Ok(abs) = fs::canonicalize(&lib_dir) {
            println!("cargo:rustc-link-arg=-Wl,-rpath,{}", abs.display());
        }
    }
}
