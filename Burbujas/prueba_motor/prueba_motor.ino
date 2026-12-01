// Prueba del circuito de la pistola de burbujas (sin pantalla ni ESP-NOW).
// - Espera ESPERA_INICIAL_MS al encender (que el ESP32 arranque sin el motor).
//   Durante la espera el LED parpadea rapido.
// - Arranque suave: sube el PWM de 0 a 100 % en RAMPA_MS (menos pico de corriente).
// - Motor ON_MS encendido, OFF_MS apagado, para siempre.
// El LED naranja de la placa se prende junto con el motor.
// Al arrancar imprime el motivo del reinicio: BROWNOUT = el motor tumbo el voltaje.

constexpr int PIN_MOSFET = D0;        // Gate del IRLZ44N
constexpr uint32_t ESPERA_INICIAL_MS = 3000;
constexpr uint32_t RAMPA_MS = 800;
constexpr uint32_t ON_MS = 3000;
constexpr uint32_t OFF_MS = 3000;
constexpr uint32_t PWM_HZ = 5000;
constexpr uint8_t PWM_BITS = 8;       // duty 0..255

static void led(bool on) { digitalWrite(LED_BUILTIN, on ? LOW : HIGH); }  // activo en bajo

void setup() {
  pinMode(PIN_MOSFET, OUTPUT);
  digitalWrite(PIN_MOSFET, LOW);      // motor apagado al arrancar
  ledcAttach(PIN_MOSFET, PWM_HZ, PWM_BITS);
  ledcWrite(PIN_MOSFET, 0);
  pinMode(LED_BUILTIN, OUTPUT);
  led(false);
  Serial.begin(115200);

  esp_reset_reason_t r = esp_reset_reason();

  // parpadeo rapido durante la espera inicial
  uint32_t t0 = millis();
  while (millis() - t0 < ESPERA_INICIAL_MS) {
    led(((millis() - t0) / 100) % 2 == 0);
    delay(10);
  }
  led(false);
  Serial.printf("[PRUEBA] arranque, motivo de reinicio: %d%s\n", (int)r,
                r == ESP_RST_BROWNOUT ? " (BROWNOUT: se cayo el voltaje)" : "");
}

void loop() {
  Serial.println("[PRUEBA] burbujas ON (rampa)");
  led(true);
  for (uint32_t t = 0; t <= RAMPA_MS; t += 10) {
    ledcWrite(PIN_MOSFET, 255 * t / RAMPA_MS);
    delay(10);
  }
  ledcWrite(PIN_MOSFET, 255);
  delay(ON_MS);

  ledcWrite(PIN_MOSFET, 0);
  led(false);
  Serial.println("[PRUEBA] burbujas OFF");
  delay(OFF_MS);
}
