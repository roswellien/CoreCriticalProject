//! gamez.zbd to the five JSON files unzbd writes, and back, for the page. Memory is handed over by pointer: the page
//! calls `alloc`, copies a file in, calls `gamez_unpack` or `gamez_pack`, reads each result with `out_ptr`/`out_len`
//! (or the message with `err_ptr`/`err_len` when the call returned non-zero), and frees what it allocated.
use mech3ax_api_types::gamez::GameZ;
use mech3ax_common::io_ext::{CountingReader, CountingWriter};
use mech3ax_gamez::gamez;
use std::cell::RefCell;
use std::io::Cursor;

thread_local! {
    static OUT: RefCell<Vec<Vec<u8>>> = const { RefCell::new(Vec::new()) };
    static ERR: RefCell<String> = const { RefCell::new(String::new()) };
}

fn fail(what: impl std::fmt::Debug) -> i32 {
    ERR.with(|e| *e.borrow_mut() = format!("{what:?}"));
    1
}

fn hook() {
    std::panic::set_hook(Box::new(|info| {
        ERR.with(|e| *e.borrow_mut() = format!("internal error: {info}"));
    }));
}

#[unsafe(no_mangle)]
pub extern "C" fn alloc(n: usize) -> *mut u8 {
    let mut v = Vec::<u8>::with_capacity(n.max(1));
    let p = v.as_mut_ptr();
    std::mem::forget(v);
    p
}

/// # Safety
/// `p` and `n` must be a pointer from `alloc(n)` not yet freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn dealloc(p: *mut u8, n: usize) {
    drop(unsafe { Vec::from_raw_parts(p, 0, n.max(1)) });
}

#[unsafe(no_mangle)]
pub extern "C" fn out_ptr(i: usize) -> *const u8 {
    OUT.with(|o| o.borrow().get(i).map_or(std::ptr::null(), |v| v.as_ptr()))
}

#[unsafe(no_mangle)]
pub extern "C" fn out_len(i: usize) -> usize {
    OUT.with(|o| o.borrow().get(i).map_or(0, |v| v.len()))
}

#[unsafe(no_mangle)]
pub extern "C" fn out_free() {
    OUT.with(|o| o.borrow_mut().clear());
}

#[unsafe(no_mangle)]
pub extern "C" fn err_ptr() -> *const u8 {
    ERR.with(|e| e.borrow().as_ptr())
}

#[unsafe(no_mangle)]
pub extern "C" fn err_len() -> usize {
    ERR.with(|e| e.borrow().len())
}

/// Reads a MechWarrior 3 gamez.zbd; outputs 0..4 are metadata, textures, materials, models and nodes, as the JSON
/// unzbd writes (serde_json's pretty form). Returns 0, or 1 with the message.
///
/// # Safety
/// `ptr` and `len` must be a buffer from `alloc` that holds the file.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn gamez_unpack(ptr: *const u8, len: usize) -> i32 {
    hook();
    out_free();
    let bytes = unsafe { std::slice::from_raw_parts(ptr, len) };
    let mut read = CountingReader::new(Cursor::new(bytes));
    let gamez = match gamez::mw::read_gamez(&mut read) {
        Ok(g) => g,
        Err(e) => return fail(e),
    };
    let mut outs = Vec::new();
    for value in [
        serde_json::to_vec_pretty(&gamez.metadata),
        serde_json::to_vec_pretty(&gamez.textures),
        serde_json::to_vec_pretty(&gamez.materials),
        serde_json::to_vec_pretty(&gamez.models),
        serde_json::to_vec_pretty(&gamez.nodes),
    ] {
        match value {
            Ok(v) => outs.push(v),
            Err(e) => return fail(e),
        }
    }
    OUT.with(|o| *o.borrow_mut() = outs);
    0
}

/// Writes a gamez.zbd from the five JSON files; `ptrs` is five (pointer, length) pairs of u32 in the order metadata,
/// textures, materials, models, nodes. Output 0 is the file. Returns 0, or 1 with the message.
///
/// # Safety
/// `ptrs` must point at ten u32 that describe buffers from `alloc`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn gamez_pack(ptrs: *const u32) -> i32 {
    hook();
    out_free();
    let p = unsafe { std::slice::from_raw_parts(ptrs, 10) };
    let part = |i: usize| unsafe { std::slice::from_raw_parts(p[2 * i] as *const u8, p[2 * i + 1] as usize) };
    macro_rules! json {
        ($i:expr, $name:literal) => {
            match serde_json::from_slice(part($i)) {
                Ok(v) => v,
                Err(e) => return fail(format!("{} isn't what rezbd reads: {e}", $name)),
            }
        };
    }
    let gamez = GameZ {
        metadata: json!(0, "metadata.json"),
        textures: json!(1, "textures.json"),
        materials: json!(2, "materials.json"),
        models: json!(3, "models.json"),
        nodes: json!(4, "nodes.json"),
    };
    let mut write = CountingWriter::new(Vec::new(), 0);
    if let Err(e) = gamez::mw::write_gamez(&mut write, &gamez) {
        return fail(e);
    }
    OUT.with(|o| *o.borrow_mut() = vec![write.into_inner()]);
    0
}
