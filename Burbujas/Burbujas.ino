// Burbujas - XIAO ESP32-C6 en el gatillo de la pistola de burbujas (delfin)
//
// NO hace falta cambiar la pantalla: este XIAO "escucha" en modo promiscuo los
// comandos ESP-NOW que la pantalla le manda a la tortuga (canal ESPNOW_CHANNEL)
// y hace burbujas mientras el comando sea MOTOR_CMD_FORWARD (tortuga avanzando,
// por contraccion o por flecha). Con STOP o REVERSE (REGRESAR) se apaga.
// No responde nada: la pantalla y la tortuga no se enteran de que existe.
//
// Conexion:
//   D0 -> 330 ohm -> Gate del IRLZ44N (110k de Gate a GND)
//   Drain -> Delfin (-), Delfin (+) -> LiPo (+) despues del interruptor
//   1N4007 en paralelo con el motor (raya hacia +), 470 uF entre BAT+ y BAT-
//
// LED naranja de la placa:
//   encendido       = haciendo burbujas
//   parpadeo lento  = no se oye a la pantalla (apagada o en otro canal)
//   apagado         = se oye a la pantalla, esperando contraccion
//
// Prueba sin la pantalla: mantener presionado el boton BOOT -> burbujas.

#include <WiFi.h>
#include <esp_wifi.h>
#include "motor_protocol.h"

// ---- Ajustes ----
constexpr int PIN_MOSFET = D0;            // Gate del IRLZ44N
constexpr int PIN_BOOT = 9;               // boton BOOT de la XIAO (activo en bajo)
constexpr bool LED_ACTIVO_BAJO = true;    // el LED de la XIAO C6 enciende con LOW

// Arranque suave del motor: el PWM sube de 0 a 100 % en este tiempo
// (evita el pico de corriente que tumba la LiPo).
constexpr uint32_t RAMPA_MS = 800;
constexpr uint32_t PWM_HZ = 5000;

// Tiempo minimo encendido: aunque la contraccion sea muy corta, el motor
// gira al menos esto para que alcance a salir una burbuja.
constexpr uint32_t BURBUJAS_MIN_MS = 1000;

// Tiempo maximo seguido (proteccion del motor y del jabon). 0 = sin limite.
constexpr uint32_t BURBUJAS_MAX_MS = 15000;

// La pantalla manda STOP cada ~1 s aunque no pase nada: si no se oye nada en
// este tiempo, se considera desconectada.
constexpr uint32_t ENLACE_TIMEOUT_MS = 2500;

// ---- Estado compartido con el callback de Wi-Fi ----
static volatile uint32_t ultimoMsgMs = 0;      // ultimo comando de motor oido (cualquiera)
static volatile uint32_t ultimoForwardMs = 0;  // ultimo FORWARD oido
static volatile uint8_t ultimoCmd = MOTOR_CMD_STOP;

// Un paquete ESP-NOW es una trama de gestion "action" (vendor specific de Espressif):
//   [0..23]  cabecera 802.11 (byte 0 = 0xD0)
//   [24]     categoria 0x7F, [25..27] OUI 18:FE:34, [28..31] aleatorio
//   [32..]   elemento: 0xDD, largo, 18:FE:34, tipo 0x04, version, datos...
static void onSniff(void *buf, wifi_promiscuous_pkt_type_t tipo) {
  if (tipo != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
  const uint8_t *p = pkt->payload;
  int len = (int)pkt->rx_ctrl.sig_len - 4;  // sin el FCS
  if (len < 32 + 7 + (int)sizeof(MotorMsg)) return;
  if (p[0] != 0xD0 || p[24] != 0x7F || p[25] != 0x18 || p[26] != 0xFE || p[27] != 0x34) return;

  // buscar el elemento de ESP-NOW (normalmente esta en el byte 32)
  for (int i = 32; i + 7 + (int)sizeof(MotorMsg) <= len; i += 2 + p[i + 1]) {
    const uint8_t *e = p + i;
    if (e[0] != 0xDD || e[2] != 0x18 || e[3] != 0xFE || e[4] != 0x34 || e[5] != 0x04) continue;
    const uint8_t *datos = e + 7;
    // MotorMsg: magic 0x7A, cmd 0..2, speed
    if (datos[0] != MOTOR_MSG_MAGIC || datos[1] > MOTOR_CMD_REVERSE) return;
    uint32_t ahora = millis();
    ultimoMsgMs = ahora;
    ultimoCmd = datos[1];
    if (datos[1] == MOTOR_CMD_FORWARD) ultimoForwardMs = ahora;
    return;
  }
}

static void setLed(bool on) {
  digitalWrite(LED_BUILTIN, (on != LED_ACTIVO_BAJO) ? HIGH : LOW);
}

// duty 0..255; encendidoMs = cuanto lleva encendido (para la rampa)
static void setMotor(bool on, uint32_t encendidoMs = 0) {
  uint32_t duty = 0;
  if (on) duty = encendidoMs >= RAMPA_MS ? 255 : 255 * encendidoMs / RAMPA_MS;
  ledcWrite(PIN_MOSFET, duty);
}

void setup() {
  pinMode(PIN_MOSFET, OUTPUT);
  digitalWrite(PIN_MOSFET, LOW);  // lo primero: motor apagado
  ledcAttach(PIN_MOSFET, PWM_HZ, 8);
  setMotor(false);
  pinMode(LED_BUILTIN, OUTPUT);
  setLed(false);
  pinMode(PIN_BOOT, INPUT_PULLUP);

  Serial.begin(115200);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_ps(WIFI_PS_NONE);  // sin ahorro de energia: no perder paquetes

  wifi_promiscuous_filter_t filtro = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
  esp_wifi_set_promiscuous_filter(&filtro);
  esp_wifi_set_promiscuous_rx_cb(onSniff);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);

  delay(200);
  Serial.printf("[BURBUJAS] escuchando a la pantalla en el canal %u\n", ESPNOW_CHANNEL);
}

void loop() {
  static bool encendido = false;
  static uint32_t encendidoDesdeMs = 0;
  static bool bloqueadoPorMax = false;
  static bool enlaceAntes = false;

  uint32_t ahora = millis();

  // copia del estado del callback (lecturas de 32 bits: atomicas en el C6)
  uint32_t tMsg = ultimoMsgMs;
  uint32_t tFwd = ultimoForwardMs;
  uint8_t cmd = ultimoCmd;

  bool enlace = tMsg != 0 && ahora - tMsg < ENLACE_TIMEOUT_MS;
  bool boton = digitalRead(PIN_BOOT) == LOW;

  if (enlace != enlaceAntes) {
    enlaceAntes = enlace;
    Serial.println(enlace ? "[BURBUJAS] se oye a la pantalla" : "[BURBUJAS] no se oye a la pantalla");
  }

  // la tortuga avanza y los comandos siguen llegando (mismo failsafe que la tortuga)
  bool tortugaAvanza = cmd == MOTOR_CMD_FORWARD && tFwd != 0 && ahora - tFwd < MOTOR_FAILSAFE_MS;
  bool quiere = tortugaAvanza || boton;

  // proteccion: despues de BURBUJAS_MAX_MS seguidos, apagar hasta que se suelte
  if (!quiere) bloqueadoPorMax = false;
  if (bloqueadoPorMax) quiere = false;

  // mantener encendido al menos BURBUJAS_MIN_MS
  bool debeEstar = quiere || (encendido && ahora - encendidoDesdeMs < BURBUJAS_MIN_MS);

  if (debeEstar && encendido && BURBUJAS_MAX_MS > 0 && ahora - encendidoDesdeMs >= BURBUJAS_MAX_MS) {
    bloqueadoPorMax = true;
    debeEstar = false;
    Serial.println("[BURBUJAS] tiempo maximo alcanzado, apagando");
  }

  if (debeEstar != encendido) {
    encendido = debeEstar;
    if (encendido) encendidoDesdeMs = ahora;
    Serial.printf("[BURBUJAS] %s (%s)\n", encendido ? "ON" : "OFF",
                  boton ? "boton BOOT" : tortugaAvanza ? "tortuga avanza" : "fin");
  }

  setMotor(encendido, ahora - encendidoDesdeMs);  // con rampa

  // LED
  if (encendido) {
    setLed(true);
  } else if (!enlace) {
    setLed((ahora / 500) % 2 == 0);  // parpadeo lento: no se oye a la pantalla
  } else {
    setLed(false);
  }

  delay(5);
}
