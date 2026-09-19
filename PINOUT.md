# DiaGauge FX (DIAGAUGE_FX_MP01 Ver R2) — recovered pinout

STM32F769NIH6, HSE 25 MHz crystal, stock SYSCLK 200 MHz (PLLM 25, PLLN 400, PLLP 2).
Recovered 2026-09-18 by disassembling the factory firmware (backup/diagauge_fx_flash_2MB.bin, sha256 9cc1c41f…).
Bootloader v3.1 reachable on USART1 via J1 with BOOT0 high; readout protection level 0.

## J1 programming header (square pad = pin 1, right-hand end with the silkscreen upright)
| Pin | Signal |
|---|---|
| 1 | 3.3 V |
| 2 | GND |
| 3 | BOOT0 (jumper to pin 1 for the ROM bootloader) |
| 4 | STM32 TX (USART1_TX PA9) |
| 5 | STM32 RX (USART1_RX PA10) |
SW1 footprint = reset (NRST to GND).

## Display: 800x480 parallel RGB888 on LTDC (no DSI), backlight PWM TIM14_CH1 on PA7
**VERIFIED WORKING 2026-09-18**: colour bars pixel-exact, black/primaries clean, pixel clock 24 MHz (PLLSAI N192 R4 divR2), polarities all active-low / normal clock, framebuffer in SDRAM at 0xC0000000. Backlight above ~70% browns the board out on USB power. No panel SPI init needed.
R0 PI15, R1 PJ0, R2 PJ1, R3 PJ2, R4 PJ3, R5 PJ4, R6 PJ5, R7 PG6 · G0 PB1, G1 PB0, G2 PA6, G3 PC9, G4 PB10, G5 PB11, G6 PI11 (AF9, not AF14), G7 PB5 ·
B0 PJ12, B1 PJ13, B2 PJ14, B3 PJ15, B4 PK3, B5 PK4, B6 PK5, B7 PK6 · HSYNC PI12, VSYNC PI13, CLK PI14, DE PK7.
LTDC init: HSync 7, VSync 3, AccHBP 14, AccVBP 5, AccActiveW 814, AccActiveH 485, TotalW 820, TotalH 487, all polarities 0.

## SDRAM: ISSI IS42S32800J 32 MB, 32-bit, FMC bank 1 (0xC0000000)
9 column / 12 row bits, 4 banks, CAS 3, clock period 2, read burst on. Standard F769 FMC pin set:
D0-3 PD14,PD15,PD0,PD1 · D4-12 PE7-PE15 · D13-15 PD8-PD10 · D16-23 PH8-PH15 · D24-27 PI0-PI3 · D28-29 PI6,PI7 · D30-31 PI9,PI10 ·
A0-5 PF0-PF5 · A6-9 PF12-PF15 · A10-11 PG0,PG1 · BA0 PG4 · BA1 PG5 · SDCLK PG8 · SDNCAS PG15 · SDNRAS PF11 · SDNWE PH5 · SDNE0 PH3 · SDCKE0 PH2 · NBL0-3 PE0,PE1,PI4,PI5.

## Storage and comms
- QSPI NOR (U4), bank 1: CLK PB2, NCS PB6, IO0 PF8, IO1 PF9, IO2 PF7, IO3 PF6
- microSD on SDMMC2: CK PD6, CMD PD7, D0 PG9, D1 PG10, D2 PB3, D3 PB4
- USB mini-B on OTG_HS in FS mode: DM PB14, DP PB15 (ROM DFU impossible)
- USART3 TX PC10 / RX PC11 (115200) · USART2 TX PA2 / RX PA3 (9600, Bluetooth "AT+UART")
- I2C1 SCL PB8 / SDA PB9 · CAN1 RX PA11 / TX PA12 · SPI4 SCK PE2 MISO PE5 MOSI PE6 · SPI6 SCK PG13 MISO PG12 MOSI PG14

## Touch (capacitive, Sitronix ST16xx-class) — from the stock firmware
I2C1 PB8/PB9, device address 0x55 (0xAA write), touch data read as 3 bytes from register 0x12 inside the EXTI2 handler -> **INT = PC2**
(falling edge, pull-up). Stock inits I2C1 at 400 kHz (timing 0x00401959) then the app re-inits at 100 kHz (0x00C0EAFF).
Flex label FPC-YT5500RLBA-01-100N-1; panel bezel EK1PRO. Touch flex connector = **J4** (6-pin ZIF on the display side of the mainboard): pin 1 = 3.3 V, pin 2 = SCL (PB8), pin 3 = SDA (PB9), pin 4/5 = INT/RST (both idle 3.3 V), pin 6 = GND — mapped by wiggling PB8/PB9 with a meter on the tails. On our firmware the chip does not ACK at 0x55 (2026-09-18): power/reset path still unidentified.
Stock resting output levels (MX_GPIO_Init): HIGH PE4 PA4 PA8 PA15 PD2 PD3 PC7 PC13; LOW PC6 PC8 PC12 PD5 PD12 PD13.
Explorer results: I2C1 empty on our fw; QSPI Micron 512 Mbit; microSD on SDMMC2 works (64 GB card seen); PC5 ~0.5 V (supply sense); RTC on LSE, date unset;
**PD4 = the front button** (active low); **PG11 = SD card detect** (low = card in). Buzzer not found by GPIO toggling.

## How the m9 suite firmware uses the map
- Buttons: PD4 = MAIN (pull-up), PC0 = A, PC1 = B (pull-up, active low), PC3 = C (pull-down, active high); PC2 left to the touch INT.
- QSPI (Micron MT25QL512/N25Q512, JEDEC 20 BA 20): 4-byte address commands 0x13 read / 0x12 program / 0x21 4 KB erase / 0xDC 64 KB erase, 25 MHz single line.
  Settings block at 0x03FF0000 (last 64 KB) so the factory assets in the low region are untouched.
- SDMMC2: 1-bit bus at 12 MHz (48 MHz CLK48 / 4); 4-bit switching still avoided (hung the HAL earlier). FatFs drive 0.
  Block transfers are one block per HAL call with the USB interrupt masked for the duration: the polled FIFO loop underran whenever the
  USB ISR (one per 64-byte packet during uploads) preempted it, truncating files silently. Verified byte-exact after the change.
- CAN1: APB1 50 MHz, 10 tq per bit (SJW 1, BS1 7, BS2 2), prescaler 5000 / kbps -> 1000/500/250/125/100/50/20/10 kbps. Silent mode never drives PA12.
- USB OTG_HS FS PHY: CDC PID 0x5740, MSC PID 0x5720, same VID 0x0483.
- RTC: on the F7 the RTC register interface has its own APB clock gate, RCC_APB1ENR bit 10 (RTCEN), which the HAL's `__HAL_RCC_RTC_ENABLE()` does not set;
  without it every RTC register reads 0 and HAL_RTC_Init fails. Set it before touching the RTC. LSE 32.768 kHz runs, coin cell keeps time through power cycles (verified 2026-09-18).
- DO NOT drive PC6, PC12, PD12 or PD13 low: pulling PC6 low (first of the four tried) killed the MCU until a power cycle; PC6 is most likely the soft power-latch.
- DMA2D used for fills and blits (no D-cache enabled, so no maintenance needed). Framebuffer 0xC0000000; scratch buffers at +4 MB (BMP rows), +8 MB (QSPI backup), +12 MB (uploads).

## Buttons and misc inputs
EXTI inputs PC0, PC1, PC2 (falling, pull-up), PC3 (both edges, pull-down). Plain inputs PA0, PA5, PB13, PC4, PD4, PD11, PG11. PC5 analog. PA13 forced to input (SWD disabled by stock firmware).

## Push-pull outputs
- **PD5 = green LED (LED2)** — confirmed by blinking
- **J4 fully mapped (2026-09-18 evening)**: pin 1 = 3.3 V switched by **PD2**, pin 2 = SCL (PB8), pin 3 = SDA (PB9), pin 4 = controller RESET (pull-up only, no MCU
  output drives it, matching the stock firmware's empty reset routine), pin 5 = INT to **PC2** (driving PC2 swings pin 5 0-3.3 V), pin 6 = GND.
  Bring-up variants tried with no ACK at any address: plain power-cycle, power-on with INT held low, power-on with INT held high, manual reset pulse.
  Verdict: controller or flex faulty. `Wt0`/`Wt1` repeat the power-on experiments, `WPC2` drives the INT line for a meter.
- **PD2 = touch panel power switch**: toggling it swings J4 pin 1 between 0 and 3.3 V (found by the slow wiggle 2026-09-18 evening). Held HIGH at boot.
  A power cycle of the panel (PD2 low 1 s, high) followed by a full I2C1 scan still found no device. Slow wiggles of PC7, PC13, PD3, PE4, PA8, PA15, PC12, PD12
  produced no movement on J4 pin 4, so pins 4/5 are not driven by those outputs (pull-ups only, or the INT input on PC2).
- **Ground offset**: the board ground (J1-2, J4-6) sits about 0.7 V above the USB shell ground (a diode in the gauge's ground path). Measure panel
  signals against J4 pin 6. SCL (J4-2) idles at only 2.6 V above board ground: the line is being loaded, most likely by a damaged controller input.
- **PC8 = buzzer drive** — found 2026-09-18 evening: slow toggling made it chirp (the earlier tone sweep had skipped PC8). Stock rests it LOW (silent). `z5` plays a 2.5 kHz burst.
- **PA4** — pulsing it resets the board: a power-rail enable (panel/backlight supply), drive high once
- Roles still open: PA8, PA15, PC6, PC7, PC8, PC12, PC13, PD2, PD3, PD12, PD13, PE4
