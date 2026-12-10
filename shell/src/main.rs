//! Point d'entree d'EuropaIDE. Pour l'instant : verifie le lien avec le Core C++.
//! La fenetre NativeUI arrivera quand le sous-module NativeUI sera ajoute.

mod core_ffi;

use std::process::ExitCode;

fn main() -> ExitCode {
    let selftest = std::env::args().any(|a| a == "--selftest");

    let abi = core_ffi::abi_version();
    if abi != core_ffi::EXPECTED_ABI_VERSION {
        eprintln!("ABI du Core incompatible : {abi}, attendue {}", core_ffi::EXPECTED_ABI_VERSION);
        return ExitCode::from(3);
    }

    println!("EuropaIDE {} (ABI du Core {abi})", core_ffi::version());

    if selftest {
        let code = core_ffi::selftest();
        if code != 0 {
            eprintln!("selftest du Core en echec (code {code})");
            return ExitCode::FAILURE;
        }
        println!("selftest du Core : OK");
    }
    ExitCode::SUCCESS
}
