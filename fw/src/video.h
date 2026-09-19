// Video for the DiaGauge FX: hardware JPEG decode of frames arriving over USB/serial (video streaming, second monitor)
// or read from MJPEG AVI files on the microSD, double-buffered page flips on the LTDC.
#pragma once
#include "board.h"
#include <stddef.h>

void     video_init(void);
int      video_show_jpeg(const uint8_t *jpg, uint32_t len, char *err, size_t n);   // decode + flip; 0 = ok
int      video_play(const char *path, char *err, size_t n);                        // MJPEG AVI on the card
void     video_stop(void);
int      video_playing(void);
void     video_tick(void);                                                         // advances playback (main loop)
void     video_leave(void);                                                        // stop and show the UI buffer again
uint32_t video_frames(void);
uint32_t video_fps10(void);                                                        // frames per second x 10
const char *video_status(void);
void     video_set_dma2d(int on);                                                  // (experimental, off) DMA2D YCbCr input
void     video_set_fast(int on);                                                   // fast 4:2:0 converter (default) or jpeg_utils
void     video_set_dma(int on);                                                    // DMA-fed codec with double-buffered rows (default) or polled
