// Tortuga - receptor ESP-NOW: un motor N20 con TB6612FNG (canal A)
// Placa: Seeed Studio XIAO ESP32-C6 - Arduino core 3.x

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_sleep.h>

#include "motor_protocol.h"
#include "tortuga_tipos.h"

#if !defined(CONFIG_IDF_TARGET_ESP32C6) || !defined(ARDUINO_XIAO_ESP32C6)
#error "Este firmware es solo para Seeed Studio XIAO ESP32-C6"
#endif
//Pines
// Solo D0-D2 tienen ADC en el XIAO ESP32-C6: D0 queda para la bateria y STBY pasa a D8
constexpr uint8_t PIN_BATT = 0;   // D0 (A0) <- punto medio del divisor 110k/110k
constexpr uint8_t PIN_AIN1 = 1;   // D1 -> AIN1
constexpr uint8_t PIN_AIN2 = 2;   // D2 -> AIN2
constexpr uint8_t PIN_PWMA = 21;  // D3 -> PWMA
constexpr uint8_t PIN_STBY = 19;  // D8 -> STBY
constexpr uint8_t PIN_LED_GREEN = 18;  // D10 -> 270 ohm -> LED verde -> GND
constexpr uint8_t PIN_LED_RED = 17;    // D7 -> 270 ohm -> LED rojo -> GND

// true = el motor esta conectado al reves en AO1/AO2: invierte adelante/atras
// (mas facil que voltear los cables con la tortuga armada)
constexpr bool MOTOR_REVERSED = true;

// ---- Bateria (LiPo 1S 3.7 V 400 mAh) -------------------------------------
// Margen amplio para no dañar la LiPo (se daña si baja de ~3.0 V):
//   >= 3.60 V          OK       verde fijo
//   3.40 - 3.60 V      BAJA     rojo parpadeando (cargar pronto; ~15 % restante)
//   <  3.40 V          CORTE    rojo parpadeo rapido, el motor NO se mueve
//   <  3.30 V (10 s)   APAGADO  deep sleep; despierta cada 60 s a revisar (por si se esta cargando)
// Para subir de nivel hay que pasar el umbral + BATT_HYST_MV (no parpadea en el limite).
// El voltaje se evalua con el motor detenido (al girar baja ~0.1 V y daria falsas alarmas).
constexpr float BATT_DIVIDER = 2.0;          // 110k / (110k + 110k): el pin ve la mitad
constexpr float BATT_CAL = 1.00;             // (voltaje del multimetro) / (voltaje que imprime)
constexpr uint16_t BATT_LOW_MV = 3600;
constexpr uint16_t BATT_CUTOFF_MV = 3400;
constexpr uint16_t BATT_SLEEP_MV = 3300;
constexpr uint32_t BATT_SLEEP_AFTER_MS = 10000;
constexpr uint32_t BATT_SLEEP_CHECK_S = 60;   // en deep sleep: revisar cada 60 s
constexpr uint16_t BATT_UNDER_LOAD_CUTOFF_MV = 3200;  // con el motor girando: corte si baja de esto 3 s
constexpr uint16_t BATT_ABSENT_MV = 2500;     // debajo: no hay bateria (switch apagado y USB conectado)
constexpr uint16_t BATT_HYST_MV = 100;
constexpr uint32_t BATT_SAMPLE_MS = 200;
constexpr uint32_t BATT_REST_MS = 1000;       // motor parado este tiempo = voltaje "en reposo"
constexpr uint32_t BATT_BLINK_SLOW_MS = 500;
constexpr uint32_t BATT_BLINK_FAST_MS = 150;

//PWM (LEDC, API de Arduino core 3.x) 
constexpr uint32_t PWM_FREQ_HZ = 20000;  // 20 kHz: inaudible, < 100 kHz max del TB6612FNG
constexpr uint8_t PWM_RES_BITS = 8;      // duty 0..255
constexpr uint32_t PWM_DUTY_MAX = (1u << PWM_RES_BITS) - 1;

// ---- Tiempos -----------------------------------------------------------
constexpr uint32_t STARTUP_STOP_MS = 2000;

// Diagnostico
constexpr bool DIAG_HOLD_FORWARD = false;

// ---- Ultimo comando recibido (escrito en el callback de ESP-NOW) -------
portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint8_t rxCmd = MOTOR_CMD_STOP;
volatile uint8_t rxSpeed = 0;
volatile uint32_t rxLastMs = 0;
volatile bool rxAny = false;

// Para la bateria: cuando se detuvo el motor por ultima vez (0 = esta girando)
uint32_t motorStoppedSinceMs = 1;
int8_t motorDir = 0;  // 1 = AIN1 alto, -1 = AIN2 alto, 0 = parado

void motorStop() {
  ledcWrite(PIN_PWMA, 0);
  digitalWrite(PIN_AIN1, LOW);
  digitalWrite(PIN_AIN2, LOW);
  if (motorDir != 0 || motorStoppedSinceMs == 0) motorStoppedSinceMs = millis() | 1;
  motorDir = 0;
}

// ain1High = true: AIN1 alto, AIN2 bajo. MOTOR_REVERSED invierte "adelante" y "atras".
void motorDrive(bool ain1High, uint32_t duty) {
  int8_t dir = ain1High ? 1 : -1;
  if (dir != motorDir) {
    // Primero PWM a 0 para no cambiar de direccion con el puente activo
    ledcWrite(PIN_PWMA, 0);
    digitalWrite(PIN_AIN1, ain1High ? HIGH : LOW);
    digitalWrite(PIN_AIN2, ain1High ? LOW : HIGH);
    motorDir = dir;
  }
  // Misma direccion (p. ej. velocidad segun la contraccion): solo cambia el PWM
  ledcWrite(PIN_PWMA, duty);
  motorStoppedSinceMs = 0;
}

void motorForward(uint32_t duty) { motorDrive(!MOTOR_REVERSED, duty); }
void motorReverse(uint32_t duty) { motorDrive(MOTOR_REVERSED, duty); }

// Firma de Arduino core 3.x (ESP-IDF 5): recibe esp_now_recv_info_t, no la MAC
void onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len != sizeof(MotorMsg)) {
    return;
  }
  MotorMsg msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.magic != MOTOR_MSG_MAGIC || msg.cmd > MOTOR_CMD_REVERSE) {
    return;
  }
  portENTER_CRITICAL(&rxMux);
  rxCmd = msg.cmd;
  rxSpeed = msg.speed;
  rxLastMs = millis();
  rxAny = true;
  portEXIT_CRITICAL(&rxMux);
}

// enum BattLevel: ver tortuga_tipos.h
BattLevel battLevel = BATT_OK;  // el loop no mueve el motor en BATT_CUTOFF

const char *battName(BattLevel level) {
  switch (level) {
    case BATT_OK: return "OK";
    case BATT_LOW: return "BAJA (cargar pronto)";
    case BATT_CUTOFF: return "CORTE (motor desactivado, cargar)";
    default: return "sin bateria (solo USB)";
  }
}

BattLevel battLevelFor(int32_t mv) {
  if (mv < BATT_ABSENT_MV) return BATT_ABSENT;
  if (mv < BATT_CUTOFF_MV) return BATT_CUTOFF;
  if (mv < BATT_LOW_MV) return BATT_LOW;
  return BATT_OK;
}

// Porcentaje para la pantalla. 0 % = corte del motor (3.40 V), no la bateria vacia:
// asi "0 %" todavia deja margen y la LiPo no se daña. 15 % = umbral de BAJA (3.60 V).
uint8_t lipoPercent(float mv) {
  static const uint16_t v[] = {3400, 3500, 3600, 3700, 3800, 3900, 4000, 4100, 4200};
  static const uint8_t p[] = {0, 5, 15, 30, 45, 60, 75, 88, 100};
  constexpr int N = sizeof(v) / sizeof(v[0]);
  if (mv <= v[0]) return 0;
  for (int i = 1; i < N; i++) {
    if (mv <= v[i]) return p[i - 1] + (uint8_t)((mv - v[i - 1]) * (p[i] - p[i - 1]) / (v[i] - v[i - 1]));
  }
  return 100;
}

float readBatteryMv() {
  uint32_t pinMv = 0;
  for (int i = 0; i < 8; i++) {
    pinMv += analogReadMilliVolts(PIN_BATT);
  }
  return pinMv / 8.0f * BATT_DIVIDER * BATT_CAL;
}

// Deep sleep para proteger la bateria. Despierta cada BATT_SLEEP_CHECK_S y vuelve a
// empezar (setup): si la bateria se cargo, sigue normal; si no, se vuelve a dormir.
void batterySleep(float mv) {
  Serial.printf("Bateria %.2f V: APAGADO para proteger la LiPo. Cargala (switch ON + USB).\n", mv / 1000.0f);
  motorStop();
  digitalWrite(PIN_STBY, LOW);
  for (int i = 0; i < 6; i++) {  // aviso: 3 destellos rojos
    digitalWrite(PIN_LED_GREEN, LOW);
    digitalWrite(PIN_LED_RED, i % 2 == 0);
    delay(150);
  }
  digitalWrite(PIN_LED_RED, LOW);
  Serial.flush();
  esp_sleep_enable_timer_wakeup((uint64_t)BATT_SLEEP_CHECK_S * 1000000ULL);
  esp_deep_sleep_start();
}

// Manda la bateria a la pantalla por broadcast (no necesita su MAC).
// La pantalla tambien lo usa para saber que la tortuga esta encendida.
const uint8_t BROADCAST_ADDR[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

void sendTelemetry(float mv) {
  TelemetryMsg m;
  m.magic = TELEMETRY_MSG_MAGIC;
  m.battery_mv = (uint16_t)mv;
  m.battery_pct = lipoPercent(mv);
  esp_now_send(BROADCAST_ADDR, (const uint8_t *)&m, sizeof(m));
}

// Lee la bateria, decide el nivel y actualiza los LEDs.
void updateBattery() {
  static uint32_t lastSampleMs = 0;
  static float filteredMv = -1;  // todas las lecturas (con o sin motor)
  static float restMv = -1;      // solo con el motor parado >= BATT_REST_MS
  static uint32_t lastPrintMs = 0;
  static uint32_t sleepLowSinceMs = 0;
  static uint32_t loadLowSinceMs = 0;

  uint32_t now = millis();
  if (now - lastSampleMs >= BATT_SAMPLE_MS) {
    lastSampleMs = now;
    float mv = readBatteryMv();
    filteredMv = (filteredMv < 0) ? mv : filteredMv * 0.9f + mv * 0.1f;

    bool resting = motorStoppedSinceMs != 0 && now - motorStoppedSinceMs >= BATT_REST_MS;
    if (restMv < 0) {
      restMv = mv;
    } else if (resting) {
      restMv = restMv * 0.9f + mv * 0.1f;
    }

    // Bajar de nivel es inmediato; subir requiere pasar el umbral + histeresis
    BattLevel down = battLevelFor((int32_t)restMv);
    BattLevel up = battLevelFor((int32_t)restMv - BATT_HYST_MV);
    BattLevel next = (down < battLevel) ? down : (up > battLevel ? up : battLevel);
    if (restMv < BATT_ABSENT_MV) next = BATT_ABSENT;

    // Con el motor girando sin parar el voltaje en reposo no se actualiza:
    // si aun asi cae mucho durante 3 s, se corta igual.
    if (!resting && filteredMv >= BATT_ABSENT_MV && filteredMv < BATT_UNDER_LOAD_CUTOFF_MV) {
      if (loadLowSinceMs == 0) loadLowSinceMs = now;
      if (now - loadLowSinceMs >= 3000) next = BATT_CUTOFF;
    } else {
      loadLowSinceMs = 0;
    }

    if (next != battLevel || now - lastPrintMs > 10000) {
      Serial.printf("Bateria: %.2f V en reposo, %.2f V ahora (%s, %u%%)\n", restMv / 1000.0f,
                    filteredMv / 1000.0f, battName(next), lipoPercent(restMv));
      lastPrintMs = now;
    }
    battLevel = next;

    // Muy baja por 10 s seguidos (motor parado) -> deep sleep para proteger la LiPo
    if (resting && restMv >= BATT_ABSENT_MV && restMv < BATT_SLEEP_MV) {
      if (sleepLowSinceMs == 0) sleepLowSinceMs = now;
      if (now - sleepLowSinceMs >= BATT_SLEEP_AFTER_MS) batterySleep(restMv);
    } else {
      sleepLowSinceMs = 0;
    }
  }

  static uint32_t lastTelemetryMs = 0;
  if (restMv >= 0 && now - lastTelemetryMs >= TELEMETRY_PERIOD_MS) {
    lastTelemetryMs = now;
    sendTelemetry(restMv);
  }

  // Verde = todo bien. Rojo parpadeando = bateria baja. Rojo rapido = motor desactivado.
  // Sin bateria (switch apagado, solo USB): verde, porque la tortuga si esta encendida.
  bool slowBlink = (now / BATT_BLINK_SLOW_MS) % 2;
  bool fastBlink = (now / BATT_BLINK_FAST_MS) % 2;
  digitalWrite(PIN_LED_GREEN, battLevel == BATT_OK || battLevel == BATT_ABSENT);
  digitalWrite(PIN_LED_RED, (battLevel == BATT_LOW && slowBlink) || (battLevel == BATT_CUTOFF && fastBlink));
}

const char *cmdName(uint8_t cmd) {
  switch (cmd) {
    case MOTOR_CMD_FORWARD: return "Forward";
    case MOTOR_CMD_REVERSE: return "Reverse";
    default: return "Stop";
  }
}

void setup() {
  // 1) Estado seguro lo antes posible: driver en standby, sin direccion, sin PWM
  pinMode(PIN_STBY, OUTPUT);
  digitalWrite(PIN_STBY, LOW);
  pinMode(PIN_AIN1, OUTPUT);
  digitalWrite(PIN_AIN1, LOW);
  pinMode(PIN_AIN2, OUTPUT);
  digitalWrite(PIN_AIN2, LOW);

  pinMode(PIN_LED_GREEN, OUTPUT);
  digitalWrite(PIN_LED_GREEN, HIGH);  // encendida
  pinMode(PIN_LED_RED, OUTPUT);
  digitalWrite(PIN_LED_RED, LOW);
  // El ADC ya usa 11 dB por defecto (rango ~0-3.1 V); el pin ve maximo 2.1 V

  Serial.begin(115200);
  // Con el USB conectado a la PC pero sin monitor abierto, cada print bloqueaba
  // hasta 100 ms (buffer lleno) y retrasaba los comandos del motor
  Serial.setTxTimeoutMs(0);
  delay(500);  // tiempo para que el USB-CDC enumere y no perder los primeros mensajes

  // Proteccion de la bateria al arrancar (o al despertar del deep sleep):
  // si sigue muy baja, se vuelve a dormir sin encender el radio ni el motor.
  {
    bool wokeFromBatterySleep = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
    float mv = readBatteryMv();
    uint16_t minMv = wokeFromBatterySleep ? BATT_SLEEP_MV + BATT_HYST_MV : BATT_SLEEP_MV;
    Serial.printf("Bateria al arrancar: %.2f V%s\n", mv / 1000.0f,
                  wokeFromBatterySleep ? " (despierta del apagado por bateria)" : "");
    if (mv >= BATT_ABSENT_MV && mv < minMv) {
      batterySleep(mv);
    }
  }

  if (!ledcAttach(PIN_PWMA, PWM_FREQ_HZ, PWM_RES_BITS)) {
    Serial.println("ERROR: ledcAttach failed on PWMA, motor stays disabled");
    while (true) {
      delay(1000);
    }
  }
  ledcWrite(PIN_PWMA, 0);

  Serial.println();
  Serial.println("Tortuga motor receiver (ESP-NOW)");
  Serial.printf("STBY=GPIO%u AIN1=GPIO%u AIN2=GPIO%u PWMA=GPIO%u\n",
                PIN_STBY, PIN_AIN1, PIN_AIN2, PIN_PWMA);
  Serial.printf("BATT=GPIO%u LED verde=GPIO%u LED rojo=GPIO%u\n",
                PIN_BATT, PIN_LED_GREEN, PIN_LED_RED);

  // 2) ESP-NOW: modo estacion sin conectarse a ninguna red, canal fijo
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.println("ERROR: esp_now_init failed, motor stays disabled");
    while (true) {
      delay(1000);
    }
  }
  esp_now_register_recv_cb(onEspNowRecv);

  esp_now_peer_info_t bcast = {};
  memcpy(bcast.peer_addr, BROADCAST_ADDR, 6);
  bcast.channel = ESPNOW_CHANNEL;
  bcast.encrypt = false;
  if (esp_now_add_peer(&bcast) != ESP_OK) {
    Serial.println("WARN: no se pudo agregar el peer broadcast (sin telemetria de bateria)");
  }

  // Esta es la MAC que hay que poner en el control (WT32-SC01 Plus)
  Serial.printf("XIAO MAC: %s  channel %u\n", WiFi.macAddress().c_str(), ESPNOW_CHANNEL);

  // 3) Motor detenido 2 s con el driver aun en standby
  motorStop();
  delay(STARTUP_STOP_MS);

  // 4) Solo despues de inicializar todo se saca al driver de standby
  digitalWrite(PIN_STBY, HIGH);
  Serial.println("STBY enabled, waiting for commands");
}

void loop() {
  if (DIAG_HOLD_FORWARD) {
    motorForward(PWM_DUTY_MAX);
    Serial.println("DIAG: Forward 100% (STBY=H AIN1=H AIN2=L PWMA=H)");
    delay(1000);
    return;
  }

  static uint8_t appliedCmd = MOTOR_CMD_STOP;
  static uint8_t appliedSpeed = 0;
  static uint32_t lastStatusMs = 0;

  portENTER_CRITICAL(&rxMux);
  uint8_t cmd = rxCmd;
  uint8_t speed = rxSpeed;
  uint32_t lastMs = rxLastMs;
  bool any = rxAny;
  portEXIT_CRITICAL(&rxMux);

  // Failsafe: sin mensajes recientes (o ninguno aun) -> stop
  bool timedOut = !any || (millis() - lastMs > MOTOR_FAILSAFE_MS);
  if (timedOut || battLevel == BATT_CUTOFF) {  // bateria en corte: el motor no se mueve
    cmd = MOTOR_CMD_STOP;
    speed = 0;
  }

  // Solo tocar el puente cuando cambia el comando, para no cortar el PWM en cada vuelta
  if (cmd != appliedCmd || speed != appliedSpeed) {
    switch (cmd) {
      case MOTOR_CMD_FORWARD: motorForward(speed); break;
      case MOTOR_CMD_REVERSE: motorReverse(speed); break;
      default: motorStop(); break;
    }
    Serial.printf("%s speed %u%s\n", cmdName(cmd), speed,
                  (timedOut && any && appliedCmd != MOTOR_CMD_STOP) ? " (failsafe: no signal)" : "");
    appliedCmd = cmd;
    appliedSpeed = speed;
  }

  updateBattery();

  // Recordatorio periodico de la MAC mientras no haya llegado ningun mensaje
  if (!any && millis() - lastStatusMs > 3000) {
    lastStatusMs = millis();
    Serial.printf("Waiting for WT32... XIAO MAC: %s\n", WiFi.macAddress().c_str());
  }

  delay(5);
}
