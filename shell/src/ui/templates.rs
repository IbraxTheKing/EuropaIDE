//! Contenu initial des nouveaux fichiers Java et Kotlin : déclaration de
//! package déduite du dossier (sous `src/main/java`, `src/test/kotlin`,
//! `src`…) et classe du nom du fichier.

use std::path::Path;

use super::Workbench;

impl Workbench {
    pub(super) fn register_language_templates(&self) {
        self.register_file_template("java", |file, root| java_template(file, root));
        self.register_file_template("kt", |file, root| kotlin_template(file, root));
    }
}

fn is_identifier(s: &str) -> bool {
    let mut c = s.chars();
    matches!(c.next(), Some(f) if f.is_alphabetic() || f == '_' || f == '$') && c.all(|x| x.is_alphanumeric() || x == '_' || x == '$')
}

/// Package d'un fichier : dossiers depuis la racine des sources la plus
/// proche (`java`, `kotlin` ou `groovy` sous `src/<ensemble>`, sinon `src`),
/// vide hors d'une racine de sources ou si un dossier n'est pas un
/// identifiant.
pub fn package_for(file: &Path, root: &Path) -> String {
    let Some(dir) = file.parent() else { return String::new() };
    let rel: Vec<String> = dir.strip_prefix(root).unwrap_or(dir).iter().map(|c| c.to_string_lossy().into_owned()).collect();
    let mut start = None;
    for i in (0..rel.len()).rev() {
        let n = rel[i].as_str();
        let under_src = i >= 2 && rel[i - 2] == "src";
        if (matches!(n, "java" | "kotlin" | "groovy") && under_src) || n == "src" {
            start = Some(i + 1);
            break;
        }
    }
    let Some(start) = start else { return String::new() };
    let parts = &rel[start..];
    if parts.iter().all(|p| is_identifier(p)) {
        parts.join(".")
    } else {
        String::new()
    }
}

fn type_name(file: &Path) -> String {
    file.file_stem().map(|s| s.to_string_lossy().into_owned()).filter(|s| is_identifier(s)).unwrap_or_else(|| "Main".into())
}

pub fn java_template(file: &Path, root: &Path) -> String {
    let package = package_for(file, root);
    let name = type_name(file);
    let head = if package.is_empty() { String::new() } else { format!("package {package};\n\n") };
    if name == "package-info" {
        return head;
    }
    format!("{head}public class {name} {{\n\n}}\n")
}

pub fn kotlin_template(file: &Path, root: &Path) -> String {
    let package = package_for(file, root);
    let name = type_name(file);
    let head = if package.is_empty() { String::new() } else { format!("package {package}\n\n") };
    format!("{head}class {name} {{\n\n}}\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn packages_from_folders() {
        let r = Path::new("/p");
        assert_eq!(package_for(Path::new("/p/app/src/main/java/com/acme/A.java"), r), "com.acme");
        assert_eq!(package_for(Path::new("/p/src/test/kotlin/x/y/T.kt"), r), "x.y");
        assert_eq!(package_for(Path::new("/p/src/main/java/A.java"), r), "");
        assert_eq!(package_for(Path::new("/p/src/a/B.java"), r), "a");
        assert_eq!(package_for(Path::new("/p/notes/B.java"), r), "");
        assert_eq!(package_for(Path::new("/p/src/main/java/com/my-app/A.java"), r), "");
        assert_eq!(java_template(Path::new("/p/src/main/java/com/acme/Client.java"), r), "package com.acme;\n\npublic class Client {\n\n}\n");
        assert_eq!(kotlin_template(Path::new("/p/src/main/kotlin/Point.kt"), r), "class Point {\n\n}\n");
    }
}
