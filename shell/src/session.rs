//! Session de travail par dossier : fichiers ouverts, onglet actif et
//! position du curseur, rouverts au prochain lancement sur le même dossier
//! (paramètre `editor.restoreSession`, activé par défaut).
//!
//! Fichier `sessions.json` du dossier de configuration (à côté de
//! `recent.json`), une entrée par dossier ou espace de travail.

use std::path::{Path, PathBuf};

use serde_json::{json, Value};

/// Dossiers retenus au plus (les plus récents).
const MAX: usize = 40;

#[derive(Clone, Debug, PartialEq, Default)]
pub struct Session {
    /// Fichiers dans l'ordre des onglets, avec ligne et colonne (à partir de 1).
    pub files: Vec<(PathBuf, usize, usize)>,
    pub active: Option<PathBuf>,
}

fn file() -> Option<PathBuf> {
    crate::recent::config_dir().map(|d| d.join("sessions.json"))
}

fn read_all(file: &Path) -> Value {
    std::fs::read_to_string(file).ok().and_then(|t| serde_json::from_str(&t).ok()).filter(Value::is_object).unwrap_or_else(|| json!({}))
}

fn key(location: &Path) -> String {
    location.display().to_string()
}

/// Session enregistrée pour `location` ; seuls les fichiers qui existent
/// encore sont rendus.
pub fn load(location: &Path) -> Option<Session> {
    load_from(&file()?, location)
}

fn load_from(file: &Path, location: &Path) -> Option<Session> {
    let all = read_all(file);
    let s = all.get("sessions")?.get(key(location))?;
    let files: Vec<(PathBuf, usize, usize)> = s
        .get("files")?
        .as_array()?
        .iter()
        .filter_map(|f| {
            let p = PathBuf::from(f.get("path")?.as_str()?);
            let line = f.get("line").and_then(Value::as_u64).unwrap_or(1) as usize;
            let column = f.get("column").and_then(Value::as_u64).unwrap_or(1) as usize;
            p.is_file().then_some((p, line, column))
        })
        .collect();
    let active = s.get("active").and_then(Value::as_str).map(PathBuf::from).filter(|a| files.iter().any(|f| &f.0 == a));
    Some(Session { files, active })
}

/// Enregistre la session de `location` (la plus récente en tête).
pub fn save(location: &Path, session: &Session) -> Result<(), String> {
    let Some(path) = file() else { return Err("dossier de configuration introuvable".into()) };
    save_to(&path, location, session)
}

fn save_to(path: &Path, location: &Path, session: &Session) -> Result<(), String> {
    let mut all = read_all(path);
    let mut order: Vec<String> = all.get("order").and_then(Value::as_array).into_iter().flatten().filter_map(|v| v.as_str().map(str::to_string)).collect();
    let k = key(location);
    order.retain(|o| o != &k);
    order.insert(0, k.clone());
    let mut sessions = all.get("sessions").cloned().filter(Value::is_object).unwrap_or_else(|| json!({}));
    sessions[&k] = json!({
        "files": session.files.iter().map(|(p, l, c)| json!({"path": p.display().to_string(), "line": l, "column": c})).collect::<Vec<_>>(),
        "active": session.active.as_ref().map(|a| a.display().to_string()),
    });
    for old in order.split_off(order.len().min(MAX)) {
        if let Some(o) = sessions.as_object_mut() {
            o.remove(&old);
        }
    }
    all = json!({"order": order, "sessions": sessions});
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    std::fs::write(path, serde_json::to_string_pretty(&all).map_err(|e| e.to_string())?).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::TempDir;

    #[test]
    fn sessions_round_trip_per_folder() {
        let d = TempDir::new();
        let f = d.0.join("cfg").join("sessions.json");
        let a = d.0.join("a.txt");
        std::fs::write(&a, "x").unwrap();
        let s = Session { files: vec![(a.clone(), 3, 7), (d.0.join("parti.txt"), 1, 1)], active: Some(a.clone()) };
        save_to(&f, &d.0, &s).unwrap();
        let back = load_from(&f, &d.0).unwrap();
        assert_eq!(back.files, vec![(a.clone(), 3, 7)], "les fichiers disparus sont oubliés");
        assert_eq!(back.active, Some(a));
        assert!(load_from(&f, &d.0.join("autre")).is_none());
    }
}
