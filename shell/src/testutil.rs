//! Outils de test : dossier temporaire, application sans affichage.

use std::path::PathBuf;
use std::rc::Rc;
use std::sync::atomic::{AtomicU32, Ordering};

use nativeui::Application;
use nativeui_core::testing::{presets, RecordingBackend};

/// Dossier temporaire supprimé à la fin du test (sans dépendance).
pub struct TempDir(pub PathBuf);

impl TempDir {
    pub fn new() -> Self {
        static N: AtomicU32 = AtomicU32::new(0);
        let p = std::env::temp_dir().join(format!("europa-shell-test-{}-{}", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
        std::fs::create_dir_all(&p).unwrap();
        Self(p.canonicalize().unwrap())
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

/// Application NativeUI sur un backend qui enregistre les mutations.
pub fn headless_app() -> (Application, Rc<RecordingBackend>) {
    let b = RecordingBackend::new(presets::linux_gtk());
    (Application::with_backend("org.europaide.tests", b.clone()), b)
}
