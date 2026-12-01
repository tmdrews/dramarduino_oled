# dramarduino_oled
A OLED mod for the DRAM Arduino project as designed in https://forum.defence-force.org/viewtopic.php?t=1699

I used an Arduino Nano and the PCB Secco designed for the project.
https://www.pcbway.com/project/shareproject/DRAM_Test_Shield_for_Arduino_Uno_and_Nano.html

When using this board with the OLED Mod and a Arduino Nano you have to make a wire bridge from the ground pin of the arduino to the ground pin right to the 5V pin near R1.

## Usage

Open `DRAM_Tester_MiniOled/DRAM_Tester_MiniOled.ino` in the Arduino IDE. Required libraries:
*Adafruit SSD1306* and *Adafruit GFX* (Library Manager).

Jumper on D10 (M_TYPE): open = 41256 (256K x 1), set = 4164 (64K x 1).

Set `SKIP_MEMORY_TESTS` to `1` to only step through the display screens (replaces the former
`..._Test_with_deactivate_Patterns.ino`).

### Tests

| # | Test | Operations | Finds |
|---|------|-----------|-------|
| 1 | March C- | `(w0) ⇑(r0,w1) ⇑(r1,w0) ⇓(r0,w1) ⇓(r1,w0) (r0)` | stuck-at, transition, address decoder and coupling faults |
| 2 | Checker | checkerboard and inverted checkerboard, write all / read all | leakage between neighbouring cells |
| 3 | Retention | write 0, wait, read 0 + write 1, wait, read 1 | cells that lose their data within the refresh period |

On an error the serial port and the OLED show the test, the step, the address (row/column) and the
expected/read value. The wait time of the retention test is set by `RETENTION_MS_4164` /
`RETENTION_MS_41256` (default: the refresh period from the data sheets, 2 ms / 4 ms).

A complete run takes roughly 20 s for a 41256 and 5 s for a 4164.

### Note on A4/A5

On the shield A4/A5 are the DRAM address lines XA0/XA2 and at the same time SDA/SCL of the OLED.
While the I2C unit of the ATmega is enabled it takes over these pins, so the sketch switches it off
during the memory test and re-initialises the display afterwards. (Older versions of this sketch
left it on, so XA0/XA2 never changed and only a quarter of the chip was actually tested.)
