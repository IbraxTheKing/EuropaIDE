//! Hôte des Mods du Core (`europa::mods`), vu depuis l'interface.
//!
//! Le Core lance les Mods dans leurs propres processus et dialogue avec eux ;
//! l'interface lui envoie des messages JSON ([`ModHost::post`]) et relève ses
//! évènements ([`ModHost::poll`]) sur le thread UI, à intervalle régulier.
//! Format des messages : `docs/mods/protocole.md`.

use std::ffi::{c_char, CStr, CString};
use std::path::{Path, PathBuf};

use serde_json::{json, Value};

#[repr(C)]
struct RawHost {
    _private: [u8; 0],
}

extern "C" {
    fn europa_mods_new(config: *const c_char) -> *mut RawHost;
    fn europa_mods_free(h: *mut RawHost);
    fn europa_mods_start(h: *mut RawHost);
    fn europa_mods_post(h: *mut RawHost, message: *const c_char);
    fn europa_mods_poll(h: *mut RawHost) -> *mut c_char;
    fn europa_string_free(s: *mut c_char);
    fn europa_when_evaluate(clause: *const c_char, context: *const c_char) -> i32;
}

/// Clause « when » d'un menu, d'un raccourci ou d'une vue, évaluée par le
/// Core sur `context` (objet JSON). Illisible : fausse.
pub fn when(clause: &str, context: &Value) -> bool {
    if clause.trim().is_empty() {
        return true;
    }
    let (Ok(c), Ok(ctx)) = (CString::new(clause), CString::new(context.to_string())) else { return false };
    // SAFETY: deux chaînes terminées par zéro, lues seulement pendant l'appel.
    unsafe { europa_when_evaluate(c.as_ptr(), ctx.as_ptr()) == 1 }
}

pub struct ModHost {
    raw: *mut RawHost,
}

/// Configuration de l'hôte.
pub struct Config {
    pub mod_dirs: Vec<PathBuf>,
    pub workspace: PathBuf,
    /// Autres dossiers de l'espace de travail.
    pub folders: Vec<PathBuf>,
    pub disabled: Vec<String>,
    pub settings: Value,
    /// Fichiers de paramètres (utilisateur, projet) : le Core les lit
    /// lui-même, applique les schémas des Mods et y écrit leurs changements.
    pub settings_files: Option<(PathBuf, PathBuf)>,
}

impl ModHost {
    pub fn new(config: &Config) -> Option<Self> {
        let cfg = json!({
            "modDirs": config.mod_dirs.iter().map(|p| p.to_string_lossy()).collect::<Vec<_>>(),
            "workspace": config.workspace.to_string_lossy(),
            "folders": config.folders.iter().map(|p| p.to_string_lossy()).collect::<Vec<_>>(),
            "disabled": config.disabled,
            "settings": config.settings,
            "settingsFiles": config.settings_files.as_ref().map(|(user, ws)| json!({
                "user": user.to_string_lossy(),
                "workspace": ws.to_string_lossy(),
            })),
        });
        let c = CString::new(cfg.to_string()).ok()?;
        // SAFETY: chaîne C valide ; le Core ne garde pas le pointeur.
        let raw = unsafe { europa_mods_new(c.as_ptr()) };
        (!raw.is_null()).then_some(Self { raw })
    }

    /// Découvre et active les Mods (en arrière-plan, dans le Core).
    pub fn start(&self) {
        // SAFETY: `raw` est valide pendant toute la vie de `self`.
        unsafe { europa_mods_start(self.raw) }
    }

    pub fn post(&self, message: &Value) {
        let Ok(c) = CString::new(message.to_string()) else { return };
        // SAFETY: `raw` valide ; chaîne C valide, copiée par le Core.
        unsafe { europa_mods_post(self.raw, c.as_ptr()) }
    }

    /// Prochain évènement des Mods, s'il y en a un.
    pub fn poll(&self) -> Option<Value> {
        // SAFETY: `raw` valide ; la chaîne rendue est libérée par `take`.
        let p = unsafe { europa_mods_poll(self.raw) };
        take(p).and_then(|s| serde_json::from_str(&s).ok())
    }
}

impl Drop for ModHost {
    fn drop(&mut self) {
        // SAFETY: `raw` vient de europa_mods_new et n'est libéré qu'ici.
        unsafe { europa_mods_free(self.raw) }
    }
}

fn take(p: *mut c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    // SAFETY: chaîne terminée par zéro allouée par le Core, libérée ici.
    unsafe {
        let s = CStr::from_ptr(p).to_string_lossy().into_owned();
        europa_string_free(p);
        Some(s)
    }
}

/// Dossiers où chercher les Mods : `EUROPA_MODS_DIR` (séparés comme le PATH),
/// puis `mods/` à côté de l'exécutable ou dans le dossier parent (arbre de
/// compilation CMake : `build/<preset>/mods`).
pub fn default_mod_dirs() -> Vec<PathBuf> {
    let mut dirs: Vec<PathBuf> = std::env::var_os("EUROPA_MODS_DIR")
        .map(|v| std::env::split_paths(&v).map(|p| crate::workspace::canonical(&p)).collect())
        .unwrap_or_default();
    if let Ok(exe) = std::env::current_exe() {
        let exe = crate::workspace::canonical(&exe);
        if let Some(dir) = exe.parent() {
            for candidate in [dir.join("mods"), dir.join("..").join("mods")] {
                if candidate.is_dir() {
                    let c = crate::workspace::canonical(&candidate);
                    if !dirs.contains(&c) {
                        dirs.push(c);
                    }
                }
            }
        }
    }
    dirs
}

/// Nom de l'édition installée (« EuropaIDE Core », « EuropaIDE Café »…),
/// lu dans `edition.json` des dossiers de Mods ; « EuropaIDE » sans ce
/// fichier ou dans un build de développement (id vide, tous les Mods).
pub fn edition_name(mod_dirs: &[PathBuf]) -> String {
    mod_dirs
        .iter()
        .filter_map(|d| std::fs::read_to_string(d.join("edition.json")).ok())
        .filter_map(|t| serde_json::from_str::<Value>(&t).ok())
        // id vide : build de développement avec tous les Mods.
        .filter(|v| v.get("id").and_then(Value::as_str).is_some_and(|id| !id.is_empty()))
        .find_map(|v| v.get("name").and_then(Value::as_str).filter(|n| !n.is_empty()).map(str::to_string))
        .unwrap_or_else(|| "EuropaIDE".to_string())
}

/// Fichiers de paramètres de l'utilisateur et de l'espace de travail (voir
/// `load_settings`).
pub fn settings_files(workspace: &Path) -> (PathBuf, PathBuf) {
    (config_dir().map(|d| d.join("settings.json")).unwrap_or_default(), workspace.join(".europaide").join("settings.json"))
}

/// Paramètres de l'utilisateur : `settings.json` dans le dossier de
/// configuration (`%APPDATA%\EuropaIDE`, `~/Library/Application Support/EuropaIDE`,
/// `$XDG_CONFIG_HOME/europaide`), surchargé par `.europaide/settings.json`
/// dans l'espace de travail. Clés « id.du.mod » → objet de paramètres.
pub fn load_settings(workspace: &Path) -> Value {
    let mut merged = json!({});
    for file in [config_dir().map(|d| d.join("settings.json")), Some(workspace.join(".europaide").join("settings.json"))].into_iter().flatten() {
        let Ok(text) = std::fs::read_to_string(&file) else { continue };
        let Ok(Value::Object(obj)) = serde_json::from_str::<Value>(&strip_comments(&text)) else { continue };
        for (k, v) in obj {
            match (merged.get_mut(&k), v) {
                (Some(Value::Object(dst)), Value::Object(src)) => dst.extend(src),
                (_, v) => {
                    merged[k] = v;
                }
            }
        }
    }
    merged
}

/// Écrit une clé en tête de `settings.json` (paramètres de l'interface,
/// `null` la retire). Les commentaires du fichier ne sont pas conservés.
pub fn write_top_setting(file: &Path, key: &str, value: Value) -> Result<(), String> {
    let mut all = std::fs::read_to_string(file)
        .ok()
        .and_then(|t| serde_json::from_str::<Value>(&strip_comments(&t)).ok())
        .filter(Value::is_object)
        .unwrap_or_else(|| json!({}));
    let obj = all.as_object_mut().expect("objet");
    if value.is_null() {
        obj.remove(key);
    } else {
        obj.insert(key.to_string(), value);
    }
    if let Some(dir) = file.parent() {
        std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    }
    let text = serde_json::to_string_pretty(&all).map_err(|e| e.to_string())?;
    std::fs::write(file, text + "\n").map_err(|e| e.to_string())
}

pub fn config_dir() -> Option<PathBuf> {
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

/// Retire les commentaires `//` et `/* */` (JSONC), hors des chaînes.
fn strip_comments(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars().peekable();
    let mut in_string = false;
    while let Some(c) = chars.next() {
        if in_string {
            out.push(c);
            if c == '\\' {
                if let Some(n) = chars.next() {
                    out.push(n);
                }
            } else if c == '"' {
                in_string = false;
            }
            continue;
        }
        match (c, chars.peek()) {
            ('"', _) => {
                in_string = true;
                out.push(c);
            }
            ('/', Some('/')) => {
                for n in chars.by_ref() {
                    if n == '\n' {
                        out.push('\n');
                        break;
                    }
                }
            }
            ('/', Some('*')) => {
                chars.next();
                let mut prev = ' ';
                for n in chars.by_ref() {
                    if prev == '*' && n == '/' {
                        break;
                    }
                    prev = n;
                }
            }
            _ => out.push(c),
        }
    }
    out
}

/// Mods désactivés : `"mods.disabled": [...]` dans les paramètres, et
/// tout Mod dont la section de paramètres dit `"enabled": false`
/// (`"<id du Mod>": {"enabled": false}`).
pub fn disabled_mods(settings: &Value) -> Vec<String> {
    let mut out: Vec<String> = settings
        .get("mods.disabled")
        .and_then(Value::as_array)
        .map(|a| a.iter().filter_map(|v| v.as_str().map(String::from)).collect())
        .unwrap_or_default();
    for (id, section) in settings.as_object().into_iter().flatten() {
        if section.get("enabled").and_then(Value::as_bool) == Some(false) && !out.contains(id) {
            out.push(id.clone());
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testutil::TempDir;

    #[test]
    fn edition_name_comes_from_the_first_mod_dir_that_has_one() {
        let (a, b) = (TempDir::new(), TempDir::new());
        assert_eq!(edition_name(&[a.0.clone(), b.0.clone()]), "EuropaIDE");
        std::fs::write(b.0.join("edition.json"), r#"{"id":"com.europaide.edition.cafe","name":"EuropaIDE Café"}"#).unwrap();
        assert_eq!(edition_name(&[a.0.clone(), b.0.clone()]), "EuropaIDE Café");
    }

    #[test]
    fn development_build_is_plain_europaide() {
        let a = TempDir::new();
        std::fs::write(a.0.join("edition.json"), r#"{"id":"","name":"EuropaIDE","mods":[]}"#).unwrap();
        std::fs::create_dir_all(a.0.join("com.europaide.java")).unwrap();
        std::fs::write(a.0.join("com.europaide.java").join("mod.json"), "{}").unwrap();
        assert_eq!(edition_name(&[a.0.clone()]), "EuropaIDE");
    }

    #[test]
    fn jsonc_comments_are_removed_outside_strings() {
        let t = "{\n // commentaire\n \"a\": \"http://x\", /* bloc */ \"b\": 1\n}";
        let v: Value = serde_json::from_str(&strip_comments(t)).unwrap();
        assert_eq!(v["a"], "http://x");
        assert_eq!(v["b"], 1);
    }

    #[test]
    fn workspace_settings_override_and_any_mod_can_be_turned_off() {
        let d = TempDir::new();
        std::fs::create_dir_all(d.0.join(".europaide")).unwrap();
        std::fs::write(d.0.join(".europaide/settings.json"), r#"{"com.europaide.git": {"path": "/opt/git"}, "mods.disabled": ["com.europaide.docker"]}"#).unwrap();
        let s = load_settings(&d.0);
        assert_eq!(s["com.europaide.git"]["path"], "/opt/git");
        let disabled = disabled_mods(&s);
        assert!(disabled.contains(&"com.europaide.docker".to_string()));
        assert!(!disabled.contains(&"com.europaide.intelligence".to_string()));
        let off = json!({"com.example.outil": {"enabled": false}, "com.example.autre": {"enabled": true}, "editor.tabSize": 4});
        assert_eq!(disabled_mods(&off), ["com.example.outil"]);
    }

    #[test]
    fn host_starts_with_an_empty_mod_dir() {
        let d = TempDir::new();
        let h = ModHost::new(&Config { mod_dirs: vec![d.0.clone()], workspace: d.0.clone(), folders: vec![], disabled: vec![], settings: json!({}), settings_files: None }).unwrap();
        h.start();
        // Premier évènement : la liste (vide) des Mods.
        let mut got = None;
        for _ in 0..200 {
            if let Some(e) = h.poll() {
                got = Some(e);
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        let e = got.expect("évènement mods");
        assert_eq!(e["type"], "mods");
        assert_eq!(e["mods"], json!([]));
    }
}
