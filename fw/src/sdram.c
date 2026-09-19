// SDRAM bring-up for the DiaGauge FX: ISSI IS42S32800J (8M x 32) on FMC bank 1, settings from the stock firmware.
#include "board.h"

static SDRAM_HandleTypeDef hsdram;

static void fmc_gpio(GPIO_TypeDef *port, uint32_t pins) {
  GPIO_InitTypeDef g = {0};
  g.Pin = pins; g.Mode = GPIO_MODE_AF_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_VERY_HIGH; g.Alternate = GPIO_AF12_FMC;
  HAL_GPIO_Init(port, &g);
}

int sdram_init(void) {
  __HAL_RCC_GPIOD_CLK_ENABLE(); __HAL_RCC_GPIOE_CLK_ENABLE(); __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE(); __HAL_RCC_GPIOH_CLK_ENABLE(); __HAL_RCC_GPIOI_CLK_ENABLE();
  __HAL_RCC_FMC_CLK_ENABLE();
  fmc_gpio(GPIOD, FMC_PINS_D); fmc_gpio(GPIOE, FMC_PINS_E); fmc_gpio(GPIOF, FMC_PINS_F);
  fmc_gpio(GPIOG, FMC_PINS_G); fmc_gpio(GPIOH, FMC_PINS_H); fmc_gpio(GPIOI, FMC_PINS_I);

  FMC_SDRAM_TimingTypeDef t = {0};
  hsdram.Instance = FMC_SDRAM_DEVICE;
  hsdram.Init.SDBank             = FMC_SDRAM_BANK1;
  hsdram.Init.ColumnBitsNumber   = FMC_SDRAM_COLUMN_BITS_NUM_9;
  hsdram.Init.RowBitsNumber      = FMC_SDRAM_ROW_BITS_NUM_12;
  hsdram.Init.MemoryDataWidth    = FMC_SDRAM_MEM_BUS_WIDTH_32;
  hsdram.Init.InternalBankNumber = FMC_SDRAM_INTERN_BANKS_NUM_4;
  hsdram.Init.CASLatency         = FMC_SDRAM_CAS_LATENCY_3;
  hsdram.Init.WriteProtection    = FMC_SDRAM_WRITE_PROTECTION_DISABLE;
  hsdram.Init.SDClockPeriod      = FMC_SDRAM_CLOCK_PERIOD_2;     // 100 MHz at HCLK 200 MHz
  hsdram.Init.ReadBurst          = FMC_SDRAM_RBURST_ENABLE;
  hsdram.Init.ReadPipeDelay      = FMC_SDRAM_RPIPE_DELAY_0;
  // -6 speed grade at 100 MHz (10 ns): tMRD 2, tXSR 70ns->7, tRAS 42ns->5(4), tRC 70ns->7, tWR 2, tRP 20ns->2, tRCD 20ns->2
  t.LoadToActiveDelay    = 2;
  t.ExitSelfRefreshDelay = 7;
  t.SelfRefreshTime      = 4;
  t.RowCycleDelay        = 7;
  t.WriteRecoveryTime    = 2;
  t.RPDelay              = 2;
  t.RCDDelay             = 2;
  if (HAL_SDRAM_Init(&hsdram, &t) != HAL_OK) return -1;

  FMC_SDRAM_CommandTypeDef cmd = {0};
  cmd.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
  cmd.CommandMode = FMC_SDRAM_CMD_CLK_ENABLE; cmd.AutoRefreshNumber = 1; cmd.ModeRegisterDefinition = 0;
  HAL_SDRAM_SendCommand(&hsdram, &cmd, 1000);
  HAL_Delay(1);
  cmd.CommandMode = FMC_SDRAM_CMD_PALL;
  HAL_SDRAM_SendCommand(&hsdram, &cmd, 1000);
  cmd.CommandMode = FMC_SDRAM_CMD_AUTOREFRESH_MODE; cmd.AutoRefreshNumber = 8;
  HAL_SDRAM_SendCommand(&hsdram, &cmd, 1000);
  cmd.CommandMode = FMC_SDRAM_CMD_LOAD_MODE; cmd.AutoRefreshNumber = 1;
  cmd.ModeRegisterDefinition = (0u << 0) /*burst len 1*/ | (0u << 3) /*sequential*/ | (3u << 4) /*CAS 3*/ | (0u << 7) | (1u << 9) /*single write*/;
  HAL_SDRAM_SendCommand(&hsdram, &cmd, 1000);
  // refresh: 64 ms / 4096 rows at 100 MHz = 1562 cycles, minus margin
  HAL_SDRAM_ProgramRefreshRate(&hsdram, 1542);
  return 0;
}

// Returns number of failing words; fills stats. Tests the whole 32 MB with two patterns plus an address pattern.
uint32_t sdram_test(uint32_t *ms_write, uint32_t *ms_read) {
  volatile uint32_t *m = (volatile uint32_t *)SDRAM_BASE;
  const uint32_t n = SDRAM_SIZE / 4;
  uint32_t bad = 0, t0, t1;
  t0 = HAL_GetTick();
  for (uint32_t i = 0; i < n; i++) m[i] = i * 2654435761u;
  t1 = HAL_GetTick(); *ms_write = t1 - t0;
  for (uint32_t i = 0; i < n; i++) if (m[i] != i * 2654435761u) { if (++bad > 1000) break; }
  *ms_read = HAL_GetTick() - t1;
  for (uint32_t i = 0; i < n; i += 1) m[i] = (i & 1) ? 0xAAAAAAAAu : 0x55555555u;
  for (uint32_t i = 0; i < n; i += 1) if (m[i] != ((i & 1) ? 0xAAAAAAAAu : 0x55555555u)) { if (++bad > 1000) break; }
  return bad;
}
