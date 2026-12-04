# tva-visualizer
TVA Timeline visualizer for esp32-s3

 * =============================================================================
 * LOKI TVA TEMPORAL VISUALIZER — ESP32-S3 + 1.3" ST7789 (240x240) + Wi-Fi UI
 * =============================================================================
 * Hardware Pinout (Pre-configured for your build):
 *   1.3" ST7789 240x240 SPI (No CS pin):
 *     VCC -> 3V3, GND -> GND, SCL -> GPIO 12, SDA -> GPIO 11,
 *     RES -> GPIO 6, DC -> GPIO 7, BLK -> GPIO 8
 *   MAX98357A (I2S TX Audio Amp):
 *     VIN -> 3V3, GND -> GND, BCLK -> GPIO 15, LRC -> GPIO 16, DIN -> GPIO 17
 *   INMP441 (I2S RX MEMS Mic):
 *     VDD -> 3V3, GND -> GND, L/R -> GND, SCK -> GPIO 4, WS -> GPIO 5, SD -> GPIO 18
 *   Onboard Addressable RGB LED:
 *     GPIO 48
 *
 * Required Library (Install via Arduino Library Manager):
 *   - LovyanGFX by lovyan03
 *
 * Board Settings (Arduino IDE):
 *   - Board: ESP32S3 Dev Module
 *   - USB CDC On Boot: Enabled (recommended for Serial Monitor IP readout)
 * =============================================================================
