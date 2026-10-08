// CAN1 (PA11 RX / PA12 TX, AF9) for the DiaGauge FX. Listen-only by default so it can sit on a live vehicle bus safely.
#pragma once
#include "board.h"
#include <stddef.h>

typedef struct { uint32_t id; uint8_t ext, len, data[8]; uint32_t tick; } can_frame_t;

int  can_init(uint32_t kbps, int normal_mode);   // 0 = ok; normal_mode 0 = silent (listen-only)
void can_stop(void);
int  can_up(void);
int  can_send(uint32_t id, int ext, const uint8_t *data, uint8_t len);
uint32_t can_rx_count(void);
uint32_t can_rx_rate(void);                       // frames in the last second
uint32_t can_err_count(void);
uint32_t can_bitrate(void);
int  can_is_silent(void);
int  can_last(int back, can_frame_t *out);        // back = 0 newest .. 15 oldest; 0 = ok
uint32_t can_rx_seq(void);                        // total frames ever received (monotonic producer sequence)
int  can_at(uint32_t seq, can_frame_t *out);      // the frame at an absolute sequence, if still in the 16-deep ring; -1 if gone/not yet
void can_reset_stats(void);
void can_frame_text(const can_frame_t *f, char *out, size_t n);

// Listen-only bus detection: tries each bitrate silently on whatever pins we are wired to, keeps the one that carries
// clean traffic, then samples the ids heard. Never transmits. CAN is left up listen-only at the detected rate.
typedef struct { uint32_t kbps, frames, errs, fps; uint32_t ids[12]; int nids; } can_detect_t;
int  can_autodetect(can_detect_t *out, uint32_t window_ms);   // 0 = found, -1 = nothing heard at any rate
