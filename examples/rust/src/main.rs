use std::{env, ffi::CString, os::raw::{c_char, c_int, c_void}, ptr};

const VL_OK: c_int = 0;
const VL_I64: c_int = 1;
const VL_F64: c_int = 2;
const VL_STRING: c_int = 4;

#[link(name = "varled")]
extern "C" {
    fn VarLed_Create(name: *const c_char, arena_max_bytes: u64, out: *mut *mut c_void) -> c_int;
    fn VarLed_CreateOrAttach(name: *const c_char, arena_max_bytes: u64, out: *mut *mut c_void) -> c_int;
    fn VarLed_Attach(name: *const c_char, out: *mut *mut c_void) -> c_int;
    fn VarLed_Detach(v: *mut c_void);
    fn VarLed_Destroy(name: *const c_char) -> c_int;
    fn VarLed_Register(v: *mut c_void, name: *const c_char, type_: c_int, addr: *mut u16) -> c_int;
    fn VarLed_Lookup(v: *mut c_void, name: *const c_char, addr: *mut u16) -> c_int;
    fn VarLed_SetI64(v: *mut c_void, addr: u16, value: i64) -> c_int;
    fn VarLed_GetI64(v: *mut c_void, addr: u16, value: *mut i64) -> c_int;
    fn VarLed_SetF64(v: *mut c_void, addr: u16, value: f64) -> c_int;
    fn VarLed_GetF64(v: *mut c_void, addr: u16, value: *mut f64) -> c_int;
    fn VarLed_SetBytes(v: *mut c_void, addr: u16, data: *const c_void, len: u64) -> c_int;
    fn VarLed_GetBytes(v: *mut c_void, addr: u16, out: *mut c_void, cap: u64, len: *mut u64) -> c_int;
}

fn check(rc: c_int, operation: &str) {
    if rc != VL_OK { panic!("{operation} failed: VarLed error {rc}"); }
}
fn cstr(s: &str) -> CString { CString::new(s).expect("string contains an interior NUL byte") }

struct Region(*mut c_void);
impl Drop for Region { fn drop(&mut self) { unsafe { if !self.0.is_null() { VarLed_Detach(self.0); } } } }

fn open(name: &str, create: bool) -> Region {
    let n = cstr(name);
    let mut handle = ptr::null_mut();
    let rc = unsafe {
        if create { VarLed_CreateOrAttach(n.as_ptr(), 0, &mut handle) }
        else { VarLed_Attach(n.as_ptr(), &mut handle) }
    };
    check(rc, if create { "VarLed_CreateOrAttach" } else { "VarLed_Attach" });
    Region(handle)
}
fn register(v: &Region, name: &str, ty: c_int) -> u16 {
    let n = cstr(name); let mut addr = 0;
    check(unsafe { VarLed_Register(v.0, n.as_ptr(), ty, &mut addr) }, "VarLed_Register");
    addr
}
fn lookup(v: &Region, name: &str) -> u16 {
    let n = cstr(name); let mut addr = 0;
    check(unsafe { VarLed_Lookup(v.0, n.as_ptr(), &mut addr) }, "VarLed_Lookup");
    addr
}
fn publish(name: &str) {
    let v = open(name, true);
    let counter = register(&v, "counter", VL_I64);
    let temperature = register(&v, "temperature", VL_F64);
    let status = register(&v, "status", VL_STRING);
    check(unsafe { VarLed_SetI64(v.0, counter, 42) }, "VarLed_SetI64");
    check(unsafe { VarLed_SetF64(v.0, temperature, 23.75) }, "VarLed_SetF64");
    let message = b"published by Rust";
    check(unsafe { VarLed_SetBytes(v.0, status, message.as_ptr().cast(), message.len() as u64) }, "VarLed_SetBytes");
    println!("Rust published to region '{name}'.");
}
fn read(name: &str) {
    let v = open(name, false);
    let counter = lookup(&v, "counter");
    let temperature = lookup(&v, "temperature");
    let status = lookup(&v, "status");
    let mut i = 0i64; let mut f = 0f64; let mut len = 0u64;
    check(unsafe { VarLed_GetI64(v.0, counter, &mut i) }, "VarLed_GetI64");
    check(unsafe { VarLed_GetF64(v.0, temperature, &mut f) }, "VarLed_GetF64");
    let mut bytes = vec![0u8; 4096];
    check(unsafe { VarLed_GetBytes(v.0, status, bytes.as_mut_ptr().cast(), bytes.len() as u64, &mut len) }, "VarLed_GetBytes");
    bytes.truncate(len as usize);
    println!("Rust read: counter={i}, temperature={f}, status={}", String::from_utf8_lossy(&bytes));
}
fn destroy(name: &str) {
    let n = cstr(name);
    check(unsafe { VarLed_Destroy(n.as_ptr()) }, "VarLed_Destroy");
    println!("Destroyed region '{name}'.");
}
fn main() {
    let args: Vec<String> = env::args().collect();
    let command = args.get(1).map(String::as_str).unwrap_or("read");
    let name = args.get(2).map(String::as_str).unwrap_or("cross_language_demo");
    match command { "publish" => publish(name), "read" => read(name), "destroy" => destroy(name),
        _ => { eprintln!("Usage: cargo run -- <publish|read|destroy> [region-name]"); std::process::exit(2); } }
}
