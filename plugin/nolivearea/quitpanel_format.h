#pragma once
#include <stdint.h>

/* ux0:data/NoLiveArea/quitpanel.bin: the "quit the game?" panel, drawn by VitaXMB (src/ui/quitpanel.h) in its own language and
 * fonts and shown by the NoLiveArea plugin (quitpanel.h), which has neither. After the header come two pictures of QP_W x QP_H
 * brightness bytes, first with the cursor on No, then with it on Yes. They cover the middle rows of the screen, from QP_Y down. */
#define QP_MAGIC 0x31505156u            /* "VQP1" */
#define QP_W 960
#define QP_H 240
#define QP_Y 152
#define QP_SCREEN_H 544
#define QP_DIM_BAND 224                 /* how opaque the black behind the panel is, of 255 */
#define QP_DIM_REST 128                 /* and over the rest of the paused game */

typedef struct {
	uint32_t magic;
	uint32_t key;                       /* what it was drawn from (language, buttons, fonts): VitaXMB draws it again when this changes */
	uint32_t confirm_circle;            /* Circle confirms and Cross goes back */
	uint32_t reserved;
} QpHeader;
#define QP_FILE_SIZE (sizeof(QpHeader) + 2 * QP_W * QP_H)

/* One brightness byte as an A8B8G8R8 pixel over the black band: what is drawn stays solid, the black lets the game through. */
static inline uint32_t qp_pixel(unsigned v)
{
	unsigned a = v > QP_DIM_BAND ? v : QP_DIM_BAND;
	return a << 24 | v << 16 | v << 8 | v;
}
