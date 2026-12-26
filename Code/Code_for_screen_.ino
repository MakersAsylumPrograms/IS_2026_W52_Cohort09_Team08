
#include <TFT_eSPI.h>

TFT_eSPI tft = TFT_eSPI();

void setup() {

  tft.init();
  tft.setRotation(0);

  // Black background
  tft.fillScreen(TFT_BLACK);

  // Yellow face
  tft.fillCircle(120, 160, 80, TFT_YELLOW);

  // Eyes
  tft.fillCircle(90, 135, 8, TFT_BLACK);
  tft.fillCircle(150, 135, 8, TFT_BLACK);

  // Smile
  tft.drawLine(85, 185, 100, 200, TFT_BLACK);
  tft.drawLine(100, 200, 140, 200, TFT_BLACK);
  tft.drawLine(140, 200, 155, 185, TFT_BLACK);

}

void loop() {

}
