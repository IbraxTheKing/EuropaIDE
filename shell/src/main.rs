//! Point d'entrée d'EuropaIDE : vérifie le Core C++, puis ouvre la fenêtre.
//!
//! ```text
//! europa-shell [dossier|x.europa-workspace [fichier…]]   ouvre le dossier (par défaut : dossier
//!                                     courant) et les fichiers donnés
//! europa-shell --selftest    vérifie le lien avec le Core, sans fenêtre
//! ```

mod core_ffi;
mod highlight;
mod lsp;
mod mods;
mod recent;
mod session;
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
    println!("EuropaIDE {} (Core {core_version}, ABI {abi})", env!("EUROPA_APP_VERSION"));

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
    // Un fichier .europa-workspace ouvre un espace de travail multi-dossiers.
    let spec = if workspace::WorkspaceSpec::is_workspace_file(&root) && root.is_file() {
        match workspace::WorkspaceSpec::load(&root) {
            Ok(s) => s,
            Err(e) => {
                eprintln!("{e}");
                return ExitCode::from(2);
            }
        }
    } else if root.is_dir() {
        workspace::WorkspaceSpec::folder(&root)
    } else {
        eprintln!("{} n'est ni un dossier ni un espace de travail (.{})", root.display(), workspace::WORKSPACE_EXT);
        return ExitCode::from(2);
    };
    let root = spec.folders[0].clone();

    // Mêmes icônes et polices sur tous les OS (avant la création de l'interface).
    ui::look::install();
    let app = nativeui::Application::new("org.europaide.EuropaIDE");
    ui::install_styles();
    let workbench = ui::Workbench::with_workspace(spec, core_version);
    let files: Vec<PathBuf> = paths.collect();
    // Sans fichier demandé : les fichiers de la dernière fois sur ce dossier.
    if files.is_empty() {
        workbench.restore_session();
    }
    for f in files {
        let f = if f.is_absolute() { f } else { root.join(f) };
        workbench.open(&f);
    }
    workbench.show();
    app.exec();
    workbench.save_session();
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
