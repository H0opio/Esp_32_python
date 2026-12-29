#include <Arduino.h>
#include <esp_system.h>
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
#define DRAWER_BG    RGB565(14, 17, 30)
#define DOT_BG       RGB565(12, 14, 24)
#define TEXT_COLOR   RGB565(235, 238, 248)
#define DIM_COLOR    RGB565(120, 128, 150)
#define BORDER_COLOR RGB565(44, 52, 78)
#define SEG_GREEN    RGB565(0, 230, 118)
#define SEG_YELLOW   RGB565(255, 214, 0)
#define SEG_RED      RGB565(255, 61, 61)

// Акцентні кольори теми — змінні, їх задає ПК
uint16_t ACCENT  = RGB565(0, 229, 255);
uint16_t ACCENT2 = RGB565(255, 64, 190);

#define AUTO_PLAYER  1     // 1 = при старті музики сам відкривати сторінку MUSIC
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

// ---------- Кнопки (приходять з ПК) ----------
const int MAX_SLOTS = 12;   // 2 сторінки по 6 кнопок
const int PER_PAGE  = 6;

struct Slot {
  bool used;
  int id;              // цей номер отримає Python при натисканні
  char glyph;          // літера в іконці
  uint8_t shape;       // 0 = коло, 1 = квадрат
  uint16_t color;
  char label[13];
};
Slot slots[MAX_SLOTS];
bool layoutReady = false;   // true, коли ПК вже надіслав розкладку

// Сторінки = пункти висувного меню
enum Page { PAGE_APPS = 0, PAGE_MORE = 1, PAGE_MON = 2, PAGE_MUSIC = 3, PAGE_CHAT = 4, PAGE_CLOCK = 5 };
const int NUM_PAGES = 6;
const char* pageNames[NUM_PAGES] = {"APPS", "MORE", "MONITOR", "MUSIC", "CHAT", "CLOCK"};

// ---------- Розмітка екрана ----------
const int SCREEN_H = 240;
const int HEADER_H = 32;
const int CONTENT_Y = 36;                       // верх області сторінок
const int COLS = 3, BTN_W = 98, BTN_H = 94, GAP = 5, ROW_GAP = 6;
const int START_X = 8, START_Y = 40;
const int CARD1_Y = 40, CARD2_Y = 140, CARD_H = 94;
const int CHAT_BAR_Y = 36, CHAT_BAR_H = 14, CHAT_Y = 52, CHAT_H = 188;
const int DRAWER_W = 160, DRAWER_ITEM_Y = 38, DRAWER_ITEM_H = 33;
const int MENU_HIT_W = 90;                      // зона кнопки меню (ліва частина шапки)

// ---------- Стан ----------
int page = PAGE_APPS;
bool drawerOpen = false;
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

// Годинник: ПК надсилає час, далі ESP32 рахує сама (йде і без ПК)
bool timeSynced = false;
long baseSecs = 0;
unsigned long baseMs = 0;
String dateStr = "", shownDate = "";
char shownTime[6] = {0};
int shownBarW = -1;
int shownHeaderMin = -1;

// Заставка: через idleSec секунд без дотиків показуємо годинник
int idleSec = 120;
unsigned long lastActivity = 0;
bool idleActive = false;
int pageBeforeIdle = PAGE_APPS;

// Чат стріму
struct ChatMsg {
  char user[17];
  uint16_t color;
  char text[151];
};
const int CHAT_MAX = 14;
ChatMsg chatBuf[CHAT_MAX];
int chatCount = 0;
int chatMode = 0;                   // 0 вимкнено, 1 підключення, 2 онлайн
String chatChannel = "";
int chatUnread = 0;

// Невеликий буфер на ОДИН рядок чату (320x10) — замість великого буфера на весь екран
GFXcanvas16 lineCanvas(320, 10);

// ---------- Калібрування дотику ----------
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

bool readTouchRaw(int &rx, int &ry) {
  customSPI.beginTransaction(tsSettings);
  digitalWrite(T_CS, LOW);

  tsRead(0x91);
  int z1 = tsRead(0xB1);
  int z2 = tsRead(0xC1);
  int z = z1 + 4095 - z2;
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

  tsRead(0x90);
  digitalWrite(T_CS, HIGH);
  customSPI.endTransaction();
  return pressed;
}

void toScreen(int rx, int ry, int &sx, int &sy) {
  sx = 20 + (long)(ry - cal[0]) * 280 / (cal[1] - cal[0]);
  sy = 20 + (long)(rx - cal[2]) * 200 / (cal[3] - cal[2]);
  sx = constrain(sx, 0, 319);
  sy = constrain(sy, 0, 239);
}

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
    if (!touchFired && now - pressStart >= 15) {
      touchFired = true;
      fired = true;
#if TOUCH_DEBUG
      Serial.printf("touch raw %d,%d -> %d,%d\n", rx, ry, lastX, lastY);
#endif
    }
  } else if (touchActive && now - lastRawMs > 40) {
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
  delay(150);
  long sumX = 0, sumY = 0;
  int n = 0;
  for (int i = 0; i < 30; i++) {
    if (readTouchRaw(tx, ty)) { sumX += tx; sumY += ty; n++; }
    delay(8);
  }
  unsigned long seen = millis();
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

// ---------- Годинник: розрахунок ----------
void getClock(int &h, int &m, int &s) {
  long t = (baseSecs + (long)((millis() - baseMs) / 1000)) % 86400;
  h = t / 3600;
  m = (t % 3600) / 60;
  s = t % 60;
}

// ---------- Шапка ----------
void drawStatusDot() {
  tft.fillCircle(300, 16, 9, DOT_BG);
  tft.fillCircle(300, 16, 5, online ? SEG_GREEN : SEG_RED);
}

uint16_t headerColorAt(int x) {
  return mix565(mix565(ACCENT2, 0x0000, 175), mix565(ACCENT, 0x0000, 175), x * 255 / 319);
}

void drawHamburger() {
  for (int x = 4; x < 38; x++) tft.drawFastVLine(x, 3, 27, headerColorAt(x));
  uint16_t c = drawerOpen ? ACCENT : TEXT_COLOR;
  tft.fillRoundRect(9, 9, 20, 3, 1, c);
  tft.fillRoundRect(9, 15, 20, 3, 1, c);
  tft.fillRoundRect(9, 21, 20, 3, 1, c);
  if (chatUnread > 0 && !drawerOpen) tft.fillCircle(31, 8, 4, ACCENT2);      // є непрочитані в чаті
}

void drawHeaderTime() {
  for (int x = 222; x < 291; x++) tft.drawFastVLine(x, 4, 24, headerColorAt(x));
  if (!timeSynced) return;
  int h, m, s;
  getClock(h, m, s);
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
  tft.setTextSize(2);
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(224, 9);
  tft.print(buf);
}

void drawHeader() {
  for (int x = 0; x < 320; x++) tft.drawFastVLine(x, 0, HEADER_H, headerColorAt(x));
  tft.drawFastHLine(0, HEADER_H, 320, ACCENT);
  tft.drawFastHLine(0, HEADER_H + 1, 320, mix565(ACCENT, BG_COLOR, 170));
  drawHamburger();

  tft.setTextSize(2);                                  // назва поточної сторінки
  tft.setTextColor(RGB565(0, 0, 0));
  tft.setCursor(49, 9);
  tft.print(pageNames[page]);
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(48, 8);
  tft.print(pageNames[page]);

  drawHeaderTime();
  drawStatusDot();
}

void clearContent() {
  tft.fillRect(0, HEADER_H + 2, 320, SCREEN_H - (HEADER_H + 2), BG_COLOR);
}

// ---------- Іконки пунктів меню ----------
void drawMenuIcon(int i, int cx, int cy, uint16_t c) {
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
    case 4:   // чат-бульбашка
      tft.fillRoundRect(cx - 10, cy - 8, 20, 14, 4, c);
      tft.fillTriangle(cx - 6, cy + 5, cx - 1, cy + 5, cx - 7, cy + 10, c);
      break;
    case 5:   // годинник
      tft.drawCircle(cx, cy, 9, c);
      tft.drawCircle(cx, cy, 8, c);
      tft.drawFastVLine(cx, cy - 6, 7, c);
      tft.drawFastHLine(cx, cy, 5, c);
      break;
  }
}

// ---------- Висувне меню ----------
void drawDrawerItem(int i, bool highlight) {
  int y = DRAWER_ITEM_Y + i * DRAWER_ITEM_H;
  bool active = (i == page);
  uint16_t fill = highlight ? mix565(ACCENT, DRAWER_BG, 170)
                            : (active ? mix565(ACCENT, DRAWER_BG, 215) : DRAWER_BG);
  tft.fillRect(0, y, DRAWER_W - 1, DRAWER_ITEM_H - 2, fill);
  if (active) tft.fillRect(0, y, 4, DRAWER_ITEM_H - 2, ACCENT);
  uint16_t col = active ? ACCENT : TEXT_COLOR;
  drawMenuIcon(i, 26, y + 15, col);
  tft.setTextSize(2);
  tft.setTextColor(col);
  tft.setCursor(48, y + 8);
  tft.print(pageNames[i]);
  if (i == PAGE_CHAT && chatUnread > 0) tft.fillCircle(DRAWER_W - 16, y + 15, 4, ACCENT2);
}

void openDrawer() {
  drawerOpen = true;
  drawHamburger();
  int prev = 0;
  for (int w = 40; w <= DRAWER_W; w += 40) {                  // панель "висувається"
    int from = max(prev - 1, 0);
    tft.fillRect(from, HEADER_H + 2, w - from, SCREEN_H - (HEADER_H + 2), DRAWER_BG);
    tft.drawFastVLine(w - 1, HEADER_H + 2, SCREEN_H - (HEADER_H + 2), ACCENT);
    prev = w;
    delay(12);
  }
  for (int i = 0; i < NUM_PAGES; i++) {                       // пункти з'являються по черзі
    drawDrawerItem(i, false);
    delay(14);
  }
}

void renderPage(int p);       // оголошення: нижче

void closeDrawer() {
  drawerOpen = false;
  drawHamburger();
  renderPage(page);           // повертаємо вміст сторінки під меню
}

// ---------- Сторінки з кнопками ----------
void slotPos(int posOnPage, int &x, int &y) {
  x = START_X + (posOnPage % COLS) * (BTN_W + GAP);
  y = START_Y + (posOnPage / COLS) * (BTN_H + ROW_GAP);
}

int firstFree() {
  for (int i = 0; i < MAX_SLOTS; i++) if (!slots[i].used) return i;
  return -1;
}

void drawSlot(int g, bool pressed) {
  const Slot& s = slots[g];
  int x, y;
  slotPos(g % PER_PAGE, x, y);
  uint16_t c = s.color;

  uint16_t fill = pressed ? mix565(c, CARD_COLOR, 130) : CARD_COLOR;
  tft.fillRoundRect(x, y, BTN_W, BTN_H, 10, fill);
  tft.drawRoundRect(x, y, BTN_W, BTN_H, 10, pressed ? c : mix565(c, CARD_COLOR, 150));
  if (pressed) tft.drawRoundRect(x + 1, y + 1, BTN_W - 2, BTN_H - 2, 9, c);
  tft.fillRoundRect(x + 28, y, BTN_W - 56, 3, 1, c);

  int cx = x + BTN_W / 2, cy = y + 38;
  if (s.shape == 0) {
    tft.fillCircle(cx, cy, 25, mix565(c, fill, 200));
    tft.fillCircle(cx, cy, 21, c);
    tft.fillCircle(cx - 9, cy - 10, 4, mix565(c, 0xFFFF, 120));
  } else {
    tft.fillRoundRect(cx - 25, cy - 25, 50, 50, 11, mix565(c, fill, 200));
    tft.fillRoundRect(cx - 21, cy - 21, 42, 42, 9, c);
    tft.fillRoundRect(cx - 16, cy - 16, 11, 4, 2, mix565(c, 0xFFFF, 120));
  }
  tft.setTextSize(3);
  tft.setTextColor(BG_COLOR);
  tft.setCursor(cx - 9, cy - 11);
  tft.print(s.glyph);

  int len = strlen(s.label);
  int ts = (len * 12 <= BTN_W - 8) ? 2 : 1;
  int tw = len * 6 * ts;
  tft.setTextSize(ts);
  tft.setTextColor(TEXT_COLOR);
  tft.setCursor(x + (BTN_W - tw) / 2, y + (ts == 2 ? 70 : 74));
  tft.print(s.label);
}

void drawAddTile(int g) {
  int x, y;
  slotPos(g % PER_PAGE, x, y);
  tft.fillRoundRect(x, y, BTN_W, BTN_H, 10, BG_COLOR);
  tft.drawRoundRect(x, y, BTN_W, BTN_H, 10, BORDER_COLOR);
  int cx = x + BTN_W / 2, cy = y + 38;
  tft.drawCircle(cx, cy, 21, DIM_COLOR);
  tft.fillRect(cx - 10, cy - 2, 21, 4, ACCENT);
  tft.fillRect(cx - 2, cy - 10, 4, 21, ACCENT);
  tft.setTextSize(2);
  tft.setTextColor(DIM_COLOR);
  tft.setCursor(x + (BTN_W - 36) / 2, y + 70);
  tft.print("ADD");
}

void drawDeck(int p) {
  clearContent();
  if (!layoutReady) {
    tft.setTextSize(2);
    tft.setTextColor(DIM_COLOR);
    tft.setCursor(58, 104);
    tft.print("Waiting for PC...");
    tft.setTextSize(1);
    tft.setCursor(76, 130);
    tft.print("run deck.py on your computer");
    return;
  }
  int ff = firstFree();
  for (int i = 0; i < PER_PAGE; i++) {
    int g = p * PER_PAGE + i;
    if (slots[g].used) drawSlot(g, false);
    else if (g == ff) drawAddTile(g);
  }
}

int hitTest(int p, int px, int py) {
  if (!layoutReady) return -1;
  int ff = firstFree();
  for (int i = 0; i < PER_PAGE; i++) {
    int g = p * PER_PAGE + i;
    if (!(slots[g].used || g == ff)) continue;
    int x, y;
    slotPos(i, x, y);
    if (px >= x && px < x + BTN_W && py >= y && py < y + BTN_H) return g;
  }
  return -1;
}

// ---------- Сторінка монітора ----------
uint16_t segColor(int i, int n) {
  int t = i * 255 / (n - 1);
  return (t < 128) ? mix565(SEG_GREEN, SEG_YELLOW, t * 2)
                   : mix565(SEG_YELLOW, SEG_RED, (t - 128) * 2);
}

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
  tft.fillRoundRect(8, y, 304, CARD_H, 10, CARD_COLOR);
  tft.drawRoundRect(8, y, 304, CARD_H, 10, BORDER_COLOR);
  tft.fillRoundRect(8, y + 14, 4, CARD_H - 28, 2, accent);
}

void drawMonitorValues() {
  int mode = (fps > 0) ? 1 : 0;
  char buf[16];

  if (mode != shownMode) {
    tft.setTextSize(2);
    tft.setTextColor(mode ? ACCENT : DIM_COLOR, CARD_COLOR);
    tft.setCursor(204, CARD1_Y + 10);
    tft.print(mode ? "FPS " : "TEMP");
    shownMode = mode;
  }

  tft.setTextSize(4);

  tft.setTextColor(TEXT_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD1_Y + 32);
  snprintf(buf, sizeof(buf), "%3d%%", cpu);
  tft.print(buf);

  tft.setCursor(204, CARD1_Y + 32);
  if (mode) {
    tft.setTextColor(ACCENT, CARD_COLOR);
    snprintf(buf, sizeof(buf), "%-4d", fps);
  } else {
    tft.setTextColor(ILI9341_ORANGE, CARD_COLOR);
    snprintf(buf, sizeof(buf), "%-4s", (tempStr + "C").c_str());
  }
  tft.print(buf);
  drawSegBar(0, 22, CARD1_Y + 72, cpu);

  tft.setTextColor(TEXT_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD2_Y + 32);
  snprintf(buf, sizeof(buf), "%3d%%", ram);
  tft.print(buf);
  drawSegBar(1, 22, CARD2_Y + 72, ram);
}

void drawMonitorStatic() {
  clearContent();
  drawCard(CARD1_Y, ACCENT);
  drawCard(CARD2_Y, ACCENT2);
  tft.setTextSize(2);
  tft.setTextColor(DIM_COLOR, CARD_COLOR);
  tft.setCursor(22, CARD1_Y + 10);
  tft.print("CPU LOAD");
  tft.setCursor(22, CARD2_Y + 10);
  tft.print("RAM MEMORY");
  segLit[0] = segLit[1] = -1;
  shownMode = -1;
  drawMonitorValues();
}

// ---------- Сторінка плеєра ----------
const int MUSIC_CY = 188;                       // вертикальний центр кнопок керування

void drawDisc(bool playing) {
  int cx = 44, cy = 75;
  tft.fillCircle(cx, cy, 26, RGB565(10, 12, 20));
  tft.drawCircle(cx, cy, 26, BORDER_COLOR);
  tft.drawCircle(cx, cy, 20, TRACK_COLOR);
  tft.drawCircle(cx, cy, 15, TRACK_COLOR);
  tft.fillCircle(cx, cy, 9, playing ? ACCENT : DIM_COLOR);
  tft.fillCircle(cx, cy, 2, RGB565(10, 12, 20));
}

void drawProgress(int pct) {
  const int X = 14, Y = 122, W = 292, H = 8, IN = W - 4;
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
  int cx = 160, cy = MUSIC_CY;
  tft.fillCircle(cx, cy, 36, mix565(ACCENT, BG_COLOR, 200));
  tft.fillCircle(cx, cy, 32, ACCENT);
  if (playing) {
    tft.fillRect(cx - 11, cy - 13, 8, 26, BG_COLOR);
    tft.fillRect(cx + 3,  cy - 13, 8, 26, BG_COLOR);
  } else {
    tft.fillTriangle(cx - 9, cy - 15, cx - 9, cy + 15, cx + 15, cy, BG_COLOR);
  }
}

void drawSideButtons() {
  int y = MUSIC_CY - 28;
  tft.fillRoundRect(18, y, 84, 56, 10, CARD_COLOR);
  tft.drawRoundRect(18, y, 84, 56, 10, BORDER_COLOR);
  tft.fillRoundRect(218, y, 84, 56, 10, CARD_COLOR);
  tft.drawRoundRect(218, y, 84, 56, 10, BORDER_COLOR);

  int cx = 60, cy = MUSIC_CY;
  tft.fillRect(cx - 14, cy - 12, 4, 24, TEXT_COLOR);
  tft.fillTriangle(cx + 12, cy - 12, cx + 12, cy + 12, cx - 8, cy, TEXT_COLOR);

  cx = 260;
  tft.fillTriangle(cx - 12, cy - 12, cx - 12, cy + 12, cx + 8, cy, TEXT_COLOR);
  tft.fillRect(cx + 10, cy - 12, 4, 24, TEXT_COLOR);
}

void drawMusicDynamic() {
  bool infoChanged = (mTitle != shownTitle) || (mArtist != shownArtist) ||
                     ((mediaState < 0) != (shownState < 0));
  if (infoChanged) {
    tft.fillRect(78, 44, 228, 48, CARD_COLOR);
    tft.setTextSize(2);
    tft.setTextColor(mediaState < 0 ? DIM_COLOR : TEXT_COLOR);
    tft.setCursor(80, 50);
    tft.print(mediaState < 0 ? String("Nothing playing") : mTitle.substring(0, 19));
    tft.setTextColor(DIM_COLOR);
    tft.setCursor(80, 74);
    tft.print(mArtist.substring(0, 19));
    shownTitle = mTitle;
    shownArtist = mArtist;
  }

  if (shownState == -2 || (mediaState == 1) != (shownState == 1)) {
    drawDisc(mediaState == 1);
    drawPlayIcon(mediaState == 1);
    tft.fillRect(80, 94, 100, 10, CARD_COLOR);
    tft.setTextSize(1);
    tft.setTextColor(mediaState == 1 ? ACCENT : DIM_COLOR);
    tft.setCursor(80, 96);
    tft.print(mediaState < 0 ? "" : (mediaState == 1 ? "PLAYING" : "PAUSED"));
  }
  shownState = mediaState;

  drawProgress(mediaState < 0 ? 0 : mediaPct);
}

void drawMusicStatic() {
  clearContent();
  tft.fillRoundRect(8, 40, 304, 70, 10, CARD_COLOR);
  tft.drawRoundRect(8, 40, 304, 70, 10, BORDER_COLOR);
  drawSideButtons();
  shownTitle = "\x01";
  shownArtist = "\x01";
  shownState = -2;
  shownPct = -1;
  drawMusicDynamic();
}

// ---------- Сторінка чату ----------
void pushChat(const ChatMsg& m) {
  if (chatCount == CHAT_MAX) {
    memmove(&chatBuf[0], &chatBuf[1], sizeof(ChatMsg) * (CHAT_MAX - 1));
    chatCount--;
  }
  chatBuf[chatCount++] = m;
}

const int CHAT_COLS = 51;                        // символів у рядку (шрифт 6 px)
const int CHAT_LINE_H = 10, CHAT_GAP = 3;
const int MAX_VLINES = 22;

// Розбиває "user: text" на рядки (максимум 3) без розриву слів; повертає кількість рядків
int wrapChat(const ChatMsg& m, String* lines) {
  String full = String(m.user) + ": " + m.text;
  int len = full.length();
  int n = 0, pos = 0;
  while (pos < len && n < 3) {
    int end = min(pos + CHAT_COLS, len);
    if (end < len) {
      int sp = end;
      while (sp > pos + 15 && full.charAt(sp) != ' ') sp--;
      if (full.charAt(sp) == ' ') end = sp;
    }
    lines[n++] = full.substring(pos, end);
    pos = end;
    while (pos < len && full.charAt(pos) == ' ') pos++;
  }
  if (pos < len && n > 0) {                       // не влізло — ставимо "..."
    String& l = lines[n - 1];
    if ((int)l.length() > CHAT_COLS - 3) l = l.substring(0, CHAT_COLS - 3);
    l += "...";
  }
  return n;
}

void drawChatBar() {
  tft.fillRect(0, CHAT_BAR_Y, 320, CHAT_BAR_H, CARD_COLOR);
  uint16_t dot = (chatMode == 2) ? SEG_GREEN : (chatMode == 1 ? SEG_YELLOW : SEG_RED);
  tft.fillCircle(10, CHAT_BAR_Y + 7, 3, dot);
  tft.setTextSize(1);
  tft.setTextColor(DIM_COLOR);
  tft.setCursor(20, CHAT_BAR_Y + 3);
  if (chatMode == 0) {
    tft.print("chat is off");
  } else {
    tft.print("twitch #");
    tft.print(chatChannel);
    tft.print(chatMode == 2 ? "   live" : "   connecting...");
  }
}

// Малює один рядок чату в маленький буфер і одразу виводить його на екран
void drawChatLine(const char* text, uint16_t nickColor, int nickLen, int top) {
  uint16_t* buf = lineCanvas.getBuffer();
  if (!buf) return;
  lineCanvas.fillScreen(BG_COLOR);
  lineCanvas.setTextSize(1);
  lineCanvas.setTextWrap(false);
  lineCanvas.setCursor(4, 1);
  int len = strlen(text);
  int cn = min(nickLen, len);
  if (cn > 0) {
    char tmp[24];
    if (cn > 23) cn = 23;
    memcpy(tmp, text, cn);
    tmp[cn] = 0;
    lineCanvas.setTextColor(nickColor);
    lineCanvas.print(tmp);
  }
  lineCanvas.setTextColor(TEXT_COLOR);
  lineCanvas.print(text + cn);
  tft.drawRGBBitmap(0, top, buf, 320, CHAT_LINE_H);
}

char vText[MAX_VLINES][CHAT_COLS + 4];
uint16_t vColor[MAX_VLINES];
uint8_t vNick[MAX_VLINES];
bool vGapAbove[MAX_VLINES];

void drawChatLines() {
  if (chatCount == 0) {
    tft.fillRect(0, CHAT_Y, 320, CHAT_H, BG_COLOR);
    tft.setTextSize(1);
    tft.setTextColor(DIM_COLOR);
    tft.setCursor(20, 100);
    tft.print(chatMode == 0 ? "Chat is off." : "Waiting for messages...");
    if (chatMode == 0) {
      tft.setCursor(20, 116);
      tft.print("Open the Button Manager (tap ADD)");
      tft.setCursor(20, 128);
      tft.print("and enter your Twitch channel.");
    }
    return;
  }

  // 1) збираємо рядки знизу вгору: найновіше повідомлення — найнижче
  int nv = 0, used = 0;
  for (int mi = chatCount - 1; mi >= 0 && used < CHAT_H && nv < MAX_VLINES; mi--) {
    String lines[3];
    int n = wrapChat(chatBuf[mi], lines);
    int nick = strlen(chatBuf[mi].user) + 2;
    for (int li = n - 1; li >= 0 && nv < MAX_VLINES; li--) {
      lines[li].toCharArray(vText[nv], sizeof(vText[nv]));
      vColor[nv] = chatBuf[mi].color;
      vNick[nv] = (li == 0) ? nick : 0;
      vGapAbove[nv] = (li == 0);                  // між повідомленнями — невеликий проміжок
      used += CHAT_LINE_H + (li == 0 ? CHAT_GAP : 0);
      nv++;
    }
  }

  // 2) малюємо знизу вгору
  int y = CHAT_Y + CHAT_H;
  for (int k = 0; k < nv; k++) {
    int top = y - CHAT_LINE_H;
    if (top < CHAT_Y) break;
    drawChatLine(vText[k], vColor[k], vNick[k], top);
    y = top;
    if (vGapAbove[k]) {
      int g = min(CHAT_GAP, y - CHAT_Y);
      if (g > 0) { tft.fillRect(0, y - g, 320, g, BG_COLOR); y -= g; }
    }
  }
  if (y > CHAT_Y) tft.fillRect(0, CHAT_Y, 320, y - CHAT_Y, BG_COLOR);   // порожнє місце зверху
}

void drawChatStatic() {
  clearContent();
  drawChatBar();
  drawChatLines();
}

// ---------- Сторінка годинника ----------
void drawSecBar(int s) {
  const int X = 20, Y = 148, W = 280, H = 6;
  int newW = W * (s + 1) / 60;
  if (shownBarW < 0 || newW < shownBarW) {         // нова хвилина — очищаємо доріжку
    tft.fillRoundRect(X, Y, W, H, 3, TRACK_COLOR);
    shownBarW = 0;
  }
  for (int c = shownBarW; c < newW; c++) {
    tft.drawFastVLine(X + c, Y, H, mix565(ACCENT, ACCENT2, c * 255 / W));
  }
  shownBarW = newW;
}

void drawClock() {
  int h = 0, m = 0, s = 0;
  char buf[6];
  if (timeSynced) {
    getClock(h, m, s);
    snprintf(buf, sizeof(buf), "%02d%c%02d", h, (s % 2 == 0) ? ':' : ' ', m);   // двокрапка блимає
  } else {
    strcpy(buf, "--:--");
  }

  tft.setTextSize(8);
  for (int i = 0; i < 5; i++) {                    // перемальовуємо лише символи, що змінились
    if (buf[i] != shownTime[i]) {
      tft.setTextColor(i == 2 ? ACCENT : TEXT_COLOR, BG_COLOR);
      tft.setCursor(40 + i * 48, 70);
      tft.print(buf[i]);
      shownTime[i] = buf[i];
    }
  }

  if (timeSynced) drawSecBar(s);

  String d = timeSynced ? dateStr : String("waiting for PC...");
  if (d != shownDate) {
    tft.fillRect(0, 168, 320, 26, BG_COLOR);
    tft.setTextSize(2);
    tft.setTextColor(DIM_COLOR);
    int w = d.length() * 12;
    tft.setCursor((320 - w) / 2, 172);
    tft.print(d);
    shownDate = d;
  }
}

void drawClockStatic() {
  clearContent();
  memset(shownTime, 0, sizeof(shownTime));
  shownDate = "\x01";
  shownBarW = -1;
  drawClock();
}

// ---------- Перемикання сторінок ----------
void renderPage(int p) {
  if (p <= PAGE_MORE) drawDeck(p);
  else if (p == PAGE_MON) drawMonitorStatic();
  else if (p == PAGE_MUSIC) drawMusicStatic();
  else if (p == PAGE_CHAT) drawChatStatic();
  else drawClockStatic();
}

void setPage(int p) {
  page = p;
  drawerOpen = false;
  if (p != PAGE_CLOCK) idleActive = false;
  if (p == PAGE_CHAT) chatUnread = 0;
  drawHeader();
  renderPage(p);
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
  if (line.length() < 1) return;
  lastRx = millis();
  char type = line.charAt(0);

  if (type == 'S') {                                   // S|cpu|temp|ram|fps
    cpu = getField(line, 1).toInt();
    tempStr = getField(line, 2);
    ram = getField(line, 3).toInt();
    fps = getField(line, 4).toInt();
    if (page == PAGE_MON && !drawerOpen) drawMonitorValues();
  }
  else if (type == 'M') {                              // M|стан|назва|виконавець|прогрес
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
    if (page == PAGE_MUSIC && !drawerOpen) drawMusicDynamic();
  }
  else if (type == 'C') {                              // C|год|хв|сек|дата
    baseSecs = getField(line, 1).toInt() * 3600L + getField(line, 2).toInt() * 60L + getField(line, 3).toInt();
    baseMs = millis();
    dateStr = getField(line, 4);
    timeSynced = true;
  }
  else if (type == 'H') {                              // H|r|g|b|нік|текст
    ChatMsg m;
    m.color = RGB565(getField(line, 1).toInt(), getField(line, 2).toInt(), getField(line, 3).toInt());
    getField(line, 4).toCharArray(m.user, sizeof(m.user));
    getField(line, 5).toCharArray(m.text, sizeof(m.text));
    pushChat(m);
    if (page == PAGE_CHAT) {
      if (!drawerOpen) drawChatLines();
    } else if (chatUnread++ == 0) {
      drawHamburger();                                 // крапка на кнопці меню
    }
  }
  else if (type == 'Y') {                              // Y|режим|канал
    int mode = getField(line, 1).toInt();
    String ch = getField(line, 2);
    if (mode != chatMode || ch != chatChannel) {
      chatMode = mode;
      chatChannel = ch;
      if (page == PAGE_CHAT && !drawerOpen) drawChatBar();
    }
  }
  else if (type == 'O') {                              // O|секунд до заставки
    idleSec = getField(line, 1).toInt();
  }
  else if (type == 'X') {                              // очистити всі кнопки
    for (int i = 0; i < MAX_SLOTS; i++) slots[i].used = false;
  }
  else if (type == 'T') {                              // кольори теми
    ACCENT  = RGB565(getField(line, 1).toInt(), getField(line, 2).toInt(), getField(line, 3).toInt());
    ACCENT2 = RGB565(getField(line, 4).toInt(), getField(line, 5).toInt(), getField(line, 6).toInt());
  }
  else if (type == 'B') {                              // B|слот|id|літера|форма|r|g|b|підпис
    int sl = getField(line, 1).toInt();
    if (sl >= 0 && sl < MAX_SLOTS) {
      Slot& s = slots[sl];
      s.used = true;
      s.id = getField(line, 2).toInt();
      String gl = getField(line, 3);
      s.glyph = gl.length() ? gl.charAt(0) : '?';
      s.shape = getField(line, 4).toInt();
      s.color = RGB565(getField(line, 5).toInt(), getField(line, 6).toInt(), getField(line, 7).toInt());
      getField(line, 8).toCharArray(s.label, sizeof(s.label));
    }
  }
  else if (type == 'D') {                              // розкладку отримано — перемалювати все
    layoutReady = true;
    drawerOpen = false;
    drawHeader();
    renderPage(page);
  }
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      parseLine(rxLine);
      rxLine = "";
    } else if (c != '\r' && rxLine.length() < 300) {
      rxLine += c;
    }
  }
}

// ---------- Обробка дотику ----------
void handleTouch(int x, int y) {
  // Кнопка меню (ліва частина шапки)
  if (y < HEADER_H + 2 && x < MENU_HIT_W) {
    if (drawerOpen) closeDrawer(); else openDrawer();
    return;
  }

  // Меню відкрите: вибір пункту або закриття дотиком повз панель
  if (drawerOpen) {
    if (x < DRAWER_W && y >= DRAWER_ITEM_Y) {
      int i = (y - DRAWER_ITEM_Y) / DRAWER_ITEM_H;
      if (i >= 0 && i < NUM_PAGES) {
        drawDrawerItem(i, true);                              // коротка підсвітка
        delay(90);
        setPage(i);
        return;
      }
    }
    closeDrawer();
    return;
  }

  if (page <= PAGE_MORE) {
    int g = hitTest(page, x, y);
    if (g >= 0) {
      if (slots[g].used) {
        Serial.printf("BTN:%d\n", slots[g].id);
        drawSlot(g, true);
        delay(120);
        drawSlot(g, false);
      } else {
        Serial.println("CMD:ADD");                             // ПК відкриє менеджер кнопок
        int px, py;
        slotPos(g % PER_PAGE, px, py);
        tft.drawRoundRect(px, py, BTN_W, BTN_H, 10, ACCENT);
        delay(150);
        drawAddTile(g);
      }
    }
  }
  else if (page == PAGE_MUSIC && y >= 146) {
    int by = MUSIC_CY - 28;
    if (x < 108) {
      Serial.println("MEDIA:PREV");
      tft.drawRoundRect(18, by, 84, 56, 10, ACCENT);
      delay(100);
      tft.drawRoundRect(18, by, 84, 56, 10, BORDER_COLOR);
    } else if (x < 212) {
      Serial.println("MEDIA:PLAY");
      tft.drawCircle(160, MUSIC_CY, 35, TEXT_COLOR);
      delay(100);
      drawPlayIcon(mediaState == 1);
    } else {
      Serial.println("MEDIA:NEXT");
      tft.drawRoundRect(218, by, 84, 56, 10, ACCENT);
      delay(100);
      tft.drawRoundRect(218, by, 84, 56, 10, BORDER_COLOR);
    }
  }
}

void setup() {
  rxLine.reserve(320);                     // менше перевиділень пам'яті під рядки
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  customSPI.begin(TFT_SCK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin();
  tft.setRotation(1);

  pinMode(T_CS, OUTPUT);
  digitalWrite(T_CS, HIGH);

  loadCalibration();
  if (bootSplash()) runCalibration();

  tft.fillScreen(BG_COLOR);
  setPage(PAGE_APPS);

  lastActivity = millis();
  Serial.printf("BOOT:%d\n", (int)esp_reset_reason());   // чому плата запустилась (для діагностики)
  Serial.println("REQ:LAYOUT");
}

void loop() {
  handleSerial();

  // Діагностика: раз на 30 с шлемо стан пам'яті (ПК пише це в deck.log)
  static unsigned long lastDbg = 0;
  if (millis() - lastDbg > 30000) {
    lastDbg = millis();
    Serial.printf("DBG:heap=%u min=%u up=%lus\n", (unsigned)ESP.getFreeHeap(),
                  (unsigned)ESP.getMinFreeHeap(), millis() / 1000);
  }

  bool nowOnline = (lastRx != 0) && (millis() - lastRx < 4000);
  if (nowOnline != online) {
    online = nowOnline;
    drawStatusDot();
  }

  static unsigned long lastReq = 0;
  if (online && !layoutReady && millis() - lastReq > 2000) {
    lastReq = millis();
    Serial.println("REQ:LAYOUT");
  }

  // Годинник: оновлюємо сторінку і час у шапці
  static unsigned long lastClockTick = 0;
  if (millis() - lastClockTick > 250) {
    lastClockTick = millis();
    if (page == PAGE_CLOCK && !drawerOpen) drawClock();
    if (timeSynced) {
      int h, m, s;
      getClock(h, m, s);
      if (m != shownHeaderMin) {
        shownHeaderMin = m;
        drawHeaderTime();
        drawStatusDot();
      }
    }
  }

  // Заставка: довго не торкалися — показуємо годинник
  if (idleSec > 0 && !idleActive && page != PAGE_CLOCK && timeSynced &&
      millis() - lastActivity > (unsigned long)idleSec * 1000UL) {
    pageBeforeIdle = page;
    setPage(PAGE_CLOCK);
    idleActive = true;
  }

  int x, y;
  if (pollTouch(x, y) && millis() - lastPress > 150) {
    lastPress = millis();
    lastActivity = millis();
    if (idleActive) {                                          // перший дотик лише "будить" екран
      idleActive = false;
      setPage(pageBeforeIdle);
    } else {
      handleTouch(x, y);
    }
  }
}
