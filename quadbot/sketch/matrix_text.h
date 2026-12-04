// matrix_text.h - non-blocking scrolling text on the 8x13 LED matrix.
//   textStart("HELLO");   // starts scrolling once, right to left
//   textUpdate();         // call from loop(); redraws only when the text moves
//   textBusy()            // true until the text has scrolled off
// ArduinoGraphics' endText(SCROLL_LEFT) blocks while scrolling, which would freeze the
// servos, so this draws its own 3x5 font into a frame buffer (matrix.draw, levels 0-7).
#pragma once
#include <Arduino_LED_Matrix.h>

const int MX_ROWS = 8, MX_COLS = 13;
const int TEXT_ROW0 = 1;                  // top row of the 5-row font
const unsigned long TEXT_COL_MS = 90;     // scroll speed: one column every 90 ms
const uint8_t TEXT_LEVEL = 7;             // brightness 0-7

struct Glyph { char c; uint8_t w; uint8_t rows[5]; };   // rows: bit pattern, MSB = left

// Upper case, digits and common punctuation. Lower case is drawn as upper case;
// anything else is drawn as '?'.
const Glyph FONT[] = {
  {' ', 2, {0, 0, 0, 0, 0}},
  {'!', 1, {1, 1, 1, 0, 1}},
  {'"', 3, {0b101, 0b101, 0, 0, 0}},
  {'#', 3, {0b101, 0b111, 0b101, 0b111, 0b101}},
  {'%', 3, {0b101, 0b001, 0b010, 0b100, 0b101}},
  {'\'', 1, {1, 1, 0, 0, 0}},
  {'(', 2, {0b01, 0b10, 0b10, 0b10, 0b01}},
  {')', 2, {0b10, 0b01, 0b01, 0b01, 0b10}},
  {'*', 3, {0, 0b101, 0b010, 0b101, 0}},
  {'+', 3, {0, 0b010, 0b111, 0b010, 0}},
  {',', 2, {0, 0, 0, 0b01, 0b10}},
  {'-', 3, {0, 0, 0b111, 0, 0}},
  {'.', 1, {0, 0, 0, 0, 1}},
  {'/', 3, {0b001, 0b001, 0b010, 0b100, 0b100}},
  {'0', 3, {0b111, 0b101, 0b101, 0b101, 0b111}},
  {'1', 3, {0b010, 0b110, 0b010, 0b010, 0b111}},
  {'2', 3, {0b111, 0b001, 0b111, 0b100, 0b111}},
  {'3', 3, {0b111, 0b001, 0b011, 0b001, 0b111}},
  {'4', 3, {0b101, 0b101, 0b111, 0b001, 0b001}},
  {'5', 3, {0b111, 0b100, 0b111, 0b001, 0b111}},
  {'6', 3, {0b111, 0b100, 0b111, 0b101, 0b111}},
  {'7', 3, {0b111, 0b001, 0b010, 0b010, 0b010}},
  {'8', 3, {0b111, 0b101, 0b111, 0b101, 0b111}},
  {'9', 3, {0b111, 0b101, 0b111, 0b001, 0b111}},
  {':', 1, {0, 1, 0, 1, 0}},
  {';', 2, {0, 0b01, 0, 0b01, 0b10}},
  {'<', 3, {0b001, 0b010, 0b100, 0b010, 0b001}},
  {'=', 3, {0, 0b111, 0, 0b111, 0}},
  {'>', 3, {0b100, 0b010, 0b001, 0b010, 0b100}},
  {'?', 3, {0b110, 0b001, 0b010, 0, 0b010}},
  {'A', 3, {0b010, 0b101, 0b111, 0b101, 0b101}},
  {'B', 3, {0b110, 0b101, 0b110, 0b101, 0b110}},
  {'C', 3, {0b011, 0b100, 0b100, 0b100, 0b011}},
  {'D', 3, {0b110, 0b101, 0b101, 0b101, 0b110}},
  {'E', 3, {0b111, 0b100, 0b110, 0b100, 0b111}},
  {'F', 3, {0b111, 0b100, 0b110, 0b100, 0b100}},
  {'G', 3, {0b011, 0b100, 0b101, 0b101, 0b011}},
  {'H', 3, {0b101, 0b101, 0b111, 0b101, 0b101}},
  {'I', 3, {0b111, 0b010, 0b010, 0b010, 0b111}},
  {'J', 3, {0b001, 0b001, 0b001, 0b101, 0b010}},
  {'K', 3, {0b101, 0b101, 0b110, 0b101, 0b101}},
  {'L', 3, {0b100, 0b100, 0b100, 0b100, 0b111}},
  {'M', 5, {0b10001, 0b11011, 0b10101, 0b10001, 0b10001}},
  {'N', 4, {0b1001, 0b1101, 0b1011, 0b1001, 0b1001}},
  {'O', 3, {0b010, 0b101, 0b101, 0b101, 0b010}},
  {'P', 3, {0b110, 0b101, 0b110, 0b100, 0b100}},
  {'Q', 3, {0b010, 0b101, 0b101, 0b110, 0b011}},
  {'R', 3, {0b110, 0b101, 0b110, 0b101, 0b101}},
  {'S', 3, {0b011, 0b100, 0b010, 0b001, 0b110}},
  {'T', 3, {0b111, 0b010, 0b010, 0b010, 0b010}},
  {'U', 3, {0b101, 0b101, 0b101, 0b101, 0b111}},
  {'V', 3, {0b101, 0b101, 0b101, 0b101, 0b010}},
  {'W', 5, {0b10001, 0b10001, 0b10101, 0b10101, 0b01010}},
  {'X', 3, {0b101, 0b101, 0b010, 0b101, 0b101}},
  {'Y', 3, {0b101, 0b101, 0b010, 0b010, 0b010}},
  {'Z', 3, {0b111, 0b001, 0b010, 0b100, 0b111}},
  {'_', 3, {0, 0, 0, 0, 0b111}},
};
const int N_GLYPHS = sizeof(FONT) / sizeof(FONT[0]);

Arduino_LED_Matrix matrix;
uint8_t mxFrame[MX_ROWS * MX_COLS];
char textBuf[24] = "";
int textWidthPx = 0;
int textX = 0;                            // column of the text's left edge
bool textOn = false;
unsigned long textLastMs = 0;

const Glyph *findGlyph(char c) {
  if (c >= 'a' && c <= 'z') c -= 32;
  for (int i = 0; i < N_GLYPHS; i++) if (FONT[i].c == c) return &FONT[i];
  for (int i = 0; i < N_GLYPHS; i++) if (FONT[i].c == '?') return &FONT[i];
  return &FONT[0];
}

void textDraw() {
  memset(mxFrame, 0, sizeof(mxFrame));
  int x = textX;
  for (int i = 0; textBuf[i]; i++) {
    const Glyph *g = findGlyph(textBuf[i]);
    for (int r = 0; r < 5; r++)
      for (int c = 0; c < g->w; c++)
        if ((g->rows[r] >> (g->w - 1 - c)) & 1) {
          int col = x + c;
          if (col >= 0 && col < MX_COLS) mxFrame[(TEXT_ROW0 + r) * MX_COLS + col] = TEXT_LEVEL;
        }
    x += g->w + 1;
  }
  matrix.draw(mxFrame);
}

void textBegin() {
  matrix.begin();
  matrix.setGrayscaleBits(3);             // levels 0-7
  matrix.clear();
}

void textStop() {
  textOn = false;
  memset(mxFrame, 0, sizeof(mxFrame));
  matrix.draw(mxFrame);
}

// Scroll `s` once from the right edge until it has left on the left (max 20 chars).
void textStart(const String &s) {
  s.substring(0, 20).toCharArray(textBuf, sizeof(textBuf));
  textWidthPx = 0;
  for (int i = 0; textBuf[i]; i++) textWidthPx += findGlyph(textBuf[i])->w + 1;
  textX = MX_COLS;
  textOn = true;
  textLastMs = millis();
  textDraw();
}

bool textBusy() { return textOn; }

void textUpdate() {
  if (!textOn || millis() - textLastMs < TEXT_COL_MS) return;
  textLastMs = millis();
  textX--;
  if (textX < -textWidthPx) { textStop(); return; }
  textDraw();
}
