/* Wii U Native for Linux - the bottom-screen link.
 *
 * wiiu-run (the game) and wiiu-bottom (the window on the AYN Thor's bottom screen) share one file in $XDG_RUNTIME_DIR.
 * The game writes each GamePad frame's pixels into it, the bottom window shows them and writes the fingers back, in the
 * frame's own pixels.  Two processes are needed because in ArmadaOS's Game Mode the bottom screen is its own gamescope with
 * its own Xwayland display, reached only through armada-run-bottom.  (The same scheme as the Peanuts Native port's companion.)
 *
 * SPDX-License-Identifier: MPL-2.0
 */
#pragma once
#include <stdint.h>

#define WNB_MAGIC   0x31424E57u  /* "WNB1" */
#define WNB_VERSION 2u
#define WNB_MAX_W   2048
#define WNB_MAX_H   2048
#define WNB_BUF_BYTES ((uint64_t)WNB_MAX_W * WNB_MAX_H * 4u)
#define WNB_TOUCH_RING 128
#define WNB_PIXELS_OFF 8192u
#define WNB_MAP_BYTES (WNB_PIXELS_OFF + 2u * WNB_BUF_BYTES)

#define WNB_EXIT_NO_SCREEN 3   /* no second screen here */

typedef struct {
    int32_t id;
    float x, y;      /* frame pixels */
    int32_t down;    /* 1 down/move, 0 up */
} wnb_touch;

typedef struct {
    uint32_t magic, version;
    uint32_t host_pid;          /* game */
    uint32_t helper_pid;        /* bottom window (helper) */
    uint32_t panel_w, panel_h;  /* bottom window size in pixels (helper) */
    uint32_t helper_ready;      /* helper: window is up; bumped on every (re)creation */
    uint32_t quit;              /* game: the helper should close */
    uint64_t frame_seq;         /* game: pixels of frame N are in buffer N & 1 */
    uint32_t frame_w, frame_h;  /* game: size of the newest frame */
    uint32_t frame_bgra;        /* game: 1 when the pixels are B,G,R,A (else R,G,B,A) */
    uint32_t touch_head;        /* helper: number of touches ever written */
    uint32_t shown_frames;      /* helper: frames shown (for the log) */
    char     where[64];         /* helper: "x11 :1 (Game Mode)" etc., for the log */
    wnb_touch touch[WNB_TOUCH_RING];
    uint32_t fill;              /* game: 1 = the picture stretched over the whole bottom screen (no black bars) */
} wnb_header;

#ifdef __cplusplus
static_assert(sizeof(wnb_header) <= WNB_PIXELS_OFF, "header too big");
#else
_Static_assert(sizeof(wnb_header) <= WNB_PIXELS_OFF, "header too big");
#endif

#define WNB_LOAD32(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define WNB_STORE32(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define WNB_LOAD64(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define WNB_STORE64(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

static inline uint8_t *wnb_pixels(void *map, uint64_t seq) {
    return (uint8_t *)map + WNB_PIXELS_OFF + (seq & 1u) * WNB_BUF_BYTES;
}
