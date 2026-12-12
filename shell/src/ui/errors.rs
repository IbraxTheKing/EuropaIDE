//! Messages d'erreur explicites : un message brut (système, Mod, serveur de
//! langage) devient « ce qui s'est passé », « cause probable » et « que
//! faire », dans la boîte de dialogue et dans la Sortie.

use nativeui::system::{self, ButtonRole, Dialog, DialogButton, DialogKind};

use super::Workbench;

/// Explication d'une erreur brute.
#[derive(Debug, PartialEq, Eq)]
pub struct Explained {
    /// Cause probable, en français courant.
    pub cause: Option<&'static str>,
    /// Ce que l'utilisateur peut faire.
    pub hint: Option<&'static str>,
}

/// Reconnaît les erreurs courantes (messages de Windows, Linux, macOS, de
/// l'hôte des Mods et des outils) et propose une cause et une solution.
pub fn explain(raw: &str) -> Explained {
    let m = raw.to_lowercase();
    let has = |needles: &[&str]| needles.iter().any(|n| m.contains(n));
    let e = |cause, hint| Explained { cause: Some(cause), hint: Some(hint) };
    if has(&["os error 2)", "no such file", "cannot find the file", "introuvable", "enoent", "cannot find the path"]) {
        e("Le fichier, le dossier ou le programme demandé n'existe pas (ou plus) à cet emplacement.", "Vérifiez le chemin ; s'il s'agit d'un outil (java, node, git…), installez-le ou indiquez son chemin dans les paramètres du Mod.")
    } else if has(&["os error 13", "os error 5)", "permission denied", "access is denied", "accès refusé", "eacces", "operation not permitted"]) {
        e("EuropaIDE n'a pas le droit d'accéder à cet élément.", "Fermez les programmes qui l'utilisent (antivirus, autre éditeur, explorateur), vérifiez les droits du dossier, ou relancez dans un dossier qui vous appartient.")
    } else if has(&["os error 32", "being used by another process", "utilisé par un autre processus"]) {
        e("Un autre programme garde ce fichier ouvert (fréquent sous Windows).", "Fermez le programme qui l'utilise (terminal, application lancée, antivirus), puis réessayez.")
    } else if has(&["already exists", "existe déjà", "os error 17", "os error 183"]) {
        e("Un élément du même nom existe déjà à cet endroit.", "Choisissez un autre nom ou un autre dossier.")
    } else if has(&["directory not empty", "os error 39", "os error 145", "n'est pas vide"]) {
        e("Le dossier n'est pas vide.", "Videz-le d'abord, ou mettez-le à la corbeille depuis l'explorateur.")
    } else if has(&["no space left", "os error 28", "os error 112", "disk full"]) {
        e("Le disque est plein.", "Libérez de la place (dossiers build/, target/, caches), puis réessayez.")
    } else if has(&["file name too long", "os error 36", "os error 206", "nom de fichier trop long"]) {
        e("Le chemin est trop long pour le système.", "Raccourcissez les noms ou placez le projet plus près de la racine du disque (C:\\dev\\…).")
    } else if has(&["command not found", "n'est pas reconnu", "is not recognized as an internal", "not found in path", "absent du path", "lancement impossible"]) {
        e("Le programme nécessaire n'est pas installé, ou n'est pas dans le PATH.", "Installez-le (Java : page « JDK du projet » ; HTML/CSS : Node.js est téléchargé à la demande), puis rouvrez EuropaIDE.")
    } else if has(&["java_home", "no java runtime", "unsupportedclassversion", "jdk"]) && has(&["java", "jdk"]) {
        e("Java est absent ou trop ancien pour cet outil.", "Ouvrez Fichier › JDK du projet… pour choisir ou télécharger un JDK récent (21 ou plus).")
    } else if has(&["est desactive", "est désactivé"]) {
        e("Le Mod qui fournit cette fonction est désactivé.", "Réactivez-le dans la vue Mods (Ctrl+Maj+X).")
    } else if has(&["trop d'echecs", "trop d'échecs"]) {
        e("Le Mod s'est arrêté plusieurs fois de suite.", "Regardez la Sortie pour sa dernière erreur, puis réactivez-le dans la vue Mods.")
    } else if has(&["commande inconnue", "unknown command", "method not found", "unhandled method"]) {
        e("Aucun Mod actif ne fournit cette commande.", "Vérifiez dans la vue Mods que le Mod du langage est installé et actif.")
    } else if has(&["serveur arrete", "connexion fermee", "connection closed", "broken pipe", "os error 32", "os error 109"]) {
        e("Le serveur de langage ou le Mod s'est arrêté pendant la demande.", "Il redémarre en général tout seul ; sinon, regardez la Sortie et réessayez.")
    } else if has(&["timed out", "timeout", "délai dépassé", "delai depasse"]) {
        e("L'opération a pris trop de temps (serveur encore en train d'analyser le projet ?).", "Patientez quelques secondes, puis réessayez.")
    } else if has(&["could not resolve host", "name or service not known", "network is unreachable", "connection refused", "os error 111", "os error 10061", "ssl", "certificate"]) {
        e("Le réseau ou le serveur distant ne répond pas.", "Vérifiez la connexion Internet, le proxy ou l'adresse du serveur, puis réessayez.")
    } else if has(&["address already in use", "os error 98", "os error 10048"]) {
        e("Le port réseau est déjà utilisé par un autre programme.", "Arrêtez l'autre programme (ou une ancienne exécution), puis relancez.")
    } else if has(&["fichier binaire", "non utf-8", "invalid utf-8", "stream did not contain valid utf-8"]) {
        e("Ce fichier n'est pas un texte UTF-8 (fichier binaire ou autre encodage).", "Ouvrez-le avec l'application adaptée, ou convertissez-le en UTF-8.")
    } else if has(&["trop volumineux"]) {
        e("Le fichier dépasse la taille que l'éditeur ouvre (2 Mio).", "Ouvrez-le avec un autre outil pour l'instant.")
    } else {
        Explained { cause: None, hint: None }
    }
}

/// Texte complet : message, cause et solution.
pub fn describe(message: &str) -> String {
    let message = message.trim();
    let x = explain(message);
    let mut out = String::from(message);
    if let Some(c) = x.cause {
        out.push_str("\n\nCause probable : ");
        out.push_str(c);
    }
    if let Some(h) = x.hint {
        out.push_str("\nQue faire : ");
        out.push_str(h);
    }
    out
}

impl Workbench {
    /// Boîte d'erreur explicite (titre, message, cause, que faire), aussi
    /// écrite dans la Sortie.
    pub(super) fn show_error(&self, title: &str, message: &str) {
        self.show_error_raw(title, &describe(message));
    }

    /// Erreur signalée par un Mod (`window/showMessage` de niveau error) :
    /// barre d'état + Sortie, et une boîte quand la fenêtre n'en montre pas
    /// déjà une pour la même chose.
    pub(super) fn show_mod_error(&self, mod_name: &str, message: &str) {
        let x = explain(message);
        let short = message.lines().next().unwrap_or_default();
        self.status.set_message(&format!("⚠ {mod_name} : {short}"));
        self.panel.log(&format!("[{mod_name}] erreur : {}", describe(message).replace("\n\n", "\n  ").replace('\n', "\n  ")));
        self.panel.show_output();
        if x.cause.is_some() {
            let d = Dialog {
                kind: DialogKind::Error,
                title: format!("{mod_name} : une erreur est survenue"),
                message: describe(message),
                buttons: vec![DialogButton { label: "OK".into(), role: ButtonRole::Default }],
                input: None,
            };
            system::show_dialog(self.parent(), d, |_| {});
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn common_errors_are_explained() {
        assert!(explain("No such file or directory (os error 2)").cause.is_some());
        assert!(explain("Le fichier spécifié est introuvable. (os error 2)").hint.is_some());
        assert!(explain("Accès refusé. (os error 5)").cause.unwrap().contains("droit"));
        assert!(explain("Java est desactive.").hint.unwrap().contains("Mods"));
        assert!(explain("'java' n'est pas reconnu en tant que commande interne").cause.is_some());
        assert_eq!(explain("tout va bien"), Explained { cause: None, hint: None });
        let d = describe("« a.txt » existe déjà à cet emplacement");
        assert!(d.contains("Cause probable") && d.contains("Que faire"), "{d}");
    }
}
