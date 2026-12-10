/*
 * API C du Core EuropaIDE, appelee par le shell Rust (crate europa-core-sys).
 * Seuls des types C traversent cette frontiere : entiers, chaines UTF-8
 * terminees par zero, pointeurs opaques et pointeurs de fonctions.
 */
#ifndef EUROPA_CORE_H
#define EUROPA_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EUROPA_CORE_ABI_VERSION 1u

/* Version de l'ABI, a comparer a EUROPA_CORE_ABI_VERSION. */
uint32_t europa_core_abi_version(void);

/* Version du Core, ex. "0.1.0". Chaine statique, ne pas liberer. */
const char* europa_core_version(void);

/*
 * Verifie que le Core est utilisable depuis l'appelant : cree un bus
 * d'evenements, publie un evenement et le recoit. Renvoie 0 si tout va bien.
 */
int32_t europa_core_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* EUROPA_CORE_H */
