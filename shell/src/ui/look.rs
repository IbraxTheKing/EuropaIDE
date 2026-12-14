//! Apparence d'EuropaIDE, la même sur tous les OS : icônes embarquées
//! (Phosphor, via NativeUI), polices Inter et JetBrains Mono, et thèmes de
//! couleurs (Ardoise par défaut, en sombre ; Graphite, Lin), choisis dans
//! Affichage › Thème et gardés dans `appearance.json` du dossier de
//! configuration.

use std::path::{Path, PathBuf};

use nativeui::{Color, ColorScheme, IconSet, Look};
use serde_json::{json, Value};

use crate::recent;

/// Polices livrées avec EuropaIDE (shell/fonts, licence OFL).
const FONTS: [(&str, &[u8]); 6] = [
    ("Inter-Regular.ttf", include_bytes!("../../fonts/Inter-Regular.ttf")),
    ("Inter-SemiBold.ttf", include_bytes!("../../fonts/Inter-SemiBold.ttf")),
    ("Inter-Bold.ttf", include_bytes!("../../fonts/Inter-Bold.ttf")),
    ("JetBrainsMono-Regular.ttf", include_bytes!("../../fonts/JetBrainsMono-Regular.ttf")),
    ("JetBrainsMono-Bold.ttf", include_bytes!("../../fonts/JetBrainsMono-Bold.ttf")),
    ("JetBrainsMono-Italic.ttf", include_bytes!("../../fonts/JetBrainsMono-Italic.ttf")),
];
/// Police et taille (points) de l'interface.
const UI_FONT: (&str, f32) = ("Inter", 10.0);
/// Code en ligne et blocs de code (assistant, Markdown).
const MONO_FONT: &str = "JetBrains Mono";

/// Un thème : id (nom du fichier), titre, feuille, accent clair et sombre.
pub struct Theme {
    pub id: &'static str,
    pub title: &'static str,
    source: nativeui::markup::Source,
    accent: (&'static str, &'static str),
}

pub fn themes() -> [Theme; 3] {
    [
        Theme { id: "ardoise", title: "Ardoise", source: nativeui::include_ui!("ui/themes/ardoise.nuis"), accent: ("#2f6fb2", "#5aa2ff") },
        Theme { id: "graphite", title: "Graphite", source: nativeui::include_ui!("ui/themes/graphite.nuis"), accent: ("#3574f0", "#548af7") },
        Theme { id: "lin", title: "Lin", source: nativeui::include_ui!("ui/themes/lin.nuis"), accent: ("#b0622a", "#e0915a") },
    ]
}

/// Choix de l'utilisateur.
#[derive(Clone, Debug, PartialEq)]
pub struct Prefs {
    pub theme: String,
    pub scheme: ColorScheme,
}

impl Default for Prefs {
    fn default() -> Self {
        Self { theme: "ardoise".into(), scheme: ColorScheme::Dark }
    }
}

impl Prefs {
    fn from_json(v: &Value) -> Self {
        let d = Self::default();
        let theme = v.get("theme").and_then(Value::as_str).filter(|t| themes().iter().any(|th| th.id == *t)).map(str::to_string).unwrap_or(d.theme);
        let scheme = match v.get("scheme").and_then(Value::as_str) {
            Some("light") => ColorScheme::Light,
            Some("system") => ColorScheme::System,
            Some("dark") => ColorScheme::Dark,
            _ => d.scheme,
        };
        Self { theme, scheme }
    }

    fn to_json(&self) -> Value {
        let scheme = match self.scheme {
            ColorScheme::Light => "light",
            ColorScheme::Dark => "dark",
            ColorScheme::System => "system",
        };
        json!({"theme": self.theme, "scheme": scheme})
    }

    pub fn load() -> Self {
        prefs_file()
            .and_then(|p| std::fs::read_to_string(p).ok())
            .and_then(|t| serde_json::from_str::<Value>(&t).ok())
            .map(|v| Self::from_json(&v))
            .unwrap_or_default()
    }

    pub fn save(&self) -> Result<(), String> {
        let path = prefs_file().ok_or("dossier de configuration introuvable")?;
        if let Some(dir) = path.parent() {
            std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
        }
        std::fs::write(&path, serde_json::to_string_pretty(&self.to_json()).unwrap_or_default()).map_err(|e| e.to_string())
    }
}

fn prefs_file() -> Option<PathBuf> {
    if cfg!(test) {
        return None;
    }
    recent::config_dir().map(|d| d.join("appearance.json"))
}

/// Icônes et polices communes ; à appeler avant `Application::new`.
pub fn install() {
    nativeui::set_look(Look {
        icon_set: IconSet::Bundled,
        font_files: font_files(),
        ui_font: Some((UI_FONT.0.into(), UI_FONT.1)),
        mono_font: Some(MONO_FONT.into()),
    });
}

/// Fichiers des polices : installés à côté de l'exécutable (`fonts/`), sinon
/// copiés depuis le binaire dans le dossier de configuration.
fn font_files() -> Vec<PathBuf> {
    let exe_dir = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf));
    let installed = exe_dir.map(|d| d.join("fonts"));
    let copied = recent::config_dir().map(|d| d.join("fonts"));
    FONTS
        .iter()
        .filter_map(|(name, bytes)| {
            if let Some(p) = installed.as_ref().map(|d| d.join(name)).filter(|p| p.is_file()) {
                return Some(p);
            }
            let p = copied.as_ref()?.join(name);
            if std::fs::metadata(&p).map(|m| m.len() as usize).ok() != Some(bytes.len()) {
                std::fs::create_dir_all(p.parent()?).ok()?;
                std::fs::write(&p, bytes).ok()?;
            }
            Some(p)
        })
        .collect()
}

/// Applique un thème : feuille « theme » (après europaide.nuis, avant le
/// theme.nuis de l'utilisateur), schéma clair ou sombre et accent.
pub fn apply(prefs: &Prefs) {
    let all = themes();
    let theme = all.iter().find(|t| t.id == prefs.theme).unwrap_or(&all[0]);
    if let Err(e) = nativeui::markup::load_style("theme", theme.source) {
        eprintln!("Thème {} : {e}", theme.id);
    }
    nativeui::set_color_scheme(prefs.scheme);
    let accent = if prefs.scheme == ColorScheme::Light { theme.accent.0 } else { theme.accent.1 };
    nativeui::set_accent_color(Some(Color::hex(accent)));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefs_default_to_dark_ardoise_and_round_trip() {
        assert_eq!(Prefs::from_json(&json!({})), Prefs { theme: "ardoise".into(), scheme: ColorScheme::Dark });
        assert_eq!(Prefs::from_json(&json!({"theme": "inconnu"})).theme, "ardoise");
        let p = Prefs { theme: "lin".into(), scheme: ColorScheme::System };
        assert_eq!(Prefs::from_json(&p.to_json()), p);
    }

    #[test]
    fn themes_are_valid_style_sheets() {
        for t in themes() {
            if let Err(e) = nativeui::StyleSheet::parse(t.source.text) {
                panic!("ui/themes/{}.nuis:{e}", t.id);
            }
        }
    }

    #[test]
    fn bundled_fonts_have_expected_families() {
        for (file, bytes) in FONTS {
            let family = if file.starts_with("Inter") { "Inter" } else { "JetBrains Mono" };
            assert_eq!(nativeui_platform::font_family_name(bytes).as_deref(), Some(family), "{file}");
        }
    }
}
