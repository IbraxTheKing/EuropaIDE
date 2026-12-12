//! Dossiers ouverts récemment (page d'accueil), dans le dossier de
//! configuration de l'utilisateur :
//! `%APPDATA%\EuropaIDE`, `~/Library/Application Support/EuropaIDE` ou
//! `$XDG_CONFIG_HOME/europaide`.

use std::path::{Path, PathBuf};

use serde_json::Value;

const MAX: usize = 12;

pub fn config_dir() -> Option<PathBuf> {
    if let Ok(d) = std::env::var("EUROPA_CONFIG_DIR") {
        return Some(PathBuf::from(d));
    }
    if cfg!(windows) {
        std::env::var_os("APPDATA").map(|d| PathBuf::from(d).join("EuropaIDE"))
    } else if cfg!(target_os = "macos") {
        std::env::var_os("HOME").map(|h| PathBuf::from(h).join("Library/Application Support/EuropaIDE"))
    } else {
        std::env::var_os("XDG_CONFIG_HOME")
            .map(PathBuf::from)
            .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
            .map(|d| d.join("europaide"))
    }
}

fn file() -> Option<PathBuf> {
    config_dir().map(|d| d.join("recent.json"))
}

/// Dossiers (et fichiers d'espace de travail) récents qui existent encore,
/// le plus récent d'abord.
pub fn folders() -> Vec<PathBuf> {
    let Some(text) = file().and_then(|f| std::fs::read_to_string(f).ok()) else { return Vec::new() };
    let v: Value = serde_json::from_str(&text).unwrap_or(Value::Null);
    v.get("folders")
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .filter_map(Value::as_str)
        .map(PathBuf::from)
        .filter(|p| p.is_dir() || (p.is_file() && crate::workspace::WorkspaceSpec::is_workspace_file(p)))
        .collect()
}

/// Place `folder` en tête des récents.
pub fn add_folder(folder: &Path) {
    let Some(f) = file() else { return };
    let mut list = folders();
    list.retain(|p| p != folder);
    list.insert(0, folder.to_path_buf());
    list.truncate(MAX);
    let v = serde_json::json!({ "folders": list.iter().map(|p| p.display().to_string()).collect::<Vec<_>>() });
    if let Some(dir) = f.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    let _ = std::fs::write(f, serde_json::to_string_pretty(&v).unwrap_or_default());
}
