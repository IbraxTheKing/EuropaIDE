//! Liaisons vers l'API C du Core (core/capi/include/europa_core.h).
//! Ecrites a la main tant qu'elles sont courtes ; bindgen prendra le relais
//! dans une crate europa-core-sys quand l'API grandira.

use std::ffi::{c_char, CStr};

pub const EXPECTED_ABI_VERSION: u32 = 1;

extern "C" {
    fn europa_core_abi_version() -> u32;
    fn europa_core_version() -> *const c_char;
    fn europa_core_selftest() -> i32;
}

pub fn abi_version() -> u32 {
    // SAFETY: fonction C sans argument ni etat partage.
    unsafe { europa_core_abi_version() }
}

pub fn version() -> String {
    // SAFETY: le Core renvoie une chaine statique terminee par zero.
    unsafe { CStr::from_ptr(europa_core_version()) }.to_string_lossy().into_owned()
}

pub fn selftest() -> i32 {
    // SAFETY: fonction C sans argument ; aucune exception ne traverse la frontiere.
    unsafe { europa_core_selftest() }
}
