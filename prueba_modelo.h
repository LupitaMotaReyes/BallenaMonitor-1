// Prueba en vivo del modelo de EMG (sketch EMG_Modelo del ESP32 de la EMG).
//
// Se abre con el boton MODELO (arriba, en todas las pantallas) o con 'x' en el Serial Monitor.
// Es una pantalla propia (no es de SquareLine):
//   INICIO   -> cuenta regresiva y PRUEBA_CICLOS ciclos DESCANSA / CONTRAE de PRUEBA_FASE_MS.
//               Mientras dura la prueba decide el MODELO: la tortuga y las burbujas se mueven con el.
//   al final -> resultados en pantalla + Serial, y se suben a Firestore (coleccion PRUEBA_COLECCION).
//   CONTINUAR-> pantalla de seleccion de modo. La decision vuelve al UMBRAL de la pantalla y la
//               calibracion (CAL) empieza sola al entrar a REHABILITACION o JUEGO.
//   SALIR    -> regresa a la pantalla anterior (cancela la prueba si estaba corriendo).
//
// Evaluacion: la instruccion en pantalla es la verdad de referencia ("ground truth"). Cada EmgMsg (50 Hz)
// se compara la decision del modelo (flags bit2) con la instruccion -> matriz de confusion, exactitud,
// sensibilidad, especificidad, precision, F1 y latencia (CONTRAE -> primera decision MOVER).
// Los primeros PRUEBA_MARGEN_MS de cada fase no se califican (tiempo de reaccion de la persona).
// Para re-entrenar: en Firestore va la linea de tiempo cada PRUEBA_LINEA_MS (etiqueta, decision, RMS).

#pragma once

#include <Arduino.h>
#include <lvgl.h>

constexpr int PRUEBA_CICLOS = 10;              // ciclos DESCANSA + CONTRAE
constexpr uint32_t PRUEBA_FASE_MS = 3000;      // duracion de cada fase
constexpr uint32_t PRUEBA_MARGEN_MS = 500;     // sin calificar al inicio de cada fase
constexpr uint32_t PRUEBA_CUENTA_MS = 3000;    // cuenta regresiva antes del primer DESCANSA
constexpr uint32_t PRUEBA_LINEA_MS = 200;      // resolucion de la linea de tiempo que se sube
#define PRUEBA_COLECCION "pruebas_modelo"

void pruebaScreenCreate();    // en setup(), despues de ui_init() y emgBegin()
void pruebaScreenOpen();      // boton MODELO
lv_obj_t *pruebaScreen();
void pruebaStartOrCancel();   // comando 'x' del Serial (abre la pantalla si hace falta)
bool pruebaRunning();         // la prueba esta corriendo (la tortuga puede moverse en esta pantalla)
// Lo llama el callback de ESP-NOW con cada EmgMsg
void pruebaFeed(bool modelMover, float rmsMv, bool warming);
// En loop(): pantalla (cuenta, DESCANSA / CONTRAE, resultado) y subida a Firestore
void pruebaLoop();
// true una sola vez despues de CONTINUAR: hay que empezar CAL al entrar a REHABILITACION / JUEGO
bool pruebaTomarCalPendiente();
