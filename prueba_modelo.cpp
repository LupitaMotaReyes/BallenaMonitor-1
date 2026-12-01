// Ver prueba_modelo.h
#include "prueba_modelo.h"

#include <math.h>

#include "audio.h"
#include "emg.h"
#include "firestore_upload.h"
#include "motor_protocol.h"
#include "ui.h"

constexpr uint32_t DUR_MS = 2u * PRUEBA_CICLOS * PRUEBA_FASE_MS;
constexpr uint32_t N_LINEA = DUR_MS / PRUEBA_LINEA_MS;
constexpr uint32_t SIN_DATOS_MS = 500;   // sin EmgMsg en este tiempo -> "sin datos de la EMG"

// Colores (mismos tonos que el resto de la interfaz)
constexpr uint32_t C_FONDO = 0x06243F;
constexpr uint32_t C_CAJA = 0x1E3A5F;
constexpr uint32_t C_GRIS = 0x444444;
constexpr uint32_t C_AZUL = 0x1E5AA8;
constexpr uint32_t C_VERDE = 0x2E9E3E;
constexpr uint32_t C_MORADO = 0x5A2D82;
constexpr uint32_t C_NARANJA = 0xC77700;
constexpr uint32_t C_ROJO = 0xC81E1E;

enum Estado : uint8_t { P_LISTO, P_CORRE, P_FIN };
static volatile uint8_t estado = P_LISTO;
static portMUX_TYPE pmux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t t0 = 0;   // millis() del inicio del primer DESCANSA (despues de la cuenta regresiva)

// ---- Lo llena pruebaFeed (tarea Wi-Fi) ----
static uint32_t vp, fn, fp, vn;   // verdaderos/falsos positivos/negativos (positivo = MOVER)
static uint32_t paquetes, calentando;
static double sumRmsRep, sumRmsCon;
static uint32_t nRmsRep, nRmsCon;
static int32_t latencia[PRUEBA_CICLOS];   // ms desde CONTRAE hasta el primer MOVER (-1 = no detecto)
static float lineaRms[N_LINEA];
static char lineaModelo[N_LINEA + 1];
static char lineaInstr[N_LINEA + 1];
static volatile bool ultMover = false;   // ultima decision del modelo (para mostrarla en vivo)
static volatile float ultRms = 0;
static volatile uint32_t ultMsgMs = 0;

// ---- Pantalla ----
static lv_obj_t *scr = nullptr;
static lv_obj_t *cueBox, *cueTxt, *modeloTxt, *infoTxt, *nubeTxt;
static lv_obj_t *btnSalir, *btnInicio, *btnContinuar, *btnRepetir, *btnReintentar;
static lv_obj_t *prevScr = nullptr;
static bool abierta = false;
static bool calPendiente = false;

// ---- Resultado / Firestore ----
static String resultado;
static char textoResultado[200];
static bool subidaPedida = false;
static uint32_t fsIdAntes = 0;

// =====================================================================================
// Utilidades
static double div0(double a, double b) { return b > 0 ? a / b : -1; }   // -1 = no se puede calcular

static const char *pct(double v, char *buf, size_t n) {
  if (v < 0 || isnan(v)) snprintf(buf, n, "--");
  else snprintf(buf, n, "%.0f%%", v * 100);
  return buf;
}

static String intV(long v) { return "{\"integerValue\": \"" + String(v) + "\"}"; }
static String strV(const char *s) { return String("{\"stringValue\": \"") + s + "\"}"; }
static String dblV(double v, int dec = 2) {
  if (v < 0 || isnan(v)) return "{\"nullValue\": null}";
  return "{\"doubleValue\": " + String(v, dec) + "}";
}
static void campo(String &p, const char *nombre, const String &valor) {
  p += ", \"";
  p += nombre;
  p += "\": ";
  p += valor;
}

static void mostrar(lv_obj_t *o, bool si) {
  if (si) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void textoBoton(lv_obj_t *b, const char *t) { lv_label_set_text(lv_obj_get_child(b, 0), t); }

static void caja(const char *txt, uint32_t color) {
  lv_obj_set_style_bg_color(cueBox, lv_color_hex(color), 0);
  lv_label_set_text(cueTxt, txt);
  lv_obj_center(cueTxt);
}

// =====================================================================================
// Estados de la pantalla
static void verListo() {
  estado = P_LISTO;
  caja("Presiona INICIO", C_GRIS);
  lv_label_set_text(infoTxt, "10 ciclos: DESCANSA 3 s / CONTRAE 3 s.\n"
                             "La tortuga avanza cuando el MODELO detecta contraccion.");
  lv_label_set_text(nubeTxt, "");
  textoBoton(btnSalir, "SALIR");
  mostrar(btnInicio, true);
  mostrar(btnContinuar, false);
  mostrar(btnRepetir, false);
  mostrar(btnReintentar, false);
}

static void iniciar() {
  portENTER_CRITICAL(&pmux);
  vp = fn = fp = vn = 0;
  paquetes = calentando = 0;
  sumRmsRep = sumRmsCon = 0;
  nRmsRep = nRmsCon = 0;
  for (int i = 0; i < PRUEBA_CICLOS; i++) latencia[i] = -1;
  for (uint32_t i = 0; i < N_LINEA; i++) {
    lineaRms[i] = -1;
    lineaModelo[i] = '-';   // '-' = no llego ningun mensaje en ese intervalo
    lineaInstr[i] = ((i * PRUEBA_LINEA_MS) / PRUEBA_FASE_MS) % 2 ? '1' : '0';
  }
  lineaModelo[N_LINEA] = 0;
  lineaInstr[N_LINEA] = 0;
  t0 = millis() + PRUEBA_CUENTA_MS;
  portEXIT_CRITICAL(&pmux);
  subidaPedida = false;
  estado = P_CORRE;

  lv_label_set_text(infoTxt, "Sigue las instrucciones de la franja.");
  lv_label_set_text(nubeTxt, "");
  textoBoton(btnSalir, "CANCELAR");
  mostrar(btnInicio, false);
  mostrar(btnContinuar, false);
  mostrar(btnRepetir, false);
  mostrar(btnReintentar, false);

  Serial.printf("[PRUEBA] inicio: %d ciclos DESCANSA/CONTRAE de %lu ms, margen %lu ms. Decide: MODELO\n",
                PRUEBA_CICLOS, (unsigned long)PRUEBA_FASE_MS, (unsigned long)PRUEBA_MARGEN_MS);
  if (emgModelMoverCount() == 0) {
    Serial.println("[PRUEBA] AVISO: todavia no llega ninguna decision MOVER del modelo "
                   "(normal si nadie ha contraido; si no, revisar que el ESP32 EMG tenga EMG_Modelo).");
  }
}

static void cancelar() {
  if (estado == P_CORRE) Serial.println("[PRUEBA] cancelada");
  verListo();
}

static void irA(lv_obj_t *destino) {
  abierta = false;
  if (estado == P_CORRE) cancelar();
  emgSetUsarModelo(false);   // fuera de esta pantalla decide el UMBRAL (CAL)
  if (destino != nullptr && lv_obj_is_valid(destino) && destino != scr) {
    lv_scr_load_anim(destino, LV_SCR_LOAD_ANIM_FADE_ON, 300, 0, false);
  } else {
    _ui_screen_change(&ui_SELECCION_DE_MODO, LV_SCR_LOAD_ANIM_FADE_ON, 300, 0, &ui_SELECCION_DE_MODO_screen_init);
  }
}

// =====================================================================================
// Resultado
static void cerrarPrueba() {
  portENTER_CRITICAL(&pmux);
  uint32_t VP = vp, FN = fn, FP = fp, VN = vn, nPaq = paquetes, nCal = calentando;
  double rmsRep = div0(sumRmsRep, nRmsRep), rmsCon = div0(sumRmsCon, nRmsCon);
  int32_t lat[PRUEBA_CICLOS];
  memcpy(lat, latencia, sizeof(lat));
  portEXIT_CRITICAL(&pmux);

  double total = VP + FN + FP + VN;
  double exactitud = div0(VP + VN, total);
  double sensibilidad = div0(VP, VP + FN);
  double especificidad = div0(VN, VN + FP);
  double precision = div0(VP, VP + FP);
  double f1 = (precision > 0 && sensibilidad > 0) ? 2 * precision * sensibilidad / (precision + sensibilidad) : -1;
  int detectadas = 0;
  double sumLat = 0;
  for (int i = 0; i < PRUEBA_CICLOS; i++) {
    if (lat[i] >= 0) {
      detectadas++;
      sumLat += lat[i];
    }
  }
  double latMedia = detectadas ? sumLat / detectadas : -1;
  uint32_t esperados = DUR_MS / EMG_MSG_PERIOD_MS;
  char a1[8], a2[8], a3[8], a4[8];

  // ---- Serial ----
  Serial.println("[PRUEBA] ======== RESULTADO ========");
  Serial.println("[PRUEBA] Matriz de confusion (positivo = MOVER, por mensaje de 20 ms):");
  Serial.println("[PRUEBA]                 modelo MOVER  modelo reposo");
  Serial.printf("[PRUEBA]   real CONTRAE  VP=%-10lu FN=%lu\n", (unsigned long)VP, (unsigned long)FN);
  Serial.printf("[PRUEBA]   real DESCANSA FP=%-10lu VN=%lu\n", (unsigned long)FP, (unsigned long)VN);
  Serial.printf("[PRUEBA] Exactitud %s  Sensibilidad %s  Especificidad %s  Precision %s  F1 %s\n",
                pct(exactitud, a1, 8), pct(sensibilidad, a2, 8), pct(especificidad, a3, 8),
                pct(precision, a4, 8), f1 < 0 ? "--" : String(f1, 3).c_str());
  Serial.printf("[PRUEBA] Contracciones detectadas %d/%d, latencia media %.0f ms (instruccion -> decision)\n",
                detectadas, PRUEBA_CICLOS, latMedia);
  Serial.printf("[PRUEBA] RMS medio: reposo %.1f mV, contraccion %.1f mV\n", rmsRep, rmsCon);
  Serial.printf("[PRUEBA] Mensajes %lu de %lu esperados (%lu calentando)\n", (unsigned long)nPaq,
                (unsigned long)esperados, (unsigned long)nCal);
  Serial.println("PRUEBA_LAT,ciclo,latencia_ms");
  for (int i = 0; i < PRUEBA_CICLOS; i++) Serial.printf("PRUEBA_LAT,%d,%ld\n", i + 1, (long)lat[i]);
  Serial.println("PRUEBA_LINEA,t_ms,instruccion,modelo,rms_mV");
  for (uint32_t i = 0; i < N_LINEA; i++) {
    Serial.printf("PRUEBA_LINEA,%lu,%c,%c,%.1f\n", (unsigned long)(i * PRUEBA_LINEA_MS), lineaInstr[i],
                  lineaModelo[i], (double)lineaRms[i]);
  }

  // ---- Pantalla ----
  char lat_txt[16];
  if (latMedia < 0) snprintf(lat_txt, sizeof(lat_txt), "--");
  else snprintf(lat_txt, sizeof(lat_txt), "%.0f ms", latMedia);
  snprintf(textoResultado, sizeof(textoResultado),
           "Exactitud %s   Sensibilidad %s   Especificidad %s\n"
           "Contracciones detectadas %d/%d   Latencia %s\n"
           "RMS reposo %.1f mV   contraccion %.1f mV",
           pct(exactitud, a1, 8), pct(sensibilidad, a2, 8), pct(especificidad, a3, 8), detectadas, PRUEBA_CICLOS,
           lat_txt, rmsRep < 0 ? 0 : rmsRep, rmsCon < 0 ? 0 : rmsCon);

  // ---- Firestore (evaluacion + datos etiquetados para re-entrenar) ----
  String p;
  p.reserve(12000);
  p = "{\"fields\": {\"fecha\": {\"timestampValue\": \"%FECHA%\"}";
  campo(p, "tipo", strV("prueba_en_vivo"));
  campo(p, "dispositivo", strV("PERLA Ballena (WT32-SC01 Plus) + ESP32 EMG_Modelo"));
  campo(p, "decision_tortuga", strV("modelo"));
  campo(p, "ciclos", intV(PRUEBA_CICLOS));
  campo(p, "fase_ms", intV(PRUEBA_FASE_MS));
  campo(p, "margen_ms", intV(PRUEBA_MARGEN_MS));
  campo(p, "vp", intV(VP));
  campo(p, "fn", intV(FN));
  campo(p, "fp", intV(FP));
  campo(p, "vn", intV(VN));
  campo(p, "exactitud", dblV(exactitud, 4));
  campo(p, "sensibilidad", dblV(sensibilidad, 4));
  campo(p, "especificidad", dblV(especificidad, 4));
  campo(p, "precision", dblV(precision, 4));
  campo(p, "f1", dblV(f1, 4));
  campo(p, "contracciones_detectadas", intV(detectadas));
  campo(p, "latencia_media_ms", dblV(latMedia, 0));
  String arr = "{\"arrayValue\": {\"values\": [";
  for (int i = 0; i < PRUEBA_CICLOS; i++) {
    if (i) arr += ",";
    arr += intV(lat[i]);
  }
  arr += "]}}";
  campo(p, "latencias_ms", arr);
  campo(p, "rms_reposo_mV", dblV(rmsRep, 1));
  campo(p, "rms_contraccion_mV", dblV(rmsCon, 1));
  campo(p, "umbral_pantalla_mV", dblV(emgThreshold(), 1));
  campo(p, "mensajes", intV(nPaq));
  campo(p, "mensajes_esperados", intV(esperados));
  // Linea de tiempo = datos etiquetados (etiqueta = instruccion) para evaluar o re-entrenar
  campo(p, "linea_intervalo_ms", intV(PRUEBA_LINEA_MS));
  campo(p, "linea_instruccion", strV(lineaInstr));   // etiqueta: '1' = CONTRAE, '0' = DESCANSA
  campo(p, "linea_modelo", strV(lineaModelo));       // '1' = MOVER, '0' = reposo, '-' = sin mensaje
  arr = "{\"arrayValue\": {\"values\": [";
  for (uint32_t i = 0; i < N_LINEA; i++) {
    if (i) arr += ",";
    arr += dblV(lineaRms[i], 1);
  }
  arr += "]}}";
  campo(p, "linea_rms_mV", arr);
  p += "}}";
  resultado = p;
}

static void verFin() {
  estado = P_FIN;
  caja("PRUEBA TERMINADA", C_MORADO);
  lv_label_set_text(infoTxt, textoResultado);
  lv_label_set_text(nubeTxt, "Esperando para subir a la nube...");
  lv_obj_set_style_text_color(nubeTxt, lv_color_hex(0xFFE81A), 0);
  textoBoton(btnSalir, "SALIR");
  mostrar(btnInicio, false);
  mostrar(btnContinuar, true);
  mostrar(btnRepetir, true);
  mostrar(btnReintentar, false);
}

// =====================================================================================
// Botones
static void clicSalir(lv_event_t *) {
  audioPlaySfx(SFX_BUBBLE);
  if (estado == P_CORRE) {
    cancelar();
    return;
  }
  irA(prevScr);
}

static void clicInicio(lv_event_t *) {
  audioPlaySfx(SFX_BUBBLE);
  iniciar();
}

static void clicContinuar(lv_event_t *) {
  audioPlaySfx(SFX_BUBBLE);
  calPendiente = true;   // CAL al entrar a REHABILITACION / JUEGO
  irA(nullptr);          // seleccion de modo
}

static void clicReintentar(lv_event_t *) {
  audioPlaySfx(SFX_BUBBLE);
  fsIdAntes = firestoreResultId();
  if (firestoreRetry()) {
    mostrar(btnReintentar, false);
    lv_label_set_text(nubeTxt, LV_SYMBOL_UPLOAD " Subiendo a la nube...");
  }
}

static lv_obj_t *boton(const char *texto, lv_coord_t x, lv_coord_t w, uint32_t color, lv_event_cb_t cb) {
  lv_obj_t *b = lv_btn_create(scr);
  lv_obj_set_size(b, w, 46);
  lv_obj_set_pos(b, x, 266);
  lv_obj_set_style_radius(b, 12, 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *l = lv_label_create(b);
  lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(l, lv_color_white(), 0);
  lv_label_set_text(l, texto);
  lv_obj_center(l);
  return b;
}

// =====================================================================================
// API
void pruebaScreenCreate() {
  scr = lv_obj_create(nullptr);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(scr, lv_color_hex(C_FONDO), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

  lv_obj_t *titulo = lv_label_create(scr);
  lv_obj_set_style_text_font(titulo, &lv_font_montserrat_26, 0);
  lv_obj_set_style_text_color(titulo, lv_color_white(), 0);
  lv_label_set_text(titulo, "PRUEBA DEL MODELO");
  lv_obj_align(titulo, LV_ALIGN_TOP_MID, 0, 6);

  cueBox = lv_obj_create(scr);
  lv_obj_clear_flag(cueBox, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(cueBox, 448, 104);
  lv_obj_align(cueBox, LV_ALIGN_TOP_MID, 0, 42);
  lv_obj_set_style_radius(cueBox, 16, 0);
  lv_obj_set_style_border_width(cueBox, 0, 0);
  lv_obj_set_style_bg_opa(cueBox, LV_OPA_COVER, 0);
  cueTxt = lv_label_create(cueBox);
  lv_obj_set_style_text_font(cueTxt, &lv_font_montserrat_26, 0);
  lv_obj_set_style_text_color(cueTxt, lv_color_white(), 0);
  lv_obj_set_style_text_align(cueTxt, LV_TEXT_ALIGN_CENTER, 0);

  modeloTxt = lv_label_create(scr);
  lv_obj_set_style_text_font(modeloTxt, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(modeloTxt, lv_color_white(), 0);
  lv_obj_align(modeloTxt, LV_ALIGN_TOP_MID, 0, 152);

  infoTxt = lv_label_create(scr);
  lv_obj_set_width(infoTxt, 456);
  lv_label_set_long_mode(infoTxt, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(infoTxt, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(infoTxt, lv_color_hex(0xDDE8F0), 0);
  lv_obj_set_style_text_align(infoTxt, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(infoTxt, LV_ALIGN_TOP_MID, 0, 182);

  nubeTxt = lv_label_create(scr);
  lv_obj_set_style_text_font(nubeTxt, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(nubeTxt, lv_color_hex(0xFFE81A), 0);
  lv_obj_align(nubeTxt, LV_ALIGN_TOP_MID, 0, 244);

  btnSalir = boton("SALIR", 12, 130, C_GRIS, clicSalir);
  btnRepetir = boton("REPETIR", 175, 130, C_AZUL, clicInicio);
  btnReintentar = boton("SUBIR OTRA VEZ", 160, 160, C_NARANJA, clicReintentar);
  btnInicio = boton(LV_SYMBOL_PLAY "  INICIO", 318, 150, C_VERDE, clicInicio);
  btnContinuar = boton("CONTINUAR " LV_SYMBOL_RIGHT, 318, 150, C_AZUL, clicContinuar);

  verListo();
}

lv_obj_t *pruebaScreen() { return scr; }

void pruebaScreenOpen() {
  if (scr == nullptr) return;
  lv_obj_t *act = lv_scr_act();
  if (act != scr) prevScr = act;
  if (estado != P_CORRE) verListo();
  abierta = true;
  emgSetUsarModelo(true);   // en esta pantalla decide el MODELO
  lv_scr_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_ON, 300, 0, false);
}

bool pruebaRunning() { return abierta && estado == P_CORRE; }

void pruebaStartOrCancel() {
  if (!abierta) pruebaScreenOpen();
  if (estado == P_CORRE) cancelar();
  else iniciar();
}

bool pruebaTomarCalPendiente() {
  bool c = calPendiente;
  calPendiente = false;
  return c;
}

void pruebaFeed(bool mover, float rmsMv, bool warming) {
  uint32_t now = millis();
  ultMover = mover;
  ultRms = rmsMv;
  ultMsgMs = now;
  if (estado != P_CORRE || !abierta) return;
  if ((int32_t)(now - t0) < 0) return;   // cuenta regresiva
  uint32_t t = now - t0;
  if (t >= DUR_MS) return;                // pruebaLoop cierra la prueba

  uint32_t fase = t / PRUEBA_FASE_MS;
  bool contrae = (fase % 2) == 1;
  uint32_t ciclo = fase / 2;
  uint32_t tin = t % PRUEBA_FASE_MS;

  portENTER_CRITICAL(&pmux);
  paquetes++;
  uint32_t k = t / PRUEBA_LINEA_MS;
  if (k < N_LINEA) {
    lineaRms[k] = rmsMv;
    lineaModelo[k] = mover ? '1' : '0';
  }
  if (warming) {
    calentando++;
  } else if (tin >= PRUEBA_MARGEN_MS) {
    if (contrae) {
      if (mover) vp++; else fn++;
      sumRmsCon += rmsMv;
      nRmsCon++;
    } else {
      if (mover) fp++; else vn++;
      sumRmsRep += rmsMv;
      nRmsRep++;
    }
  }
  if (contrae && mover && ciclo < (uint32_t)PRUEBA_CICLOS && latencia[ciclo] < 0) latencia[ciclo] = (int32_t)tin;
  portEXIT_CRITICAL(&pmux);
}

void pruebaLoop() {
  if (scr == nullptr || !abierta) return;
  static int vista = 0x7fffffff;   // lo que muestra la caja ahora (para no redibujar en cada vuelta)
  uint32_t now = millis();

  // Decision del modelo en vivo (10 veces por segundo)
  static uint32_t lastLive = 0;
  if (now - lastLive >= 100) {
    lastLive = now;
    char b[64];
    if (ultMsgMs == 0 || now - ultMsgMs > SIN_DATOS_MS) {
      lv_label_set_text(modeloTxt, "Modelo: sin datos de la EMG");
      lv_obj_set_style_text_color(modeloTxt, lv_color_hex(C_ROJO), 0);
    } else {
      snprintf(b, sizeof(b), "Modelo: %s   (RMS %.1f mV)", ultMover ? "MOVER" : "reposo", (double)ultRms);
      lv_label_set_text(modeloTxt, b);
      lv_obj_set_style_text_color(modeloTxt, ultMover ? lv_color_hex(0x5CE65C) : lv_color_white(), 0);
    }
  }

  if (estado == P_CORRE) {
    int32_t rel = (int32_t)(now - t0);
    if (rel >= (int32_t)DUR_MS) {
      cerrarPrueba();
      verFin();
      vista = 0x7fffffff;
      return;
    }
    if (rel < 0) {
      int seg = (int)((-rel + 999) / 1000);
      if (vista != -seg) {
        vista = -seg;
        char b[32];
        snprintf(b, sizeof(b), "Empieza en %d", seg);
        caja(b, C_GRIS);
      }
      return;
    }
    int fase = rel / (int32_t)PRUEBA_FASE_MS;
    if (vista != fase) {
      vista = fase;
      bool contrae = fase % 2 == 1;
      char b[48];
      snprintf(b, sizeof(b), "%s\nciclo %d / %d", contrae ? "CONTRAE" : "DESCANSA", fase / 2 + 1, PRUEBA_CICLOS);
      caja(b, contrae ? C_VERDE : C_AZUL);
      Serial.printf("[PRUEBA] t=%lu ms ciclo %d/%d -> %s\n", (unsigned long)rel, fase / 2 + 1, PRUEBA_CICLOS,
                    contrae ? "CONTRAE" : "DESCANSA");
    }
    return;
  }
  vista = 0x7fffffff;

  if (estado == P_FIN) {
    // Subir a Firestore en cuanto se pueda
    if (!subidaPedida && !firestoreBusy()) {
      fsIdAntes = firestoreResultId();
      subidaPedida = firestoreUploadDoc(PRUEBA_COLECCION, resultado, t0, LV_SYMBOL_OK " Prueba guardada en la nube");
      if (subidaPedida) {
        Serial.println("[PRUEBA] subiendo a Firestore (" PRUEBA_COLECCION ")...");
        lv_label_set_text(nubeTxt, LV_SYMBOL_UPLOAD " Subiendo a la nube...");
      }
    }
    static uint32_t lastNube = 0;
    if (subidaPedida && now - lastNube >= 300) {
      lastNube = now;
      if (firestoreBusy()) {
        // sigue subiendo
      } else if (firestoreResultId() != fsIdAntes) {
        if (firestoreState() == FS_OK) {
          lv_label_set_text(nubeTxt, LV_SYMBOL_OK " Guardado en la nube (" PRUEBA_COLECCION ")");
          lv_obj_set_style_text_color(nubeTxt, lv_color_hex(0x5CE65C), 0);
          mostrar(btnReintentar, false);
          mostrar(btnRepetir, true);
        } else {
          lv_label_set_text(nubeTxt, LV_SYMBOL_WARNING " No se subio: revisa el hotspot");
          lv_obj_set_style_text_color(nubeTxt, lv_color_hex(0xFFE81A), 0);
          mostrar(btnRepetir, false);
          mostrar(btnReintentar, true);
        }
      }
    }
  }
}
