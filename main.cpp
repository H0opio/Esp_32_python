#include <Arduino.h>
#include <SPI.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>

#define TFT_SCK  6
#define TFT_MISO 2
#define TFT_MOSI 7
#define TFT_CS   23
#define TFT_DC   24
#define TFT_RST  -1
#define T_CS     5

#define RGB565(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

// ---------- Палітра ----------
#define BG_COLOR     RGB565(8, 10, 18)
#define CARD_COLOR   RGB565(20, 24, 38)
#define TRACK_COLOR  RGB565(34, 40, 60)
#define TAB_BG       RGB565(12, 14, 24)
#define TEXT_COLOR   RGB565(235, 238, 248)
#define DIM_COLOR    RGB565(120, 128, 150)
#define BORDER_COLOR RGB565(44, 52, 78)
#define ACCENT       RGB565(0, 229, 255)
#define ACCENT2      RGB565(255, 64, 190)
#define SEG_GREEN    RGB565(0, 230, 118)
#define SEG_YELLOW   RGB565(255, 214, 0)
#define SEG_RED      RGB565(255, 61, 61)

#define AUTO_PLAYER  1     // 1 = при старті музики сам відкривати вкладку MUSIC
#define TOUCH_DEBUG  0     // 1 = виводити координати дотику в Serial
#define Z_THRESHOLD  400   // поріг тиску; якщо дотик "глухий" — зменш до 250

SPIClass customSPI(FSPI);
Adafruit_ILI9341 tft(&customSPI, TFT_DC, TFT_CS, TFT_RST);
SPISettings tsSettings(1000000, MSBFIRST, SPI_MODE0);
Preferences prefs;

// Змішує два кольори RGB565: t=0 -> a, t=255 -> b
uint16_t mix565(uint16_t a, uint16_t b, uint8_t t) {
  int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  int r = ar + ((br - ar) * t) / 255;
  int g = ag + ((bg - ag) * t) / 255;
  int bl = ab + ((bb - ab) * t) / 255;
  return (r << 11) | (g << 5) | bl;
}

// ---------- Кнопки і сторінки ----------
struct Button {
  const char* label;
  char glyph;
  uint16_t color;
  uint8_t id;          // цей номер отримує Python
};

const Button appsPage[] = {
  {"BRAVE",   'B', RGB565(251, 84, 43),   0},
  {"VS CODE", 'V', RGB565(0, 122, 204),   1},
  {"DISCORD", 'D', RGB565(88, 101, 242),  2},
  {"STEAM",   'S', RGB565(102, 192, 244), 3},
  {"TERM",    'T', RGB565(80, 250, 123),  4},
  {"TASKS",   'M', RGB565(255, 184, 0),   5},
};

const Button morePage[] = {
  {"DEADLOCK", 'D', RGB565(235, 64, 52), 6},
  {"YT MUSIC", 'Y', RGB565(255, 0, 80),  7},
};

struct DeckPage { const Button* btns; int count; };
const DeckPage decks[2] = {
  {appsPage, 6},
  {morePage, 2},
};

enum Page { PAGE_APPS = 0, PAGE_MORE = 1, PAGE_MON = 2, PAGE_MUSIC = 3 };
const char* tabNames[4] = {"APPS", "MORE", "MON", "MUSIC"};

// ---------- Розмітка екрана ----------
const int HEADER_H = 32;
const int COLS = 3, BTN_W = 98, BTN_H = 76, GAP = 5;
const int START_X = 8, START_Y = 38;
const int TAB_Y = 200, TAB_W = 80, TAB_HIT_Y = 197;   // зона вкладок трохи вища за саму смужку
const int CARD1_Y = 38, CARD2_Y = 119;

// ---------- Стан ----------
int page = PAGE_APPS;
unsigned long lastPress = 0;

int cpu = 0, ram = 0, fps = 0;
String tempStr = "--";
int shownMode = -1;                 // 0 = TEMP, 1 = FPS
int segLit[2] = {-1, -1};

int mediaState = -1, mediaPct = 0;  // -1 нічого, 0 пауза, 1 грає
String mTitle = "", mArtist = "";
String shownTitle = "", shownArtist = "";
int shownState = -2;
int shownPct = -1;

unsigned long lastRx = 0;
bool online = false;
String rxLine;

// ---------- Калібрування дотику ----------
// сирі значення в двох відомих точках: {rawY при x=20, rawY при x=300, rawX при y=20, rawX при y=220}
int cal[4] = {3575, 425, 3500, 500};

void loadCalibration() {
  prefs.begin("touch", false);
  if (prefs.getBytesLength("cal") == sizeof(cal)) {
    int tmp[4];
    prefs.getBytes("cal", tmp, sizeof(tmp));
    if (abs(tmp[1] - tmp[0]) > 800 && abs(tmp[3] - tmp[2]) > 800) {
      memcpy(cal, tmp, sizeof(cal));
    }
  }
  prefs.end();
}

void saveCalibration() {
  prefs.begin("touch", false);
  prefs.putBytes("cal", cal, sizeof(cal));
  prefs.end();
}

// ---------- Дотик: низький рівень ----------
uint16_t tsRead(uint8_t cmd) {
  customSPI.transfer(cmd);
  uint16_t hi = customSPI.transfer(0x00);
  uint16_t lo = customSPI.transfer(0x00);
  return ((hi << 8) | lo) >> 3;
}

int median5(int* a) {
  for (int i = 1; i < 5; i++) {
    int k = a[i], j = i - 1;
    while (j >= 0 && a[j] > k) { a[j + 1] = a[j]; j--; }
    a[j + 1] = k;
  }
  return a[2];
}

// true, якщо екран натиснуто; rx, ry — "сирі" значення (медіана 5 замірів)
bool readTouchRaw(int &rx, int &ry) {
  customSPI.beginTransaction(tsSettings);
  digitalWrite(T_CS, LOW);

  tsRead(0x91);                              // перший замір "прогрівальний" — викидаємо
  int z1 = tsRead(0xB1);
  int z2 = tsRead(0xC1);
  int z = z1 + 4095 - z2;                    // тиск, майже не залежить від місця дотику
  bool pressed = z >= Z_THRESHOLD;

  if (pressed) {
    int xs[5], ys[5];
    for (int i = 0; i < 5; i++) {
      ys[i] = tsRead(0x91);
      xs[i] = tsRead(0xD1);
    }
    rx = median5(xs);
    ry = median5(ys);
  }

  tsRead(0x90);                              // вимикаємо живлення АЦП
  digitalWrite(T_CS, HIGH);
  customSPI.endTransaction();
  return pressed;
}

// "Сирі" значення -> піксели екрана (лінійно по двох калібрувальних точках)
void toScreen(int rx, int ry, int &sx, int &sy) {
  sx = 20 + (long)(ry - cal[0]) * 280 / (cal[1] - cal[0]);
  sy = 20 + (long)(rx - cal[2]) * 200 / (cal[3] - cal[2]);
  sx = constrain(sx, 0, 319);
  sy = constrain(sy, 0, 239);
}

// Антидребезг: повертає true РІВНО ОДИН РАЗ на кожен фізичний дотик
bool touchActive = false, touchFired = false;
unsigned long pressStart = 0, lastRawMs = 0;
int lastX = 0, lastY = 0;

bool pollTouch(int &x, int &y) {
  int rx, ry;
  bool raw = readTouchRaw(rx, ry);
  unsigned long now = millis();
  bool fired = false;

  if (raw) {
    lastRawMs = now;
    toScreen(rx, ry, lastX, lastY);
    if (!touchActive) { touchActive = true; touchFired = false; pressStart = now; }
    if (!touchFired && now - pressStart >= 15) {      // дотик тримається ≥15 мс
      touchFired = true;
      fired = true;
#if TOUCH_DEBUG
      Serial.printf("touch raw %d,%d -> %d,%d\n", rx, ry, lastX, lastY);
#endif
    }
  } else if (touchActive && now - lastRawMs > 40) {   // пауза >40 мс = палець відпущено
    touchActive = false;
    touchFired = false;
  }

  x = lastX;
  y = lastY;
  return fired;
}

// ---------- Калібрування: екран із хрестиком ----------
bool captureRaw(int &rx, int &ry) {
  int tx, ty;
  while (!readTouchRaw(tx, ty)) delay(5);
  delay(150);                                          // даємо пальцю "осісти"
  long sumX = 0, sumY = 0;
  int n = 0;
  for (int i = 0; i < 30; i++) {
    if (readTouchRaw(tx, ty)) { sumX += tx; sumY += ty; n++; }
    delay(8);
  }
  unsigned long seen = millis();                       // чекаємо, поки палець піднімуть
  while (millis() - seen < 250) {
    if (readTouchRaw(tx, ty)) seen = millis();
    delay(5);
  }
  if (n < 10) return false;
  rx = sumX / n;
  ry = sumY / n;
  return true;
}

void drawCross(int x, int y, const char* msg) {
  tft.fillScreen(BG_COLOR);
  tft.setTextSize(2);
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(40, 100);
  tft.print(msg);
  tft.drawFastHLine(x - 14, y, 29, ACCENT);
  tft.drawFastVLine(x, y - 14, 29, ACCENT);
  tft.drawCircle(x, y, 8, ACCENT2);
}

void runCalibration() {
  int r1x, r1y, r2x, r2y;
  do { drawCross(20, 20, "Touch the cross"); } while (!captureRaw(r1x, r1y));
  do { drawCross(300, 220, "Touch the cross"); } while (!captureRaw(r2x, r2y));

  if (abs(r2y - r1y) > 800 && abs(r2x - r1x) > 800) {
    cal[0] = r1y; cal[1] = r2y; cal[2] = r1x; cal[3] = r2x;
    saveCalibration();
  }
  tft.fillScreen(BG_COLOR);
  tft.setTextSize(2);
  tft.setTextColor(SEG_GREEN);
  tft.setCursor(100, 110);
  tft.print("Saved!");
  delay(700);
}

// Заставка: якщо торкнутися екрана під час неї — запускається калібрування
bool bootSplash() {
  tft.fillScreen(BG_COLOR);
  tft.setTextSize(3);
  tft.setTextColor(ACCENT2);
  tft.setCursor(63, 82);
  tft.print("STREAM DECK");
  tft.setTextColor(ACCENT);
  tft.setCursor(61, 80);
  tft.print("STREAM DECK");

  tft.setTextSize(1);
  tft.setTextColor(DIM_COLOR);
  tft.setCursor(73, 130);
  tft.print("touch screen now to calibrate");
  tft.drawRoundRect(60, 160, 200, 8, 4, BORDER_COLOR);

  unsigned long t0 = millis();
  int lastW = 0;
  while (millis() - t0 < 1800) {
    int rx, ry;
    if (readTouchRaw(rx, ry)) return true;
    int w = (millis() - t0) * 196 / 1800;
    if (w > lastW) {
      tft.fillRect(62 + lastW, 162, w - lastW, 4, mix565(ACCENT, ACCENT2, lastW * 255 / 196));
      lastW = w;
    }
  }
  return false;
}

// ---------- Малювання: загальне ----------
void drawStatusDot() {
  tft.fillCircle(300, 16, 9, TAB_BG);
  tft.fillCircle(300, 16, 5, online ? SEG_GREEN : SEG_RED);
}

void drawHeader() {
  for (int x = 0; x < 320; x++) {                      // горизонтальний градієнт
    tft.drawFastVLine(x, 0, HEADER_H, mix565(RGB565(46, 16, 92), RGB565(8, 70, 110), x * 255 / 319));
  }
  tft.drawFastHLine(0, HEADER_H, 320, ACCENT);
  tft.drawFastHLine(0, HEADER_H + 1, 320, mix565(ACCENT, BG_COLOR, 170));

  tft.setTextSize(2);
  tft.setTextColor(RGB565(0, 0, 0));                   // тінь
  tft.setCursor(13, 9);
  tft.print("STREAM DECK");
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(12, 8);
  tft.print("STREAM DECK");
  drawStatusDot();
}

void drawTabIcon(int i, int cx, int cy, uint16_t c) {
  switch (i) {
    case 0:   // сітка
      for (int r = 0; r < 2; r++)
        for (int q = 0; q < 2; q++)
          tft.fillRoundRect(cx - 9 + q * 10, cy - 9 + r * 10, 8, 8, 2, c);
      break;
    case 1:   // три крапки
      for (int k = -1; k <= 1; k++) tft.fillCircle(cx + k * 8, cy, 3, c);
      break;
    case 2:   // стовпчики
      tft.fillRect(cx - 9, cy + 1, 5, 8, c);
      tft.fillRect(cx - 2, cy - 4, 5, 13, c);
      tft.fillRect(cx + 5, cy - 9, 5, 18, c);
      break;
    case 3:   // нота
      tft.fillCircle(cx - 4, cy + 6, 4, c);
      tft.fillRect(cx - 1, cy - 9, 2, 16, c);
      tft.fillRect(cx + 1, cy - 9, 8, 3, c);
      break;
  }
}

void drawTabs() {
  tft.fillRect(0, TAB_Y - 1, 320, 41, TAB_BG);
  tft.drawFastHLine(0, TAB_Y - 1, 320, BORDER_COLOR);
  for (int i = 0; i < 4; i++) {
    int x = i * TAB_W;
    bool active = (i == page);
    uint16_t col = active ? ACCENT : DIM_COLOR;
    if (active) {
      tft.fillRect(x, TAB_Y + 3, TAB_W, 37, mix565(ACCENT, TAB_BG, 225));
      tft.fillRoundRect(x + 20, TAB_Y, 40, 3, 1, ACCENT);
    }
    drawTabIcon(i, x + TAB_W / 2, TAB_Y + 14, col);
    tft.setTextSize(1);
    tft.setTextColor(col);
    int tw = strlen(tabNames[i]) * 6;
    tft.setCursor(x + (TAB_W - tw) / 2, TAB_Y + 28);
    tft.print(tabNames[i]);
  }
}

void clearContent() {
  tft.fillRect(0, HEADER_H + 2, 320, TAB_Y - 1 - (HEADER_H + 2), BG_COLOR);
}

// ---------- Сторінки з кнопками ----------
void drawButton(const Button& b, int slot, bool pressed) {
  int x = START_X + (slot % COLS) * (BTN_W + GAP);
  int y = START_Y + (slot / COLS) * (BTN_H + GAP);
  uint16_t c = b.color;

  uint16_t fill = pressed ? mix565(c, CARD_COLOR, 130) : CARD_COLOR;
  tft.fillRoundRect(x, y, BTN_W, BTN_H, 10, fill);
  tft.drawRoundRect(x, y, BTN_W, BTN_H, 10, pressed ? c : mix565(c, CARD_COLOR, 150));
  if (pressed) tft.drawRoundRect(x + 1, y + 1, BTN_W - 2, BTN_H - 2, 9, c);
  tft.fillRoundRect(x + 28, y, BTN_W - 56, 3, 1, c);               // неонова смужка зверху

  // Скляна "орба" з літерою
  int cx = x + BTN_W / 2, cy = y + 30;
  tft.fillCircle(cx, cy, 22, mix565(c, fill, 200));                // слабке сяйво
  tft.fillCircle(cx, cy, 18, c);
  tft.fillCircle(cx - 8, cy - 9, 4, mix565(c, 0xFFFF, 120));       // відблиск
  tft.setTextSize(3);
  tft.setTextColor(BG_COLOR);
  tft.setCursor(cx - 9, cy - 11);
  tft.print(b.glyph);

  int len = strlen(b.label);
  int ts = (len * 12 <= BTN_W - 8) ? 2 : 1;
  int tw = len * 6 * ts;
  tft.setTextSize(ts);
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(x + (BTN_W - tw) / 2, y + (ts == 2 ? 55 : 59));
  tft.print(b.label);
}

void drawDeck(int p) {
  clearContent();
  for (int i = 0; i < decks[p].count; i++) drawButton(decks[p].btns[i], i, false);
}

int hitTest(const DeckPage& d, int px, int py) {
  for (int i = 0; i < d.count; i++) {
    int x = START_X + (i % COLS) * (BTN_W + GAP);
    int y = START_Y + (i / COLS) * (BTN_H + GAP);
    if (px >= x && px < x + BTN_W && py >= y && py < y + BTN_H) return i;
  }
  return -1;
}

// ---------- Сторінка монітора ----------
uint16_t segColor(int i, int n) {
  int t = i * 255 / (n - 1);
  return (t < 128) ? mix565(SEG_GREEN, SEG_YELLOW, t * 2)
                   : mix565(SEG_YELLOW, SEG_RED, (t - 128) * 2);
}

// Сегментна смужка: перемальовує лише ті сегменти, що змінилися
void drawSegBar(int idx, int x, int y, int percent) {
  const int N = 23;
  int lit = (constrain(percent, 0, 100) * N + 50) / 100;
  int from, to;
  if (segLit[idx] < 0) { from = 0; to = N; }
  else { from = min(segLit[idx], lit); to = max(segLit[idx], lit); }
  for (int i = from; i < to; i++) {
    tft.fillRect(x + i * 12, y, 11, 12, i < lit ? segColor(i, N) : TRACK_COLOR);
  }
  segLit[idx] = lit;
}

void drawCard(int y, uint16_t accent) {
  tft.fillRoundRect(8, y, 304, 76, 10, CARD_COLOR);
  tft.drawRoundRect(8, y, 304, 76, 10, BORDER_COLOR);
  tft.fillRoundRect(8, y + 12, 4, 52, 2, accent);
}

void drawMonitorValues() {
  int mode = (fps > 0) ? 1 : 0;
  char buf[16];

  if (mode != shownMode) {                                   // підпис TEMP <-> FPS
    tft.setTextSize(2);
    tft.setTextColor(mode ? ACCENT : DIM_COLOR, CARD_COLOR);
    tft.setCursor(212, CARD1_Y + 8);
    tft.print(mode ? "FPS " : "TEMP");
    shownMode = mode;
  }

  tft.setTextSize(3);

  // CPU
  tft.setTextColor(TEXT_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD1_Y + 28);
  snprintf(buf, sizeof(buf), "%3d%%", cpu);
  tft.print(buf);

  // TEMP або FPS
  tft.setCursor(212, CARD1_Y + 28);
  if (mode) {
    tft.setTextColor(ACCENT, CARD_COLOR);
    snprintf(buf, sizeof(buf), "%-5d", fps);
  } else {
    tft.setTextColor(ILI9341_ORANGE, CARD_COLOR);
    snprintf(buf, sizeof(buf), "%-5s", (tempStr + "C").c_str());
  }
  tft.print(buf);
  drawSegBar(0, 22, CARD1_Y + 58, cpu);

  // RAM
  tft.setTextColor(TEXT_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD2_Y + 28);
  snprintf(buf, sizeof(buf), "%3d%%", ram);
  tft.print(buf);
  drawSegBar(1, 22, CARD2_Y + 58, ram);
}

void drawMonitorStatic() {
  clearContent();
  drawCard(CARD1_Y, ACCENT);
  drawCard(CARD2_Y, ACCENT2);
  tft.setTextSize(2);
  tft.setTextColor(DIM_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD1_Y + 8);
  tft.print("CPU LOAD");
  tft.setCursor(22, CARD2_Y + 8);
  tft.print("RAM MEMORY");
  segLit[0] = segLit[1] = -1;
  shownMode = -1;
  drawMonitorValues();
}

// ---------- Сторінка плеєра ----------
void drawDisc(bool playing) {
  int cx = 44, cy = 70;
  tft.fillCircle(cx, cy, 26, RGB565(10, 12, 20));
  tft.drawCircle(cx, cy, 26, BORDER_COLOR);
  tft.drawCircle(cx, cy, 20, TRACK_COLOR);
  tft.drawCircle(cx, cy, 15, TRACK_COLOR);
  tft.fillCircle(cx, cy, 9, playing ? ACCENT : DIM_COLOR);
  tft.fillCircle(cx, cy, 2, RGB565(10, 12, 20));
}

void drawProgress(int pct) {
  const int X = 14, Y = 110, W = 292, H = 8, IN = W - 4;
  pct = constrain(pct, 0, 100);
  if (shownPct < 0) {
    tft.fillRoundRect(X, Y, W, H, 4, TRACK_COLOR);
    shownPct = 0;
  }
  int newW = IN * pct / 100, oldW = IN * shownPct / 100;
  if (newW > oldW) {
    for (int c = oldW; c < newW; c++)
      tft.drawFastVLine(X + 2 + c, Y + 1, H - 2, mix565(ACCENT, ACCENT2, c * 255 / IN));
  } else if (newW < oldW) {
    tft.fillRect(X + 2 + newW, Y + 1, oldW - newW, H - 2, TRACK_COLOR);
  }
  shownPct = pct;
}

void drawPlayIcon(bool playing) {
  int cx = 160, cy = 158;
  tft.fillCircle(cx, cy, 34, mix565(ACCENT, BG_COLOR, 200));   // сяйво
  tft.fillCircle(cx, cy, 30, ACCENT);
  if (playing) {
    tft.fillRect(cx - 10, cy - 12, 7, 24, BG_COLOR);
    tft.fillRect(cx + 3,  cy - 12, 7, 24, BG_COLOR);
  } else {
    tft.fillTriangle(cx - 8, cy - 14, cx - 8, cy + 14, cx + 14, cy, BG_COLOR);
  }
}

void drawSideButtons() {
  tft.fillRoundRect(18, 130, 84, 56, 10, CARD_COLOR);
  tft.drawRoundRect(18, 130, 84, 56, 10, BORDER_COLOR);
  tft.fillRoundRect(218, 130, 84, 56, 10, CARD_COLOR);
  tft.drawRoundRect(218, 130, 84, 56, 10, BORDER_COLOR);

  int cx = 60, cy = 158;                                       // PREV
  tft.fillRect(cx - 14, cy - 12, 4, 24, TEXT_COLOR);
  tft.fillTriangle(cx + 12, cy - 12, cx + 12, cy + 12, cx - 8, cy, TEXT_COLOR);

  cx = 260;                                                    // NEXT
  tft.fillTriangle(cx - 12, cy - 12, cx - 12, cy + 12, cx + 8, cy, TEXT_COLOR);
  tft.fillRect(cx + 10, cy - 12, 4, 24, TEXT_COLOR);
}

void drawMusicDynamic() {
  bool infoChanged = (mTitle != shownTitle) || (mArtist != shownArtist) ||
                     ((mediaState < 0) != (shownState < 0));
  if (infoChanged) {
    tft.fillRect(78, 42, 228, 56, CARD_COLOR);
    tft.setTextSize(2);
    tft.setTextColor(mediaState < 0 ? DIM_COLOR : TEXT_COLOR);
    tft.setCursor(80, 46);
    tft.print(mediaState < 0 ? String("Nothing playing") : mTitle.substring(0, 19));
    tft.setTextColor(DIM_COLOR);
    tft.setCursor(80, 68);
    tft.print(mArtist.substring(0, 19));
    shownTitle = mTitle;
    shownArtist = mArtist;
  }

  if (shownState == -2 || (mediaState == 1) != (shownState == 1)) {
    drawDisc(mediaState == 1);
    drawPlayIcon(mediaState == 1);
    tft.fillRect(80, 88, 100, 10, CARD_COLOR);
    tft.setTextSize(1);
    tft.setTextColor(mediaState == 1 ? ACCENT : DIM_COLOR);
    tft.setCursor(80, 88);
    tft.print(mediaState < 0 ? "" : (mediaState == 1 ? "PLAYING" : "PAUSED"));
  }
  shownState = mediaState;

  drawProgress(mediaState < 0 ? 0 : mediaPct);
}

void drawMusicStatic() {
  clearContent();
  tft.fillRoundRect(8, 38, 304, 64, 10, CARD_COLOR);
  tft.drawRoundRect(8, 38, 304, 64, 10, BORDER_COLOR);
  drawSideButtons();
  shownTitle = "\x01";                                         // примусово перемалювати все
  shownArtist = "\x01";
  shownState = -2;
  shownPct = -1;
  drawMusicDynamic();
}

// ---------- Перемикання сторінок ----------
void setPage(int p) {
  page = p;
  drawTabs();
  if (p <= PAGE_MORE) drawDeck(p);
  else if (p == PAGE_MON) drawMonitorStatic();
  else drawMusicStatic();
}

// ---------- Дані з ПК ----------
String getField(const String& s, int idx) {
  int start = 0;
  for (int i = 0; i < idx; i++) {
    start = s.indexOf('|', start);
    if (start < 0) return "";
    start++;
  }
  int end = s.indexOf('|', start);
  if (end < 0) end = s.length();
  return s.substring(start, end);
}

void parseLine(const String& line) {
  if (line.length() < 2) return;
  lastRx = millis();

  if (line.charAt(0) == 'S') {
    cpu = getField(line, 1).toInt();
    tempStr = getField(line, 2);
    ram = getField(line, 3).toInt();
    fps = getField(line, 4).toInt();
    if (page == PAGE_MON) drawMonitorValues();
  }
  else if (line.charAt(0) == 'M') {
    int prev = mediaState;
    mediaState = getField(line, 1).toInt();
    mTitle = getField(line, 2);
    mArtist = getField(line, 3);
    mediaPct = getField(line, 4).toInt();

#if AUTO_PLAYER
    if (prev < 0 && mediaState == 1 && page != PAGE_MUSIC) {
      setPage(PAGE_MUSIC);
      return;
    }
#endif
    if (page == PAGE_MUSIC) drawMusicDynamic();
  }
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      parseLine(rxLine);
      rxLine = "";
    } else if (c != '\r' && rxLine.length() < 200) {
      rxLine += c;
    }
  }
}

// ---------- Обробка дотику ----------
void handleTouch(int x, int y) {
  if (y >= TAB_HIT_Y) {                                        // нижні вкладки
    int t = constrain(x / TAB_W, 0, 3);
    if (t != page) setPage(t);
    return;
  }

  if (page <= PAGE_MORE) {
    const DeckPage& d = decks[page];
    int slot = hitTest(d, x, y);
    if (slot >= 0) {
      Serial.printf("BTN:%d\n", d.btns[slot].id);
      drawButton(d.btns[slot], slot, true);
      delay(120);
      drawButton(d.btns[slot], slot, false);
    }
  }
  else if (page == PAGE_MUSIC && y >= 122) {
    if (x < 108) {
      Serial.println("MEDIA:PREV");
      tft.drawRoundRect(18, 130, 84, 56, 10, ACCENT);
      delay(100);
      tft.drawRoundRect(18, 130, 84, 56, 10, BORDER_COLOR);
    } else if (x < 212) {
      Serial.println("MEDIA:PLAY");
      tft.drawCircle(160, 158, 33, TEXT_COLOR);
      delay(100);
      drawPlayIcon(mediaState == 1);
    } else {
      Serial.println("MEDIA:NEXT");
      tft.drawRoundRect(218, 130, 84, 56, 10, ACCENT);
      delay(100);
      tft.drawRoundRect(218, 130, 84, 56, 10, BORDER_COLOR);
    }
  }
}

void setup() {
  Serial.begin(115200);
  customSPI.begin(TFT_SCK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin();
  tft.setRotation(1);

  pinMode(T_CS, OUTPUT);
  digitalWrite(T_CS, HIGH);

  loadCalibration();
  if (bootSplash()) runCalibration();

  tft.fillScreen(BG_COLOR);
  drawHeader();
  setPage(PAGE_APPS);
}

void loop() {
  handleSerial();

  bool nowOnline = (lastRx != 0) && (millis() - lastRx < 4000);
  if (nowOnline != online) {
    online = nowOnline;
    drawStatusDot();
  }

  int x, y;
  if (pollTouch(x, y) && millis() - lastPress > 150) {
    lastPress = millis();
    handleTouch(x, y);
  }
}