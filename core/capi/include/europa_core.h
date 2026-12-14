/*
 * API C du Core EuropaIDE, appelee par le shell Rust (crate europa-core-sys).
 * Seuls des types C traversent cette frontiere : entiers, chaines UTF-8
 * terminees par zero, pointeurs opaques et pointeurs de fonctions.
 */
#ifndef EUROPA_CORE_H
#define EUROPA_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EUROPA_CORE_ABI_VERSION 4u

/* Version de l'ABI, a comparer a EUROPA_CORE_ABI_VERSION. */
uint32_t europa_core_abi_version(void);

/* Version du Core, ex. "0.1.0". Chaine statique, ne pas liberer. */
const char* europa_core_version(void);

/*
 * Verifie que le Core est utilisable depuis l'appelant : cree un bus
 * d'evenements, publie un evenement et le recoit. Renvoie 0 si tout va bien.
 */
int32_t europa_core_selftest(void);

/* ── Tampon de texte des editeurs (europa::text) ──────────────────────────
 * Positions : ligne et colonne en octets UTF-8, a partir de 0. Les positions
 * hors du texte sont ramenees dedans. Un tampon n'est pas partage entre
 * threads. Aucune fonction ne leve d'exception.
 */
typedef struct europa_text_buffer europa_text_buffer;

typedef struct europa_text_pos {
    uint64_t line;
    uint64_t column;
} europa_text_pos;

/* Fins de ligne du document. */
#define EUROPA_TEXT_EOL_LF 0
#define EUROPA_TEXT_EOL_CRLF 1

/* Cree un tampon (texte UTF-8 de `len` octets) ; NULL si memoire epuisee. */
europa_text_buffer* europa_text_new(const char* utf8, size_t len);
void europa_text_free(europa_text_buffer* buffer);

uint64_t europa_text_line_count(const europa_text_buffer* buffer);
/* Ligne sans fin de ligne ; valable jusqu'a la prochaine modification. */
const char* europa_text_line(const europa_text_buffer* buffer, uint64_t line, size_t* len);
/* Texte complet ou d'un intervalle, avec les fins de ligne du document :
 * a liberer avec europa_text_string_free. */
char* europa_text_contents(const europa_text_buffer* buffer, size_t* len);
char* europa_text_range(const europa_text_buffer* buffer, europa_text_pos from, europa_text_pos to, size_t* len);
void europa_text_string_free(char* s);

int32_t europa_text_line_ending(const europa_text_buffer* buffer);
void europa_text_set_line_ending(europa_text_buffer* buffer, int32_t eol);

/* Remplace [from, to) par `text` ; renvoie la fin du texte insere.
 * Les fins de ligne de `text` sont converties. */
europa_text_pos europa_text_replace(europa_text_buffer* buffer, europa_text_pos from, europa_text_pos to,
                                    const char* text, size_t len);

/* Les modifications entre deux limites s'annulent en un seul pas. */
void europa_text_undo_boundary(europa_text_buffer* buffer);
/* Renvoie 1 et la position du curseur a restaurer, 0 si rien a faire. */
int32_t europa_text_undo(europa_text_buffer* buffer, europa_text_pos* cursor);
int32_t europa_text_redo(europa_text_buffer* buffer, europa_text_pos* cursor);

/* Compteur de modifications et etat enregistre. */
uint64_t europa_text_version(const europa_text_buffer* buffer);
void europa_text_mark_saved(europa_text_buffer* buffer);
int32_t europa_text_modified(const europa_text_buffer* buffer);

/* ── Hote des Mods (europa::mods) ─────────────────────────────────────────
 * Echanges en JSON UTF-8, decrits dans docs/mods/protocole.md (« Interface »).
 * Toutes les fonctions sont sures depuis n'importe quel thread.
 */
typedef struct europa_mod_host europa_mod_host;

/* Configuration :
 *   {"modDirs": ["..."], "workspace": "...", "disabled": ["id"],
 *    "settings": {"id": {...}}, "coreVersion": "..."}
 * NULL si la configuration est invalide. */
europa_mod_host* europa_mods_new(const char* config_json);
/* Arrete tous les Mods (bloque jusqu'a quelques secondes). */
void europa_mods_free(europa_mod_host* host);
/* Decouvre et active les Mods (en arriere-plan). */
void europa_mods_start(europa_mod_host* host);
/* Message de l'interface vers les Mods. */
void europa_mods_post(europa_mod_host* host, const char* message_json);
/* Prochain evenement pour l'interface, ou NULL. A liberer avec
 * europa_string_free. */
char* europa_mods_poll(europa_mod_host* host);
/* Liste des Mods et de leur etat (tableau JSON). A liberer avec
 * europa_string_free. */
char* europa_mods_list(europa_mod_host* host);

/* Clause « when » (menus, raccourcis, vues) evaluee sur un contexte JSON
 * (objet) : 1 vraie, 0 fausse, -1 illisible. Clause vide : vraie. */
int32_t europa_when_evaluate(const char* clause, const char* context_json);

/* Libere une chaine renvoyee par le Core. */
void europa_string_free(char* s);

#ifdef __cplusplus
}
#endif

#endif /* EUROPA_CORE_H */
