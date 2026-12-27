// ESP32-S3 + touch test. One jumper wire on GPIO 4.
// Serial Monitor at 115200. Don't touch the wire for the first 3 seconds.

const int TOUCH_PIN = 4;
float baseline = 0;

void setup() {
  Serial.begin(115200);
  delay(2000);
  Serial.println("ESP32 is working. Measuring normal reading, don't touch...");
  float sum = 0;
  for (int i = 0; i < 50; i++) { sum += touchRead(TOUCH_PIN); delay(20); }
  baseline = sum / 50;
  Serial.printf("Normal = %.0f\n", baseline);
}

void loop() {
  uint32_t v = touchRead(TOUCH_PIN);
  bool touched = v > baseline * 1.20f;
  Serial.printf("reading %lu   normal %.0f   %s\n",
                (unsigned long)v, baseline, touched ? "TOUCHED" : "-");
  delay(300);
}
