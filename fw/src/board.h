// DiaGauge FX mainboard (DIAGAUGE_FX_MP01 Ver R2) — STM32F769NIH6 pinout
// Recovered from the factory firmware's GPIO/peripheral init on 2026-09-18.
#pragma once
#include "stm32f7xx_hal.h"

// ---- Serial (J1 programming header: pin1 3V3, pin2 GND, pin3 BOOT0, pin4 STM32 TX, pin5 STM32 RX)
#define BRD_USART1              USART1          // PA9 TX / PA10 RX  (AF7)  115200 in stock firmware
#define BRD_USART3              USART3          // PC10 TX / PC11 RX (AF7)  115200 in stock firmware
#define BRD_USART2              USART2          // PA2 TX / PA3 RX   (AF7)  9600, Bluetooth module

// ---- Display: 800x480 parallel RGB888 on LTDC (no DSI)
#define LCD_W                   800
#define LCD_H                   480
// LTDC_InitTypeDef values used by the stock firmware
#define LCD_HSYNC               7      // HorizontalSync   (HSW-1)
#define LCD_VSYNC               3      // VerticalSync     (VSH-1)
#define LCD_ACC_HBP             14     // AccumulatedHBP
#define LCD_ACC_VBP             5      // AccumulatedVBP
#define LCD_ACC_AW              814    // AccumulatedActiveW
#define LCD_ACC_AH              485    // AccumulatedActiveH
#define LCD_TOTAL_W             820    // TotalWidth
#define LCD_TOTAL_H             487    // TotalHeigh
// polarities: HS, VS, DE, PC all 0 (LTDC_HSPOLARITY_AL, VSPOLARITY_AL, DEPOLARITY_AL, PCPOLARITY_IPC)

// LTDC pins (all AF14 except PI11 = AF9): R0 PI15, R1 PJ0, R2 PJ1, R3 PJ2, R4 PJ3, R5 PJ4, R6 PJ5, R7 PG6
//                       G0 PB1,  G1 PB0, G2 PA6, G3 PC9, G4 PB10, G5 PB11, G6 PI11 (AF9, not AF14), G7 PB5
//                       B0 PJ12, B1 PJ13, B2 PJ14, B3 PJ15, B4 PK3, B5 PK4, B6 PK5, B7 PK6
//                       HSYNC PI12, VSYNC PI13, CLK PI14, DE PK7
#define LTDC_PINS_A             (GPIO_PIN_6)
#define LTDC_PINS_B             (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_5|GPIO_PIN_10|GPIO_PIN_11)
#define LTDC_PINS_C             (GPIO_PIN_9)
#define LTDC_PINS_G             (GPIO_PIN_6)
#define LTDC_PINS_I             (GPIO_PIN_11|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15)
#define LTDC_PINS_J             (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4|GPIO_PIN_5|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15)
#define LTDC_PINS_K             (GPIO_PIN_3|GPIO_PIN_4|GPIO_PIN_5|GPIO_PIN_6|GPIO_PIN_7)

// Backlight PWM: TIM14_CH1 on PA7 (AF9)
#define BL_TIM                  TIM14
#define BL_GPIO                 GPIOA
#define BL_PIN                  GPIO_PIN_7

// ---- SDRAM: ISSI IS42S32800J, 32-bit, 8M x 32 = 32 MB on FMC bank 1 (0xC0000000)
// FMC_SDRAM_InitTypeDef from stock firmware: bank1, 9 column bits, 12 row bits, 32-bit, 4 banks, CAS 3,
// write protection off, clock period 2 (HCLK/2), read burst on, pipe delay 0.
#define SDRAM_BASE              0xC0000000u
#define SDRAM_SIZE              (32u*1024u*1024u)
// pins (all AF12): D0..D3 PD14,PD15,PD0,PD1 ; D4..D12 PE7..PE15 ; D13..D15 PD8..PD10 ; D16..D23 PH8..PH15 ;
// D24..D27 PI0..PI3 ; D28,D29 PI6,PI7 ; D30,D31 PI9,PI10 ; A0..A5 PF0..PF5 ; A6..A9 PF12..PF15 ; A10,A11 PG0,PG1 ;
// BA0 PG4, BA1 PG5 ; SDCLK PG8 ; SDNCAS PG15 ; SDNRAS PF11 ; SDNWE PH5 ; SDNE0 PH3 ; SDCKE0 PH2 ; NBL0..3 PE0,PE1,PI4,PI5
#define FMC_PINS_D              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_8|GPIO_PIN_9|GPIO_PIN_10|GPIO_PIN_14|GPIO_PIN_15)
#define FMC_PINS_E              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_7|GPIO_PIN_8|GPIO_PIN_9|GPIO_PIN_10|GPIO_PIN_11|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15)
#define FMC_PINS_F              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4|GPIO_PIN_5|GPIO_PIN_11|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15)
#define FMC_PINS_G              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_4|GPIO_PIN_5|GPIO_PIN_8|GPIO_PIN_15)
#define FMC_PINS_H              (GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_5|GPIO_PIN_8|GPIO_PIN_9|GPIO_PIN_10|GPIO_PIN_11|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14|GPIO_PIN_15)
#define FMC_PINS_I              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4|GPIO_PIN_5|GPIO_PIN_6|GPIO_PIN_7|GPIO_PIN_9|GPIO_PIN_10)

// ---- Storage
// QSPI NOR flash (U4) on QUADSPI bank 1: CLK PB2 (AF9), NCS PB6 (AF10), IO0 PF8, IO1 PF9, IO2 PF7, IO3 PF6 (AF9/AF10)
// microSD on SDMMC2: CK PD6, CMD PD7, D0 PG9, D1 PG10, D2 PB3, D3 PB4 (AF11 / AF10)

// ---- Other peripherals
// I2C1 SCL PB8 / SDA PB9 (AF4, open-drain, pull-up) — probably the touch controller or an EEPROM
// CAN1 RX PA11 / TX PA12 (AF9) ; SPI4 SCK PE2, MISO PE5, MOSI PE6 ; SPI6 SCK PG13, MISO PG12, MOSI PG14
// USB OTG_HS in FS mode: DM PB14 / DP PB15 (AF12) — the mini-USB socket

// ---- Buttons (EXTI inputs): PC0, PC1, PC2 falling-edge with pull-up; PC3 both edges with pull-down
#define BTN_PINS_C              (GPIO_PIN_0|GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3)
// Plain inputs: PA0 (pu), PA5 (pu/pd), PB13 (pu), PC4 (pu), PD4 (pu), PD11 (pu), PG11 (pu); PC5 analog

// ---- LEDs (identified by blinking 2026-09-18)
#define LED_GREEN_GPIO          GPIOD
#define LED_GREEN_PIN           GPIO_PIN_5     // LED2, green, beside the MCU
// PA4 resets the board when pulsed at 4 Hz: treated as a power-rail enable, driven high once at boot.
#define PWR_EN_GPIO             GPIOA
#define PWR_EN_PIN              GPIO_PIN_4

// ---- Push-pull outputs configured by the stock firmware (LEDs, panel enable/reset, power switches among them)
// PA4, PA8, PA15, PC6, PC7, PC8, PC12, PC13, PD2, PD3, PD5, PD12, PD13, PE4
#define OUT_CANDIDATES \
  { GPIOA, GPIO_PIN_4, "PA4" }, { GPIOA, GPIO_PIN_8, "PA8" }, { GPIOA, GPIO_PIN_15, "PA15" }, \
  { GPIOC, GPIO_PIN_6, "PC6" }, { GPIOC, GPIO_PIN_7, "PC7" }, { GPIOC, GPIO_PIN_8, "PC8" }, \
  { GPIOC, GPIO_PIN_12, "PC12" }, { GPIOC, GPIO_PIN_13, "PC13" }, { GPIOD, GPIO_PIN_2, "PD2" }, \
  { GPIOD, GPIO_PIN_3, "PD3" }, { GPIOD, GPIO_PIN_5, "PD5" }, { GPIOD, GPIO_PIN_12, "PD12" }, \
  { GPIOD, GPIO_PIN_13, "PD13" }, { GPIOE, GPIO_PIN_4, "PE4" }
