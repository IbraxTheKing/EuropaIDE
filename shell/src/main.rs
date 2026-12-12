//! Point d'entrée d'EuropaIDE : vérifie le Core C++, puis ouvre la fenêtre.
//!
//! ```text
//! europa-shell [dossier [fichier…]]   ouvre le dossier (par défaut : dossier
//!                                     courant) et les fichiers donnés
//! europa-shell --selftest    vérifie le lien avec le Core, sans fenêtre
//! ```

mod codedoc;
mod core_ffi;
mod highlight;
mod lsp;
mod mods;
mod recent;
mod ui;
mod workspace;

#[cfg(test)]
mod testutil;

use std::path::PathBuf;
use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let selftest = args.iter().any(|a| a == "--selftest");

    let abi = core_ffi::abi_version();
    if abi != core_ffi::EXPECTED_ABI_VERSION {
        eprintln!("ABI du Core incompatible : {abi}, attendue {}", core_ffi::EXPECTED_ABI_VERSION);
        return ExitCode::from(3);
    }
    let core_version = core_ffi::version();
    println!("EuropaIDE {} (Core {core_version}, ABI {abi})", env!("CARGO_PKG_VERSION"));

    if selftest {
        let code = core_ffi::selftest();
        if code != 0 {
            eprintln!("selftest du Core en échec (code {code})");
            return ExitCode::FAILURE;
        }
        println!("selftest du Core : OK");
        return ExitCode::SUCCESS;
    }

    let mut paths = args.iter().filter(|a| !a.starts_with("--")).map(PathBuf::from);
    let root = paths.next().unwrap_or_else(default_root);
    let root = workspace::canonical(&root);
    if !root.is_dir() {
        eprintln!("{} n'est pas un dossier", root.display());
        return ExitCode::from(2);
    }

    let app = nativeui::Application::new("org.europaide.EuropaIDE");
    let workbench = ui::Workbench::new(root.clone(), core_version);
    for f in paths {
        let f = if f.is_absolute() { f } else { root.join(f) };
        workbench.open(&f);
    }
    workbench.show();
    app.exec();
    workbench.shutdown_mods();
    ExitCode::SUCCESS
}

/// Dossier ouvert sans argument : le dossier courant, sauf quand l'IDE est
/// lancé depuis un raccourci (menu Démarrer, Dock), qui le place dans son
/// dossier d'installation ou à la racine : on ouvre alors le dossier personnel.
fn default_root() -> PathBuf {
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    let cwd_c = workspace::canonical(&cwd);
    let exe_dir = std::env::current_exe().ok().map(|e| workspace::canonical(&e)).and_then(|e| e.parent().map(PathBuf::from));
    let launched_from_shortcut = cwd_c.parent().is_none()
        || exe_dir.as_ref().is_some_and(|d| cwd_c == *d || d.parent() == Some(cwd_c.as_path()));
    if launched_from_shortcut {
        let home = std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" });
        if let Some(home) = home.map(PathBuf::from).filter(|h| h.is_dir()) {
            return home;
        }
    }
    cwd
}
