/*  _
** |_|___ ___
** | |_ -|_ -|
** |_|___|___|
**  iss(c)2020
**
**  public site: https://forum.defence-force.org/viewtopic.php?f=9&t=1699
**
**  Updated: 2020.10.05 - fixed bit operation - @john
**           2020.10.29 - fixed more bit operation - @thekorex
**           2021.11.09 - Added a blink ratio to slow down the blinking during testing
**                      - Also added more feedback on the serial port - @Franks3DShop
**           2022.03.10 - Added LCD 16x2 with PCF8574 module to display progress, success and errors.
**                        Connect the LCD SDA to A4 and SCL to A5, +5 to Vcc and GND to GND.
**           2022.04.29 - Changed LCD 16x2 to 128x64 OLED display, connection same as LCD 16x2
**           2022.05.05 - Test patterns can be deactivated to step through the display screens
**           2026.12.01 - Rework:
**                        - FIX: A4/A5 are XA0/XA2 *and* SDA/SCL. While the I2C (TWI) unit is enabled it
**                          overrides these pins, so XA0/XA2 never changed and only 1/4 of the chip was
**                          tested. The TWI unit is now switched off during the memory test and the
**                          display is re-initialised afterwards.
**                        - Direct port access instead of digitalWrite()/digitalRead() (~30x faster)
**                        - OLED reset pin removed (pin 4 is XA5), display output deduplicated,
**                          strings moved to flash (F()), debug variant replaced by SKIP_MEMORY_TESTS
**                        - Detailed error report (test, address, row, column, expected/read value)
**                        - New tests: March C-, checkerboard and data retention instead of
**                          "write and read back at once" (finds address and coupling faults)
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

/* ========================= Configuration ========================== */

// 1 = skip the memory tests and only step through the display screens (debugging)
#define SKIP_MEMORY_TESTS   0

#define SCREEN_WIDTH      128   // OLED display width, in pixels
#define SCREEN_HEIGHT      64   // OLED display height, in pixels
#define OLED_ADDRESS     0x3C   // 0x3D for some 128x64 modules
#define OLED_RESET         -1   // the 4-pin modules have no reset line (pin 4 is XA5!)

// Wait after CAS falls before DO is sampled, in CPU cycles (62.5 ns each @ 16 MHz).
// 4 cycles + input synchroniser are enough for -15 and -20 parts.
#define CAS_READ_DELAY      4

// Retention test: time without any refresh, in ms. The defaults are the
// refresh periods from the data sheets. Larger values make a stress test
// (good chips usually keep their data much longer at room temperature).
#define RETENTION_MS_4164     2
#define RETENTION_MS_41256    4

#define SCREEN_DELAY_MS  1500   // how long the start screen is shown

/* ========================= Pin assignment ========================= */

// Arduino pin numbers (Nano / Uno)
#define DI          15  // PC1
#define DO           8  // PB0
#define CAS          9  // PB1
#define RAS         17  // PC3
#define WE          16  // PC2

#define XA0         18  // PC4  (= SDA!)
#define XA1          2  // PD2
#define XA2         19  // PC5  (= SCL!)
#define XA3          6  // PD6
#define XA4          5  // PD5
#define XA5          4  // PD4
#define XA6          7  // PD7
#define XA7          3  // PD3
#define XA8         14  // PC0

#define M_TYPE      10  // PB2  jumper: open = 41256, set = 4164
#define R_LED       11  // PB3  active low
#define G_LED       12  // PB4  active low

#define BUS_SIZE     9

// The same signals as port bits. The test loops use these directly because
// digitalWrite() takes ~4 us per call. They MUST match the pin numbers above.
#define DO_BIT      _BV(PB0)
#define CAS_BIT     _BV(PB1)
#define R_LED_BIT   _BV(PB3)
#define G_LED_BIT   _BV(PB4)

#define XA8_BIT     _BV(PC0)
#define DI_BIT      _BV(PC1)
#define WE_BIT      _BV(PC2)
#define RAS_BIT     _BV(PC3)
#define XA0_BIT     _BV(PC4)
#define XA2_BIT     _BV(PC5)

#define ADDR_MASK_C (XA0_BIT | XA2_BIT | XA8_BIT)
#define ADDR_MASK_D (_BV(PD2) | _BV(PD3) | _BV(PD4) | _BV(PD5) | _BV(PD6) | _BV(PD7))

const uint8_t a_bus[BUS_SIZE] = {
  XA0, XA1, XA2, XA3, XA4, XA5, XA6, XA7, XA8
};

/* ========================= Globals ================================ */

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

static bool     oledOk;      // display buffer could be allocated
static bool     is41256;     // chip type from the M_TYPE jumper
static uint8_t  addrBits;    // 9 (41256) or 8 (4164)
static uint16_t addrCount;   // rows (= columns) of the chip

struct Failure {
  uint16_t row, col;
  uint8_t  expected, actual;
  uint8_t  element;          // March element (1-based)
};
static Failure failure;

/* ========================= Low level DRAM access ================== */

// Value of the address bus split into the bits of port C and port D.
struct BusAddr {
  uint8_t c, d;
};

static inline __attribute__((always_inline)) BusAddr busAddr(uint16_t a)
{
  BusAddr b = { 0, 0 };
  if (a & 0x001) b.c |= XA0_BIT;
  if (a & 0x002) b.d |= _BV(PD2);  // XA1
  if (a & 0x004) b.c |= XA2_BIT;
  if (a & 0x008) b.d |= _BV(PD6);  // XA3
  if (a & 0x010) b.d |= _BV(PD5);  // XA4
  if (a & 0x020) b.d |= _BV(PD4);  // XA5
  if (a & 0x040) b.d |= _BV(PD7);  // XA6
  if (a & 0x080) b.d |= _BV(PD3);  // XA7
  if (a & 0x100) b.c |= XA8_BIT;
  return b;
}

// The following functions must be called with interrupts disabled
// (read-modify-write of the port registers).

static inline __attribute__((always_inline)) void putAddr(BusAddr a)
{
  PORTC = (PORTC & ~ADDR_MASK_C) | a.c;
  PORTD = (PORTD & ~ADDR_MASK_D) | a.d;
}

// Early write cycle: WE goes low before CAS, so DO stays high impedance.
static inline __attribute__((always_inline)) void dramWrite(BusAddr row, BusAddr col, uint8_t v)
{
  putAddr(row);
  PORTC &= ~RAS_BIT;                                   // latch row
  PORTC = (PORTC & ~(ADDR_MASK_C | DI_BIT | WE_BIT)) | col.c | (v ? DI_BIT : 0);
  PORTD = (PORTD & ~ADDR_MASK_D) | col.d;
  PORTB &= ~CAS_BIT;                                   // latch column + data
  __builtin_avr_delay_cycles(2);                       // tCAS / tWP
  PORTB |= CAS_BIT;
  PORTC |= WE_BIT | RAS_BIT;
  __builtin_avr_delay_cycles(1);                       // tRP
}

static inline __attribute__((always_inline)) uint8_t dramRead(BusAddr row, BusAddr col)
{
  putAddr(row);
  PORTC &= ~RAS_BIT;                                   // latch row
  putAddr(col);
  PORTB &= ~CAS_BIT;                                   // latch column
  __builtin_avr_delay_cycles(CAS_READ_DELAY);          // tCAC
  uint8_t v = PINB & DO_BIT;
  PORTB |= CAS_BIT;
  PORTC |= RAS_BIT;
  __builtin_avr_delay_cycles(1);                       // tRP
  return v ? 1 : 0;
}

// Toggle the green LED now and then to show that the test is running.
// (Writing a 1 to PINx toggles the output on the ATmega328P.)
static inline __attribute__((always_inline)) void progress(uint16_t col)
{
  if ((col & 0x3F) == 0x3F)
    PINB = G_LED_BIT;
}

static bool fail(uint16_t r, uint16_t c, uint8_t expected, uint8_t actual)
{
  failure.row = r;
  failure.col = c;
  failure.expected = expected;
  failure.actual = actual;
  return false;
}

/* ========================= Tests ================================== */
/*
** All tests are March tests: a sequence of "elements", each of which walks
** through the whole chip (ascending or descending) and performs the same
** operations on every cell, e.g. "read, expect 0, then write 1".
** In contrast to "write a cell and read it back at once", the value has to
** survive while the rest of the chip is accessed, so this also finds
** address decoder faults (two addresses hitting the same cell), coupling
** faults between cells and data retention problems.
**
** Refresh: the row address is the fastest changing part of the address, so
** every row gets a RAS cycle in each column pass. A read+write costs about
** 8 us, and refresh only uses A0-A7 (41256: 256 rows / 4 ms) or A0-A6
** (4164: 128 rows / 2 ms), so every refresh row is hit at least every
** ~2 ms (41256) or ~1 ms (4164) - about half the specified period.
** Don't make the inner loop much slower than that!
*/

// Operations of one March element
#define M_DOWN   0x01   // descending address order (default: ascending)
#define M_R0     0x02   // read and expect 0
#define M_R1     0x06   // read and expect 1
#define M_W0     0x08   // write 0
#define M_W1     0x18   // write 1
#define M_PAUSE  0x20   // no element: wait without any access (retention)

#define M_READ   0x02
#define M_RVAL   0x04
#define M_WRITE  0x08
#define M_WVAL   0x10

// Data background, XORed with the values of the March elements
#define BG_SOLID    0
#define BG_CHECKER  1   // (row ^ col) & 1

// March C- (10n): stuck-at, transition, address decoder and coupling faults
//   {(w0); up(r0,w1); up(r1,w0); down(r0,w1); down(r1,w0); (r0)}
static const uint8_t marchCMinus[] PROGMEM = {
  M_W0, M_R0 | M_W1, M_R1 | M_W0, M_DOWN | M_R0 | M_W1, M_DOWN | M_R1 | M_W0, M_R0
};

// Checkerboard (4n): every cell differs from its logical neighbours,
// finds leakage between adjacent cells
static const uint8_t checkerboard[] PROGMEM = {
  M_W0, M_R0, M_W1, M_R1
};

// Data retention (4n + 2 pauses): both values must survive the refresh period
static const uint8_t retention[] PROGMEM = {
  M_W0, M_PAUSE, M_R0 | M_W1, M_PAUSE, M_R1
};

static void retentionPause()
{
  uint8_t ms = is41256 ? RETENTION_MS_41256 : RETENTION_MS_4164;
  while (ms--)
    delayMicroseconds(1000);       // busy wait, works with interrupts disabled
}

static bool marchElement(uint8_t op, uint8_t bg)
{
  const bool    down = op & M_DOWN;
  const uint8_t rval = (op & M_RVAL) ? 1 : 0;
  const uint8_t wval = (op & M_WVAL) ? 1 : 0;

  for (uint16_t i = 0; i < addrCount; i++) {
    uint16_t c = down ? addrCount - 1 - i : i;
    BusAddr col = busAddr(c);
    progress(i);
    for (uint16_t j = 0; j < addrCount; j++) {
      uint16_t r = down ? addrCount - 1 - j : j;
      BusAddr row = busAddr(r);
      uint8_t inv = (bg == BG_CHECKER) ? (r ^ c) & 1 : 0;
      if (op & M_READ) {
        uint8_t expected = rval ^ inv;
        uint8_t got = dramRead(row, col);
        if (got != expected)
          return fail(r, c, expected, got);
      }
      if (op & M_WRITE)
        dramWrite(row, col, wval ^ inv);
    }
  }
  return true;
}

static bool runMarch(const uint8_t *elements, uint8_t count, uint8_t bg)
{
  for (uint8_t e = 0; e < count; e++) {
    uint8_t op = pgm_read_byte(&elements[e]);
    failure.element = e + 1;
    if (op & M_PAUSE)
      retentionPause();
    else if (!marchElement(op, bg))
      return false;
  }
  return true;
}

#define NUM_TESTS 3

static const __FlashStringHelper *testName(uint8_t i)
{
  switch (i) {
    case 0:  return F("March C-");
    case 1:  return F("Checker");
    default: return F("Retention");
  }
}

static bool runTest(uint8_t i)
{
  switch (i) {
    case 0:  return runMarch(marchCMinus, sizeof(marchCMinus), BG_SOLID);
    case 1:  return runMarch(checkerboard, sizeof(checkerboard), BG_CHECKER);
    default: return runMarch(retention, sizeof(retention), BG_SOLID);
  }
}

/* ========================= Display ================================ */

// XA0/XA2 share A4/A5 with SDA/SCL. The TWI unit is only enabled while the
// display is updated, and since the controller may have taken the address
// activity for I2C traffic it is re-initialised every time.
static bool oledAcquire()
{
  oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, false, true);
  if (oledOk) {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
  }
  return oledOk;
}

// Switches the TWI unit off, A4/A5 are plain outputs (XA0/XA2) again.
static void oledRelease()
{
  TWCR = 0;
  DDRC |= ADDR_MASK_C;
}

static void printCentered(const __FlashStringHelper *s, uint8_t size, int16_t y)
{
  int16_t x1, y1;
  uint16_t w, h;
  display.setTextSize(size);
  display.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - w) / 2, y);
  display.print(s);
}

static const __FlashStringHelper *chipName()
{
  return is41256 ? F("41256") : F("4164");
}

static void showStart()
{
  if (!oledAcquire())
    return;
  printCentered(F("DRAM Tester"), 1, 0);
  printCentered(chipName(), 2, 22);
  printCentered(is41256 ? F("256K x 1") : F("64K x 1"), 1, 48);
  display.display();
}

static void showTest(uint8_t i)
{
  if (!oledAcquire())
    return;
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(chipName());
  display.setCursor(80, 0);
  display.print(F("Test "));
  display.print(i + 1);
  display.print('/');
  display.print(NUM_TESTS);
  printCentered(testName(i), 2, 24);
  printCentered(F("running..."), 1, 52);
  display.display();
}

static void showOk()
{
  if (!oledAcquire())
    return;
  printCentered(chipName(), 1, 0);
  printCentered(F("Chip OK!"), 2, 24);
  printCentered(F("RESET = test again"), 1, 56);
  display.display();
}

static void printHex(Print &p, uint32_t v, uint8_t digits)
{
  p.print('$');
  for (int8_t s = (digits - 1) * 4; s >= 0; s -= 4)
    p.print((uint8_t)((v >> s) & 0xF), HEX);
}

static uint32_t failAddress()
{
  return ((uint32_t)failure.col << addrBits) | failure.row;
}

static void showError(uint8_t test)
{
  if (!oledAcquire())
    return;
  printCentered(F("Chip bad"), 2, 0);
  display.setTextSize(1);
  display.setCursor(0, 20);
  display.print(testName(test));
  display.print(F(", step "));
  display.print(failure.element);
  display.setCursor(0, 30);
  display.print(F("Addr: "));
  printHex(display, failAddress(), 5);
  display.setCursor(0, 40);
  display.print(F("Row "));
  printHex(display, failure.row, 3);
  display.print(F("  Col "));
  printHex(display, failure.col, 3);
  display.setCursor(0, 50);
  display.print(F("Exp "));
  display.print(failure.expected);
  display.print(F("  Read "));
  display.print(failure.actual);
  display.display();
}

/* ========================= Result handling ======================== */

static void ledOff()
{
  digitalWrite(R_LED, HIGH);
  digitalWrite(G_LED, HIGH);
}

static void halt()
{
  for (;;)
    ;
}

static void reportOk()
{
  digitalWrite(R_LED, HIGH);
  digitalWrite(G_LED, LOW);
  Serial.println(F("Chip OK!"));
  showOk();
  halt();
}

static void reportError(uint8_t test)
{
  digitalWrite(R_LED, LOW);
  digitalWrite(G_LED, HIGH);
  Serial.print(F("FAILED in step "));
  Serial.println(failure.element);
  Serial.print(F("  address "));
  printHex(Serial, failAddress(), 5);
  Serial.print(F(" (row "));
  printHex(Serial, failure.row, 3);
  Serial.print(F(", col "));
  printHex(Serial, failure.col, 3);
  Serial.print(F("), expected "));
  Serial.print(failure.expected);
  Serial.print(F(", read "));
  Serial.println(failure.actual);
  showError(test);
  halt();
}

/* ========================= Arduino entry points =================== */

void setup()
{
  Serial.begin(115200);
  Serial.println();
  Serial.print(F("DRAM TESTER "));

  for (uint8_t i = 0; i < BUS_SIZE; i++)
    pinMode(a_bus[i], OUTPUT);

  digitalWrite(WE, HIGH);
  digitalWrite(RAS, HIGH);
  digitalWrite(CAS, HIGH);
  pinMode(CAS, OUTPUT);
  pinMode(RAS, OUTPUT);
  pinMode(WE, OUTPUT);
  pinMode(DI, OUTPUT);

  ledOff();
  pinMode(R_LED, OUTPUT);
  pinMode(G_LED, OUTPUT);

  pinMode(M_TYPE, INPUT);
  pinMode(DO, INPUT);

  is41256 = digitalRead(M_TYPE);       // jumper not set -> 41256
  addrBits = is41256 ? BUS_SIZE : BUS_SIZE - 1;
  addrCount = 1u << addrBits;
  Serial.println(is41256 ? F("41256 (256Kx1)") : F("4164 (64Kx1)"));

  showStart();
  delay(SCREEN_DELAY_MS);
  oledRelease();

  // Initialisation: the chip needs 8 RAS cycles after power up.
  digitalWrite(R_LED, LOW);
  digitalWrite(G_LED, LOW);
  noInterrupts();
  for (uint16_t i = 0; i < (1u << BUS_SIZE); i++) {
    PORTC &= ~RAS_BIT;
    __builtin_avr_delay_cycles(3);
    PORTC |= RAS_BIT;
    __builtin_avr_delay_cycles(2);
  }
  interrupts();
  ledOff();
}

void loop()
{
  for (uint8_t i = 0; i < NUM_TESTS; i++) {
    Serial.print(F("Test "));
    Serial.print(i + 1);
    Serial.print(F(": "));
    Serial.print(testName(i));
    Serial.print(F(" ... "));
    showTest(i);

    bool ok = true;
#if !SKIP_MEMORY_TESTS
    Serial.flush();
    oledRelease();
    noInterrupts();
    ok = runTest(i);
    interrupts();
#else
    delay(2000);
#endif
    ledOff();
    if (!ok)
      reportError(i);
    Serial.println(F("ok"));
  }
  reportOk();
}
