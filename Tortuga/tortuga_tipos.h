// Tipos de Tortuga.ino. Van en un .h porque el IDE de Arduino genera los prototipos de las
// funciones al inicio del .ino, antes de las declaraciones: un enum en el .ino da error de compilacion.
#pragma once
#include <stdint.h>

enum BattLevel : uint8_t { BATT_ABSENT, BATT_CUTOFF, BATT_LOW, BATT_OK };
