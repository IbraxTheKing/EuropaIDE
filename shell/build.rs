//! Liaison du Core C++ pour `cargo test`.
//!
//! Dans la compilation CMake, Corrosion passe lui-même les bibliothèques du
//! Core à rustc. Pour les tests unitaires lancés par ctest (`shell.unit`),
//! CMake définit `EUROPA_CORE_LINK` : chemins des bibliothèques statiques,
//! séparés par `|`, dans l'ordre de liaison. Sans cette variable, rien n'est
//! lié : seuls les tests qui n'appellent pas le Core peuvent alors tourner.
//! `EUROPA_CORE_LINK_ARGS` ajoute des arguments d'édition de liens (runtimes
//! des sanitizers quand le Core est instrumenté).

use std::env;
use std::path::Path;

fn main() {
    println!("cargo:rerun-if-env-changed=EUROPA_CORE_LINK");
    println!("cargo:rerun-if-env-changed=EUROPA_CORE_LINK_ARGS");
    for arg in env::var("EUROPA_CORE_LINK_ARGS").unwrap_or_default().split('|').filter(|a| !a.is_empty()) {
        println!("cargo:rustc-link-arg={arg}");
    }
    let Ok(libs) = env::var("EUROPA_CORE_LINK") else { return };
    let msvc = env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc");
    for lib in libs.split('|').filter(|l| !l.is_empty()) {
        let path = Path::new(lib);
        let (Some(dir), Some(stem)) = (path.parent(), path.file_stem()) else { continue };
        let stem = stem.to_string_lossy();
        let name = if msvc { stem.as_ref() } else { stem.strip_prefix("lib").unwrap_or(&stem) };
        println!("cargo:rustc-link-search=native={}", dir.display());
        println!("cargo:rustc-link-lib=static={name}");
        println!("cargo:rerun-if-changed={lib}");
    }
    match env::var("CARGO_CFG_TARGET_OS").as_deref() {
        Ok("macos") => println!("cargo:rustc-link-lib=dylib=c++"),
        Ok("linux") => println!("cargo:rustc-link-lib=dylib=stdc++"),
        _ => {}
    }
}
