// Prueba de hardware: LEDs + motor adelante/atras + lectura de bateria.
// Subir:  arduino-cli compile -b esp32:esp32:XIAO_ESP32C6 -u -p COMx Tortuga/prueba_hardware
// (el firmware normal es Tortuga/Tortuga.ino)

#include <Arduino.h>

constexpr uint8_t PIN_BATT = 0;        // D0
constexpr uint8_t PIN_AIN1 = 1;        // D1
constexpr uint8_t PIN_AIN2 = 2;        // D2
constexpr uint8_t PIN_PWMA = 21;       // D3
constexpr uint8_t PIN_STBY = 19;       // D8
constexpr uint8_t PIN_LED_GREEN = 18;  // D10 -> 270 ohm -> LED verde -> GND
constexpr uint8_t PIN_LED_RED = 17;    // D7

constexpr uint32_t TEST_DUTY = 180;    // ~70% de 255

void leds(bool green, bool red) {
  digitalWrite(PIN_LED_GREEN, green);
  digitalWrite(PIN_LED_RED, red);
}

void printBattery() {
  uint32_t mv = 0;
  for (int i = 0; i < 8; i++) mv += analogReadMilliVolts(PIN_BATT);
  float pinV = mv / 8.0f / 1000.0f;
  Serial.printf("  Bateria: pin D0 = %.2f V -> bateria = %.2f V\n", pinV, pinV * 2.0f);
}

// Igual que MOTOR_REVERSED en main.cpp: el motor esta conectado al reves
constexpr bool MOTOR_REVERSED = true;

void motor(int dir, uint32_t duty) {
  if (MOTOR_REVERSED) dir = -dir;
  ledcWrite(PIN_PWMA, 0);
  digitalWrite(PIN_AIN1, dir > 0);
  digitalWrite(PIN_AIN2, dir < 0);
  ledcWrite(PIN_PWMA, dir == 0 ? 0 : duty);
}

void setup() {
  pinMode(PIN_STBY, OUTPUT);
  digitalWrite(PIN_STBY, LOW);
  pinMode(PIN_AIN1, OUTPUT);
  pinMode(PIN_AIN2, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  leds(false, false);
  analogSetPinAttenuation(PIN_BATT, ADC_11db);
  ledcAttach(PIN_PWMA, 20000, 8);
  motor(0, 0);

  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  delay(1500);
  Serial.println("\n=== PRUEBA DE HARDWARE: LEDs + motor ===");
  digitalWrite(PIN_STBY, HIGH);
}

// true: solo los dos LEDs encendidos (motor apagado); false: ciclo completo de LEDs y motor
constexpr bool RED_ONLY = true;

void loop() {
  if (RED_ONLY) {
    // Motor adelante sin parar al 90%, los dos LEDs encendidos
    digitalWrite(PIN_STBY, HIGH);
    leds(true, true);
    motor(+1, 230);
    Serial.println("Motor ADELANTE (90%), LED verde (D10) y rojo (D7) ENCENDIDOS");
    delay(2000);
    return;
  }

  Serial.println("\n[1] LED verde");
  leds(true, false);
  printBattery();
  delay(1000);

  Serial.println("[2] LED rojo");
  leds(false, true);
  delay(1000);

  Serial.println("[3] Los dos LEDs");
  leds(true, true);
  delay(1000);

  Serial.println("[4] Parpadeo alternado");
  for (int i = 0; i < 6; i++) {
    leds(i % 2 == 0, i % 2 == 1);
    delay(200);
  }
  leds(false, false);

  Serial.println("[5] Motor ADELANTE 2 s (LED verde)");
  leds(true, false);
  motor(+1, TEST_DUTY);
  delay(1000);
  printBattery();  // voltaje con el motor girando
  delay(1000);

  Serial.println("[6] Stop 1 s");
  motor(0, 0);
  leds(false, false);
  delay(1000);

  Serial.println("[7] Motor ATRAS 2 s (LED rojo)");
  leds(false, true);
  motor(-1, TEST_DUTY);
  delay(2000);

  Serial.println("[8] Stop 2 s, se repite");
  motor(0, 0);
  leds(false, false);
  delay(2000);
}
