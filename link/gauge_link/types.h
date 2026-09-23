// Types used in function signatures: in a header so the Arduino builder's generated prototypes can see them.
#pragma once
#include <stdint.h>
enum Owner : uint8_t { OWN_NONE, OWN_USB, OWN_TCP, OWN_JOB, OWN_BLE };
enum JobKind : uint8_t { JOB_UPDATE, JOB_BOOTLOADER, JOB_RESET, JOB_IDENTIFY };
struct Stored { bool present; uint32_t size, crc; int code; char version[16]; };
