// SPDX-License-Identifier: GPL-2.0
/*
 * DEC VCB02 (QDSS), the colour display of the VAXstation II/GPX: 1024 by 864
 * dots with 4 or 8 planes on the Q22-bus.
 *
 * The processor sees no pixels. A window of 64 KB on the bus has the registers
 * of a drawing engine, one address generator ("Adder") and a chip for each
 * plane ("Viper"); a gate array that does DMA; a serial chip with the keyboard
 * and the mouse; and the colour maps. So the picture is kept in memory, and
 * what changes in it goes to the engine by DMA, a byte for each pixel.
 *
 * With 4 planes, programs still get a palette of 256 colours. The card then
 * has 16 fixed ones, and each pixel becomes the nearest of those.
 *
 * The engine works while the processor goes on. Its registers must not be
 * written before it has finished with them, which is what most of the waiting
 * here is for. Simulated cards may be ready at once, so that a missing wait
 * does no harm there.
 *
 * Reference: VCB02 Video Subsystem Technical Manual, EK-104AA-TM. Values for
 * the monitor's timing, and what the manual leaves open, are as in NetBSD's
 * driver, qd.
 */
#include <linux/circ_buf.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include <linux/wait.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_color_mgmt.h>
#include <drm/drm_connector.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_encoder.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_format_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_rect.h>

#include <asm/qbus.h>

#define WIDTH		1024
#define HEIGHT		864
#define BITMAP_ROWS	2048		/* the engine's memory is taller */
#define MAP_SIZE	256

/* The CSR in the I/O page: written, the window's place in units of 64 KB */
#define CSR_4_PLANES	0x0040

#define WINDOW_SIZE	0x10000
#define WINDOW_LAST	0x3E0000	/* above are the bus's I/O page and VCB01s */
#define WINDOW_FIRST	0x200000

/* In the window */
#define ENGINE		0xC000
#define DGA		0xC200
#define DUART		0xC400
#define MEMORY_CSR	0xC800
#define RED		0xCA00
#define BLUE		0xCC00
#define GREEN		0xCE00

#define MEMORY_SYNC	0x0008		/* the others light the diagnostic LEDs */
#define MEMORY_UNBLANK	0x0020

/* The Adder's registers, by number */
#define ADD_REQUEST	0x01		/* what may ask for DMA, as in ADD_STATUS */
#define ADD_INTERRUPT	0x02
#define ADD_STATUS	0x03
#define ADD_DATA	0x07
#define ADD_COMMAND	0x08
#define ADD_MODE	0x09
#define ADD_SCROLL_XMIN	0x0E
#define ADD_SCROLL_XMAX	0x0F
#define ADD_SCROLL_YMIN	0x10
#define ADD_SCROLL_YMAX	0x11
#define ADD_PAUSE	0x12
#define ADD_Y_OFFSET	0x13
#define ADD_X_INDEX	0x15		/* pending, new and old, for X and Y */
#define ADD_CLIP_XMIN	0x1B
#define ADD_CLIP_XMAX	0x1C
#define ADD_CLIP_YMIN	0x1D
#define ADD_CLIP_YMAX	0x1E
#define ADD_SRC1_DX	0x20
#define ADD_SRC1_DY	0x21
#define ADD_SRC1_X	0x22
#define ADD_SRC1_Y	0x23
#define ADD_DST_X	0x24
#define ADD_DST_Y	0x25
#define ADD_FAST_DX	0x26
#define ADD_FAST_DY	0x27
#define ADD_SLOW_DX	0x28
#define ADD_SLOW_DY	0x29
#define ADD_FAST_SCALE	0x2A
#define ADD_SLOW_SCALE	0x2B
#define ADD_SRC2_X	0x2C
#define ADD_SRC2_Y	0x2D
#define ADD_SRC2_SIZE	0x2E
#define ADD_ERROR_1	0x2F
#define ADD_ERROR_2	0x30
#define ADD_Y_COUNT_0	0x31
#define ADD_Y_COUNT_1	0x32
#define ADD_Y_COUNT_2	0x33
#define ADD_Y_COUNT_3	0x34
#define ADD_X_CONFIG	0x35
#define ADD_X_LIMIT	0x36
#define ADD_Y_LIMIT	0x37
#define ADD_X_COUNT_0	0x38
#define ADD_SYNC_PHASE	0x3F

#define ST_RASTER_DONE	0x0008
#define ST_ADDRESS_DONE	0x0010
#define ST_TX_READY	0x0040
#define ST_VSYNC	0x2000		/* stays until a 0 is written to it */
#define ST_IDLE		(ST_RASTER_DONE | ST_ADDRESS_DONE)

#define CMD_CANCEL	0x0000
#define CMD_CHIP	0x0100		/* load a Viper's register, below */
#define CMD_RASTER	0x02C0
#define CMD_PIXELS_IN	0x07A0		/* a word for each; logic function 3 */
#define CMD_DST		0x0400
#define CMD_SRC1	0x0800
#define CMD_BANK_B	0x0004
#define MODE_WRITE	0x0080
#define UNITY		0x1FFF
#define SCALE_MOST	8		/* times larger; the engine could do more */

/* Vipers: their registers, and one value or a bit for each plane (Z) */
#define VIP_SCROLL_CS	0x40
#define VIP_UPDATE_CS	0x60
#define VIP_RESOLUTION	0x80
#define VIP_BUS_WIDTH	0x81
#define VIP_SCROLL	0x82
#define VIP_PLANE	0x83
#define VIP_FUNCTION_1	0x84
#define VIP_FUNCTION_3	0x86
#define VIP_MASK_1	0x88
#define VIP_SOURCE	0x8A
#define VIP_FILL	0x8B
#define VIP_LEFT_MASK	0x8C
#define VIP_RIGHT_MASK	0x8D
#define VIP_OPERANDS	0x90		/* banks A and B, of source 1, 2 and destination */
#define VIP_SRC1_B	0x94
#define VIP_Z_BACK	0xAC
#define VIP_Z_FORE	0xA4

#define FN_SOURCE	0x00CA		/* full resolution, unmasked, the source */
#define SCROLL_ENABLE	0x0060

/* The gate array */
#define DGA_CSR		0x00
#define DGA_ADDR_LO	0x02
#define DGA_ADDR_HI	0x04
#define DGA_COUNT_LO	0x06
#define DGA_COUNT_HI	0x08		/* starts the transfer */
#define DGA_VECTOR	0x10

#define DGA_DMA_IE	0x0002
#define DGA_IE		0x0004
#define DGA_BUS_ERROR	0x0020
#define DGA_PARITY	0x0040
#define DGA_ERROR	0x0080		/* write 1 to clear */
#define DGA_BYTES	0x0100
#define DGA_TO_SCREEN	0x0600
#define DGA_WHEN_EMPTY	0x4000		/* done is when the engine has it all */
#define DGA_DONE	0x8000

/* The serial chip, an SCN2681. Channel B has the same registers 8 further. */
#define DU_MODE		0x00
#define DU_STATUS	0x02
#define DU_CLOCK	0x02
#define DU_COMMAND	0x04
#define DU_DATA		0x06
#define DU_AUX		0x08
#define DU_IRQ		0x0A		/* what wants to interrupt; what may */
#define DU_CHANNEL	0x10

#define DU_RX_ENABLE	0x01
#define DU_TX_ENABLE	0x04
#define DU_RESET_MODE	0x10
#define DU_RESET_RX	0x20
#define DU_RESET_TX	0x30
#define DU_RESET_ERROR	0x40
#define DU_RESET_BREAK	0x50

#define DU_RX_READY	0x01
#define DU_TX_READY	0x04
#define DU_PARITY	0x20
#define DU_FRAMING	0x40
#define DU_BREAK	0x80

#define DU_IRQ_TX(c)	(0x01 << (c) * 4)
#define DU_IRQ_RX(c)	(0x02 << (c) * 4)
#define DU_4800_BAUD	0x99

#define PORTS		2
#define KEYBOARD	0
#define MOUSE		1
#define TX_SIZE		64		/* a power of two */

/* One transfer; a whole screen is 14 of these. */
#define BUFFER_SIZE	SZ_64K

#define WAIT_US		500000		/* no command takes that long */

struct vcb02;

struct vcb02_port {
	struct vcb02	*card;
	struct serio	*serio;
	bool		open;
	u8		tx[TX_SIZE];
	struct circ_buf	queue;
};

struct vcb02 {
	struct drm_device	drm;
	struct qbus_device	*qdev;
	void __iomem		*window;
	u32			window_at;	/* on the bus */
	unsigned int		planes;
	bool			broken;		/* the engine does not answer */

	struct drm_plane	primary;
	struct drm_crtc		crtc;
	struct drm_encoder	encoder;
	struct drm_connector	connector;

	void			*buffer;
	dma_addr_t		buffer_at;
	wait_queue_head_t	dma_wait;

	const struct drm_format_info *colours_for;
	u32			colours[MAP_SIZE];	/* the palette, 0xRRGGBB */
	u8			nearest[MAP_SIZE];	/* with 4 planes */

	spinlock_t		serial_lock;	/* the serial chip, and: */
	u8			serial_irqs;
	struct vcb02_port	ports[PORTS];
};

#define to_vcb02(d) container_of(d, struct vcb02, drm)

/* ---- registers ---- */

static u16 engine_read(struct vcb02 *v, unsigned int reg)
{
	return readw(v->window + ENGINE + 2 * reg);
}

static void engine_write(struct vcb02 *v, unsigned int reg, u16 val)
{
	writew(val, v->window + ENGINE + 2 * reg);
}

static u16 dga_read(struct vcb02 *v, unsigned int reg)
{
	return readw(v->window + DGA + reg);
}

static void dga_write(struct vcb02 *v, unsigned int reg, u16 val)
{
	writew(val, v->window + DGA + reg);
}

/* Until all of these status bits are on. Only where it is allowed to sleep. */
static int engine_wait(struct vcb02 *v, u16 bits)
{
	u16 status = engine_read(v, ADD_STATUS);
	int err;

	if ((status & bits) == bits)
		return 0;
	if (v->broken)
		return -EIO;
	err = readw_poll_timeout(v->window + ENGINE + 2 * ADD_STATUS, status,
				 (status & bits) == bits, 20, WAIT_US);
	if (err) {
		drm_err(&v->drm, "drawing engine hangs, status %04x, waiting for %04x\n",
			status, bits);
		engine_write(v, ADD_COMMAND, CMD_CANCEL);
		v->broken = true;
	}
	return err;
}

/* The start of the next vertical retrace. False if there is none. */
static bool wait_vsync(struct vcb02 *v)
{
	u16 status;

	engine_write(v, ADD_STATUS, (u16)~ST_VSYNC);
	return !readw_poll_timeout(v->window + ENGINE + 2 * ADD_STATUS, status,
				   status & ST_VSYNC, 100, 50000);
}

/* Loads a register of those Vipers that are selected. */
static void viper_write(struct vcb02 *v, unsigned int reg, u16 val)
{
	if (engine_wait(v, ST_ADDRESS_DONE | ST_TX_READY))
		return;
	engine_write(v, ADD_DATA, val);
	engine_write(v, ADD_COMMAND, CMD_CHIP | reg);
}

/* ---- drawing ---- */

static void set_rectangle(struct vcb02 *v, unsigned int x, unsigned int y,
			  unsigned int width, unsigned int height)
{
	engine_write(v, ADD_MODE, MODE_WRITE);
	engine_write(v, ADD_ERROR_1, 0);
	engine_write(v, ADD_ERROR_2, 0);
	engine_write(v, ADD_DST_X, x);
	engine_write(v, ADD_DST_Y, y);
	engine_write(v, ADD_FAST_DX, width);
	engine_write(v, ADD_FAST_DY, 0);
	engine_write(v, ADD_SLOW_DX, 0);
	engine_write(v, ADD_SLOW_DY, height);
}

/*
 * What the Vipers do with a pixel from the processor. Some versions of the
 * chip take it as the foreground colour, others as the source, which selects
 * the foreground or the background. With these it comes out right in both, but
 * the first kind has another foreground colour after each transfer.
 */
static void set_colours_for_pixels(struct vcb02 *v)
{
	viper_write(v, VIP_SOURCE, 0xFFFF);
	viper_write(v, VIP_MASK_1, 0xFFFF);
	viper_write(v, VIP_Z_FORE, 0xFF);
	viper_write(v, VIP_Z_BACK, 0);
}

static int clear_rows(struct vcb02 *v, unsigned int rows)
{
	viper_write(v, VIP_SOURCE, 0xFFFF);
	viper_write(v, VIP_MASK_1, 0xFFFF);
	viper_write(v, VIP_Z_FORE, 0);
	viper_write(v, VIP_Z_BACK, 0);
	if (engine_wait(v, ST_IDLE))
		return -EIO;
	set_rectangle(v, 0, 0, WIDTH, rows);
	engine_write(v, ADD_COMMAND, CMD_RASTER | CMD_DST | CMD_BANK_B);
	return engine_wait(v, ST_IDLE);
}

/*
 * How far the engine goes in the source for each dot, in parts of 8192, less
 * one. Rounded up, so that three times is three dots for each and not four.
 */
static u16 scale_for(unsigned int from, unsigned int to)
{
	return DIV_ROUND_UP(from * (UNITY + 1), to) - 1;
}

/* Copies the picture that is below the screen to its place there, larger. */
static int enlarge(struct vcb02 *v, unsigned int width, unsigned int height,
		   const struct drm_rect *to)
{
	int err;

	viper_write(v, VIP_MASK_1, 0xFFFF);
	viper_write(v, VIP_Z_FORE, 0xFF);
	viper_write(v, VIP_Z_BACK, 0);
	if (engine_wait(v, ST_IDLE))
		return -EIO;
	set_rectangle(v, to->x1, to->y1, drm_rect_width(to), drm_rect_height(to));
	engine_write(v, ADD_SRC1_X, 0);
	engine_write(v, ADD_SRC1_Y, HEIGHT);
	engine_write(v, ADD_SRC1_DX, width);
	engine_write(v, ADD_SRC1_DY, height);
	engine_write(v, ADD_FAST_SCALE, scale_for(width, drm_rect_width(to)));
	engine_write(v, ADD_SLOW_SCALE, scale_for(height, drm_rect_height(to)));
	engine_write(v, ADD_COMMAND, CMD_RASTER | CMD_SRC1 | CMD_DST | CMD_BANK_B);
	err = engine_wait(v, ST_IDLE);
	engine_write(v, ADD_FAST_SCALE, UNITY);
	engine_write(v, ADD_SLOW_SCALE, UNITY);
	return err;
}

/* Ends a transfer, and clears its errors. */
static void dma_stop(struct vcb02 *v)
{
	dga_write(v, DGA_CSR, DGA_IE);
	dga_write(v, DGA_CSR, DGA_IE | DGA_ERROR);
}

/* Sends the first width * height bytes of the buffer to the screen. */
static int send_pixels(struct vcb02 *v, unsigned int x, unsigned int y,
		       unsigned int width, unsigned int height)
{
	u32 count = width * height;
	bool in_time;
	u16 csr;

	set_colours_for_pixels(v);
	if (engine_wait(v, ST_IDLE))
		return -EIO;
	set_rectangle(v, x, y, width, height);
	engine_write(v, ADD_COMMAND, CMD_PIXELS_IN);

	/*
	 * Turning on the interrupt can cause one, before there is anything to
	 * move. So it only says that it is time to look.
	 */
	dga_write(v, DGA_CSR, DGA_IE | DGA_TO_SCREEN | DGA_BYTES |
			      DGA_WHEN_EMPTY | DGA_DMA_IE);
	dga_write(v, DGA_ADDR_LO, lower_16_bits(v->buffer_at));
	dga_write(v, DGA_ADDR_HI, upper_16_bits(v->buffer_at));
	dma_wmb();
	dga_write(v, DGA_COUNT_LO, lower_16_bits(count));
	dga_write(v, DGA_COUNT_HI, upper_16_bits(count));

	in_time = wait_event_timeout(v->dma_wait,
				     (csr = dga_read(v, DGA_CSR)) &
				     (DGA_DONE | DGA_ERROR), HZ);
	dma_stop(v);
	if (!in_time || csr & DGA_ERROR) {
		drm_err_ratelimited(&v->drm, "DMA %s, CSR %04x\n",
				    !in_time ? "does not end" :
				    csr & DGA_PARITY ? "parity error" :
				    csr & DGA_BUS_ERROR ? "bus error" : "error",
				    csr);
		engine_write(v, ADD_COMMAND, CMD_CANCEL);
		return -EIO;
	}
	return engine_wait(v, ST_IDLE);
}

static irqreturn_t dma_interrupt(int irq, void *data)
{
	struct vcb02 *v = data;

	wake_up(&v->dma_wait);
	return IRQ_HANDLED;
}

/* Sends a part of the picture that is in memory, in pieces. */
/* Sends a part of the picture, whose first dot belongs at x, y. */
static void send_rectangle(struct vcb02 *v, struct drm_plane_state *state,
			   struct drm_rect *clip, unsigned int x, unsigned int y)
{
	struct drm_shadow_plane_state *shadow = to_drm_shadow_plane_state(state);
	const struct drm_framebuffer *fb = state->fb;
	unsigned int width = drm_rect_width(clip);
	unsigned int most = BUFFER_SIZE / width;
	struct drm_rect part = *clip;

	for (part.y1 = clip->y1; part.y1 < clip->y2; part.y1 = part.y2) {
		struct iosys_map to = IOSYS_MAP_INIT_VADDR(v->buffer);
		unsigned int height, i;

		part.y2 = min_t(int, part.y1 + most, clip->y2);
		height = drm_rect_height(&part);
		if (fb->format->format == DRM_FORMAT_C8)
			drm_fb_memcpy(&to, &width, shadow->data, fb, &part);
		else
			drm_fb_xrgb8888_to_rgb332(&to, &width, shadow->data, fb,
						  &part, &shadow->fmtcnv_state);
		if (v->planes < 8) {
			u8 *p = v->buffer;

			for (i = 0; i < width * height; i++)
				p[i] = v->nearest[p[i]];
		}
		if (send_pixels(v, part.x1 - (state->src.x1 >> 16) + x,
				part.y1 - (state->src.y1 >> 16) + y,
				width, height))
			return;
	}
}

/* ---- colours ---- */

/* What a card with 4 planes has: the colours of a text console */
static const u32 fixed_colours[16] = {
	0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
	0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

static u8 nearest_colour(u32 colour)
{
	unsigned int i, best = 0, least = UINT_MAX;

	for (i = 0; i < ARRAY_SIZE(fixed_colours); i++) {
		int r = (int)(colour >> 16 & 255) - (int)(fixed_colours[i] >> 16 & 255);
		int g = (int)(colour >> 8 & 255) - (int)(fixed_colours[i] >> 8 & 255);
		int b = (int)(colour & 255) - (int)(fixed_colours[i] & 255);
		unsigned int distance = 3 * r * r + 6 * g * g + b * b;

		if (distance < least) {
			least = distance;
			best = i;
		}
	}
	return best;
}

static void keep_colour(struct drm_crtc *crtc, unsigned int index, u16 red,
			u16 green, u16 blue)
{
	to_vcb02(crtc->dev)->colours[index] = (red >> 8) << 16 | (green >> 8) << 8 |
					       blue >> 8;
}

static void load_colours(struct vcb02 *v, const u32 *colours, unsigned int count)
{
	unsigned int i;

	/* The screen shows dots where the maps are written while it is drawn. */
	wait_vsync(v);
	for (i = 0; i < count; i++) {
		writew(colours[i] >> 16 & 255, v->window + RED + 2 * i);
		writew(colours[i] >> 8 & 255, v->window + GREEN + 2 * i);
		writew(colours[i] & 255, v->window + BLUE + 2 * i);
	}
}

static void update_colours(struct vcb02 *v, struct drm_crtc_state *state,
			   const struct drm_format_info *format)
{
	struct drm_crtc *crtc = &v->crtc;
	unsigned int i;

	if (format->format != DRM_FORMAT_C8)
		drm_crtc_fill_palette_332(crtc, keep_colour);
	else if (state->gamma_lut)
		drm_crtc_load_palette_8(crtc, state->gamma_lut->data, keep_colour);
	else
		drm_crtc_fill_palette_8(crtc, keep_colour);
	v->colours_for = format;

	if (v->planes < 8) {
		for (i = 0; i < MAP_SIZE; i++)
			v->nearest[i] = nearest_colour(v->colours[i]);
	} else {
		load_colours(v, v->colours, MAP_SIZE);
	}
}

/* ---- the display ---- */

static const u32 formats[] = {
	DRM_FORMAT_C8,
	DRM_FORMAT_XRGB8888,
};

static const u64 modifiers[] = {
	DRM_FORMAT_MOD_LINEAR,
	DRM_FORMAT_MOD_INVALID
};

static const struct drm_display_mode the_mode = {
	DRM_MODE_INIT(60, WIDTH, HEIGHT, 0, 0)
};

static bool is_scaled(const struct drm_plane_state *state)
{
	return drm_rect_width(&state->src) >> 16 != drm_rect_width(&state->dst) ||
	       drm_rect_height(&state->src) >> 16 != drm_rect_height(&state->dst);
}

static int primary_check(struct drm_plane *plane, struct drm_atomic_state *state)
{
	struct drm_plane_state *new = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state = NULL;
	int err;

	if (new->crtc)
		crtc_state = drm_atomic_get_new_crtc_state(state, new->crtc);
	err = drm_atomic_helper_check_plane_state(new, crtc_state,
						  DRM_PLANE_NO_SCALING / SCALE_MOST,
						  DRM_PLANE_NO_SCALING,
						  true, false);
	if (err || !new->visible)
		return err;
	if ((new->src.x1 | new->src.y1 | new->src.x2 | new->src.y2) & 0xFFFF)
		return -EINVAL;
	/* The engine enlarges it from below the screen. */
	if (is_scaled(new) &&
	    drm_rect_height(&new->src) >> 16 > BITMAP_ROWS - HEIGHT)
		return -EINVAL;
	return 0;
}

static void primary_update(struct drm_plane *plane, struct drm_atomic_state *state)
{
	struct vcb02 *v = to_vcb02(plane->dev);
	struct drm_plane_state *old = drm_atomic_get_old_plane_state(state, plane);
	struct drm_plane_state *new = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state;
	struct drm_atomic_helper_damage_iter iter;
	struct drm_rect damage, src;
	bool scaled, changed = false, all = false;
	unsigned int x, y;
	int idx;

	if (!new->fb || !new->visible || !drm_dev_enter(plane->dev, &idx))
		return;

	crtc_state = drm_atomic_get_new_crtc_state(state, new->crtc);
	if (crtc_state->color_mgmt_changed || v->colours_for != new->fb->format) {
		update_colours(v, crtc_state, new->fb->format);
		/* the pixels on the screen are of the old colours */
		all = v->planes < 8 || !old->fb || old->fb->format != new->fb->format;
	}

	/*
	 * Around a smaller picture everything has the colour 0, which is black
	 * in most palettes.
	 */
	if (!old->fb || !old->visible || !drm_rect_equals(&old->dst, &new->dst)) {
		all = true;
		if (drm_rect_width(&new->dst) < WIDTH ||
		    drm_rect_height(&new->dst) < HEIGHT)
			clear_rows(v, HEIGHT);
	}

	drm_rect_fp_to_int(&src, &new->src);
	scaled = is_scaled(new);
	x = scaled ? 0 : new->dst.x1;
	y = scaled ? HEIGHT : new->dst.y1;
	if (all) {
		send_rectangle(v, new, &src, x, y);
		changed = true;
	} else {
		drm_atomic_helper_damage_iter_init(&iter, old, new);
		drm_atomic_for_each_plane_damage(&iter, &damage) {
			send_rectangle(v, new, &damage, x, y);
			changed = true;
		}
	}
	if (scaled && changed)
		enlarge(v, drm_rect_width(&src), drm_rect_height(&src), &new->dst);
	drm_dev_exit(idx);
}

static const struct drm_plane_helper_funcs primary_helper_funcs = {
	DRM_GEM_SHADOW_PLANE_HELPER_FUNCS,
	.atomic_check	= primary_check,
	.atomic_update	= primary_update,
};

static const struct drm_plane_funcs primary_funcs = {
	.update_plane	= drm_atomic_helper_update_plane,
	.disable_plane	= drm_atomic_helper_disable_plane,
	.destroy	= drm_plane_cleanup,
	DRM_GEM_SHADOW_PLANE_FUNCS,
};

static int crtc_check(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct drm_crtc_state *new = drm_atomic_get_new_crtc_state(state, crtc);

	return new->enable ? drm_atomic_helper_check_crtc_primary_plane(new) : 0;
}

static void crtc_enable(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct vcb02 *v = to_vcb02(crtc->dev);
	int idx;

	if (!drm_dev_enter(crtc->dev, &idx))
		return;
	writew(MEMORY_SYNC | MEMORY_UNBLANK, v->window + MEMORY_CSR);
	drm_dev_exit(idx);
}

static void crtc_disable(struct drm_crtc *crtc, struct drm_atomic_state *state)
{
	struct vcb02 *v = to_vcb02(crtc->dev);
	int idx;

	if (!drm_dev_enter(crtc->dev, &idx))
		return;
	writew(MEMORY_SYNC, v->window + MEMORY_CSR);
	drm_dev_exit(idx);
}

static const struct drm_crtc_helper_funcs crtc_helper_funcs = {
	.atomic_check	= crtc_check,
	.atomic_enable	= crtc_enable,
	.atomic_disable	= crtc_disable,
};

static const struct drm_crtc_funcs crtc_funcs = {
	.reset			= drm_atomic_helper_crtc_reset,
	.destroy		= drm_crtc_cleanup,
	.set_config		= drm_atomic_helper_set_config,
	.page_flip		= drm_atomic_helper_page_flip,
	.atomic_duplicate_state	= drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state	= drm_atomic_helper_crtc_destroy_state,
};

static const struct drm_encoder_funcs encoder_funcs = {
	.destroy	= drm_encoder_cleanup,
};

static int connector_get_modes(struct drm_connector *connector)
{
	return drm_connector_helper_get_modes_fixed(connector, &the_mode);
}

static const struct drm_connector_helper_funcs connector_helper_funcs = {
	.get_modes	= connector_get_modes,
};

static const struct drm_connector_funcs connector_funcs = {
	.reset			= drm_atomic_helper_connector_reset,
	.fill_modes		= drm_helper_probe_single_connector_modes,
	.destroy		= drm_connector_cleanup,
	.atomic_duplicate_state	= drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state	= drm_atomic_helper_connector_destroy_state,
};

static enum drm_mode_status mode_valid(struct drm_device *drm,
				       const struct drm_display_mode *mode)
{
	return mode->hdisplay == WIDTH && mode->vdisplay == HEIGHT ?
	       MODE_OK : MODE_ONE_SIZE;
}

/*
 * A new palette alone brings no plane with it. The plane loads the colours,
 * so that they are there before the pixels that need them.
 */
static int check_all(struct drm_device *drm, struct drm_atomic_state *state)
{
	struct drm_crtc_state *crtc_state;
	struct drm_crtc *crtc;
	int i, err;

	for_each_new_crtc_in_state(state, crtc, crtc_state, i) {
		if (!crtc_state->color_mgmt_changed)
			continue;
		err = drm_atomic_add_affected_planes(state, crtc);
		if (err)
			return err;
	}
	return drm_atomic_helper_check(drm, state);
}

static const struct drm_mode_config_funcs mode_config_funcs = {
	.fb_create	= drm_gem_fb_create_with_dirty,
	.mode_valid	= mode_valid,
	.atomic_check	= check_all,
	.atomic_commit	= drm_atomic_helper_commit,
};

static int init_display(struct vcb02 *v)
{
	struct drm_device *drm = &v->drm;
	int err;

	err = drmm_mode_config_init(drm);
	if (err)
		return err;
	drm->mode_config.min_width = 1;
	drm->mode_config.max_width = WIDTH;
	drm->mode_config.min_height = 1;
	drm->mode_config.max_height = HEIGHT;
	drm->mode_config.preferred_depth = 8;
	drm->mode_config.funcs = &mode_config_funcs;

	err = drm_universal_plane_init(drm, &v->primary, 0, &primary_funcs,
				       formats, ARRAY_SIZE(formats), modifiers,
				       DRM_PLANE_TYPE_PRIMARY, NULL);
	if (err)
		return err;
	drm_plane_helper_add(&v->primary, &primary_helper_funcs);
	drm_plane_enable_fb_damage_clips(&v->primary);

	err = drm_crtc_init_with_planes(drm, &v->crtc, &v->primary, NULL,
					&crtc_funcs, NULL);
	if (err)
		return err;
	drm_crtc_helper_add(&v->crtc, &crtc_helper_funcs);
	err = drm_mode_crtc_set_gamma_size(&v->crtc, MAP_SIZE);
	if (err)
		return err;
	drm_crtc_enable_color_mgmt(&v->crtc, 0, false, MAP_SIZE);

	err = drm_encoder_init(drm, &v->encoder, &encoder_funcs,
			       DRM_MODE_ENCODER_DAC, NULL);
	if (err)
		return err;
	v->encoder.possible_crtcs = drm_crtc_mask(&v->crtc);

	err = drm_connector_init(drm, &v->connector, &connector_funcs,
				 DRM_MODE_CONNECTOR_VGA);
	if (err)
		return err;
	drm_connector_helper_add(&v->connector, &connector_helper_funcs);
	v->connector.status = connector_status_connected;
	err = drm_connector_attach_encoder(&v->connector, &v->encoder);
	if (err)
		return err;
	drm_mode_config_reset(drm);
	return 0;
}

/* ---- the keyboard and the mouse ---- */

static void __iomem *channel(struct vcb02 *v, unsigned int c)
{
	return v->window + DUART + c * DU_CHANNEL;
}

static void allow_serial_irqs(struct vcb02 *v, u8 mask, bool on)
{
	v->serial_irqs = on ? v->serial_irqs | mask : v->serial_irqs & ~mask;
	writew(v->serial_irqs, v->window + DUART + DU_IRQ);
}

/* Sends what is waiting, as far as the chip takes it. With the lock held. */
static void send_queued(struct vcb02 *v, unsigned int c)
{
	struct circ_buf *q = &v->ports[c].queue;

	while (q->head != q->tail &&
	       readw(channel(v, c) + DU_STATUS) & DU_TX_READY) {
		writew(q->buf[q->tail], channel(v, c) + DU_DATA);
		q->tail = (q->tail + 1) & (TX_SIZE - 1);
	}
	allow_serial_irqs(v, DU_IRQ_TX(c), q->head != q->tail);
}

static irqreturn_t serial_interrupt(int irq, void *data)
{
	struct vcb02 *v = data;
	bool any = false;
	unsigned int c, n;

	for (c = 0; c < PORTS; c++) {
		/* The chip holds three; more than that is a chip gone mad. */
		for (n = 0; n < 16; n++) {
			unsigned int flags = 0;
			struct serio *serio;
			unsigned long save;
			u16 status;
			u8 byte;

			spin_lock_irqsave(&v->serial_lock, save);
			status = readw(channel(v, c) + DU_STATUS);
			if (!(status & DU_RX_READY)) {
				send_queued(v, c);
				spin_unlock_irqrestore(&v->serial_lock, save);
				break;
			}
			byte = readw(channel(v, c) + DU_DATA);
			if (status & (DU_PARITY | DU_FRAMING | DU_BREAK)) {
				writew(DU_RESET_ERROR, channel(v, c) + DU_COMMAND);
				flags = status & DU_PARITY ? SERIO_PARITY : SERIO_FRAME;
			}
			serio = v->ports[c].open ? v->ports[c].serio : NULL;
			spin_unlock_irqrestore(&v->serial_lock, save);
			/* This may want to send something, so not with the lock. */
			if (serio)
				serio_interrupt(serio, byte, flags);
			any = true;
		}
	}
	return any ? IRQ_HANDLED : IRQ_NONE;
}

static int port_write(struct serio *serio, unsigned char byte)
{
	struct vcb02_port *port = serio->port_data;
	struct vcb02 *v = port->card;
	struct circ_buf *q = &port->queue;
	unsigned long flags;
	int err = 0;

	spin_lock_irqsave(&v->serial_lock, flags);
	if (CIRC_SPACE(q->head, q->tail, TX_SIZE)) {
		q->buf[q->head] = byte;
		q->head = (q->head + 1) & (TX_SIZE - 1);
		send_queued(v, port - v->ports);
	} else {
		err = -ENOSPC;
	}
	spin_unlock_irqrestore(&v->serial_lock, flags);
	return err;
}

static int port_open(struct serio *serio)
{
	struct vcb02_port *port = serio->port_data;
	struct vcb02 *v = port->card;

	guard(spinlock_irqsave)(&v->serial_lock);
	port->open = true;
	allow_serial_irqs(v, DU_IRQ_RX(port - v->ports), true);
	return 0;
}

static void port_close(struct serio *serio)
{
	struct vcb02_port *port = serio->port_data;
	struct vcb02 *v = port->card;

	guard(spinlock_irqsave)(&v->serial_lock);
	port->open = false;
	port->queue.tail = port->queue.head;
	allow_serial_irqs(v, DU_IRQ_RX(port - v->ports) |
			     DU_IRQ_TX(port - v->ports), false);
}

static void init_serial(struct vcb02 *v)
{
	unsigned int c, command;

	v->serial_irqs = 0;
	writew(0, v->window + DUART + DU_IRQ);
	writew(0, v->window + DUART + DU_AUX);
	for (c = 0; c < PORTS; c++) {
		void __iomem *at = channel(v, c);

		/* The chip needs a moment after each command. */
		for (command = DU_RESET_RX; command <= DU_RESET_BREAK; command += 0x10) {
			writew(command, at + DU_COMMAND);
			udelay(2);
		}
		writew(DU_RESET_MODE, at + DU_COMMAND);
		udelay(2);
		/* 8 bits; the keyboard has no parity, the mouse has odd parity */
		writew(c == KEYBOARD ? 0x13 : 0x07, at + DU_MODE);
		writew(0x07, at + DU_MODE);		/* one stop bit */
		writew(DU_4800_BAUD, at + DU_CLOCK);
		writew(DU_RX_ENABLE | DU_TX_ENABLE, at + DU_COMMAND);
		udelay(2);
	}
}

static void remove_ports(struct vcb02 *v)
{
	unsigned int c;

	for (c = 0; c < PORTS; c++) {
		if (v->ports[c].serio)
			serio_unregister_port(v->ports[c].serio);
		v->ports[c].serio = NULL;
	}
}

static int add_ports(struct vcb02 *v)
{
	unsigned int c;

	for (c = 0; c < PORTS; c++) {
		struct serio *serio = kzalloc(sizeof(*serio), GFP_KERNEL);

		if (!serio) {
			remove_ports(v);
			return -ENOMEM;
		}
		serio->id.type = SERIO_RS232;
		serio->id.proto = c == KEYBOARD ? SERIO_LKKBD : SERIO_VSXXXAA;
		serio->write = port_write;
		serio->open = port_open;
		serio->close = port_close;
		serio->port_data = &v->ports[c];
		serio->dev.parent = v->drm.dev;
		strscpy(serio->name, c == KEYBOARD ? "VCB02 keyboard port" :
			"VCB02 mouse port", sizeof(serio->name));
		snprintf(serio->phys, sizeof(serio->phys), "%s/serio%u",
			 dev_name(v->drm.dev), c);
		v->ports[c].serio = serio;
		serio_register_port(serio);
	}
	return 0;
}

/* ---- the card ---- */

static bool start_monitor(struct vcb02 *v)
{
	static const u16 x_counts[] = {
		0x2800, 0x1020, 0x003A, 0x38F0, 0x6128, 0x093A, 0x313C,
	};
	static const u16 y_counts[] = { 0x135F, 0x3363, 0x2366, 0x0388 };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(x_counts); i++)
		engine_write(v, ADD_X_COUNT_0 + i, x_counts[i]);
	engine_write(v, ADD_SYNC_PHASE, 0x0100);
	engine_write(v, ADD_X_CONFIG, 0x00C8);
	for (i = 0; i < ARRAY_SIZE(y_counts); i++)
		engine_write(v, ADD_Y_COUNT_0 + i, y_counts[i]);
	if (wait_vsync(v))
		return true;

	/* Some Adders only start after a very short frame. */
	for (i = 0; i < ARRAY_SIZE(y_counts); i++)
		engine_write(v, ADD_Y_COUNT_0 + i, 1);
	wait_vsync(v);
	wait_vsync(v);
	for (i = ARRAY_SIZE(y_counts); i-- > 0; )
		engine_write(v, ADD_Y_COUNT_0 + i, y_counts[i]);
	return wait_vsync(v);
}

static int init_engine(struct vcb02 *v)
{
	/* sources and destination; which of them load what, and may wait */
	static const u8 operands[] = { 0x28, 0x04, 0x00, 0, 0x24, 0x08, 0x00 };
	unsigned int i;

	dga_write(v, DGA_CSR, 0);
	writew(MEMORY_SYNC, v->window + MEMORY_CSR);		/* dark for now */
	engine_write(v, ADD_INTERRUPT, 0);
	engine_write(v, ADD_COMMAND, CMD_CANCEL);
	if (!start_monitor(v)) {
		drm_err(&v->drm, "the display does not start\n");
		return -EIO;
	}

	for (i = 0; i < 6; i++)
		engine_write(v, ADD_X_INDEX + i, 0);
	engine_write(v, ADD_PAUSE, 0);
	engine_write(v, ADD_Y_OFFSET, 0);
	engine_write(v, ADD_X_LIMIT, WIDTH);
	engine_write(v, ADD_Y_LIMIT, HEIGHT);
	engine_write(v, ADD_CLIP_XMIN, 0);
	engine_write(v, ADD_CLIP_XMAX, WIDTH);
	engine_write(v, ADD_CLIP_YMIN, 0);
	engine_write(v, ADD_CLIP_YMAX, BITMAP_ROWS);
	engine_write(v, ADD_SCROLL_XMIN, 0);
	engine_write(v, ADD_SCROLL_XMAX, WIDTH);
	engine_write(v, ADD_SCROLL_YMIN, 0);
	engine_write(v, ADD_SCROLL_YMAX, BITMAP_ROWS);
	engine_write(v, ADD_SRC1_DX, 1);
	engine_write(v, ADD_SRC1_DY, 1);
	engine_write(v, ADD_SRC1_X, 0);
	engine_write(v, ADD_SRC1_Y, 0);
	engine_write(v, ADD_FAST_SCALE, UNITY);
	engine_write(v, ADD_SLOW_SCALE, UNITY);
	engine_write(v, ADD_SRC2_X, 0);
	engine_write(v, ADD_SRC2_Y, 0);
	engine_write(v, ADD_SRC2_SIZE, 0x22);
	/* The gate array gets its data when the engine has room for it. */
	engine_write(v, ADD_REQUEST, ST_TX_READY);

	/* Eight, also on a card with four: the others are not there to listen. */
	for (i = 0; i < 8; i++) {
		viper_write(v, VIP_UPDATE_CS, 1 << i);
		viper_write(v, VIP_PLANE, i);
	}
	viper_write(v, VIP_UPDATE_CS, 0xFF);
	viper_write(v, VIP_SCROLL_CS, 0xFF);
	viper_write(v, VIP_BUS_WIDTH, 0x0C);			/* 16 bits */
	viper_write(v, VIP_RESOLUTION, 0);			/* one bit a dot */
	viper_write(v, VIP_SCROLL, SCROLL_ENABLE);
	viper_write(v, VIP_FILL, 0);
	viper_write(v, VIP_LEFT_MASK, 0);
	viper_write(v, VIP_RIGHT_MASK, 0);
	for (i = 0; i < ARRAY_SIZE(operands); i++)
		if (i != 3)
			viper_write(v, VIP_OPERANDS + i, operands[i]);
	for (i = VIP_FUNCTION_1; i < VIP_FUNCTION_1 + 4; i++)
		viper_write(v, i, FN_SOURCE);

	if (v->planes < 8)
		load_colours(v, fixed_colours, ARRAY_SIZE(fixed_colours));
	return clear_rows(v, BITMAP_ROWS);
}

/* Finds a place for the window, from the top down, and opens it. */
static int open_window(struct vcb02 *v)
{
	u32 at;

	writew(0, v->qdev->regs);		/* the ROM may have opened it */
	for (at = WINDOW_LAST; at >= WINDOW_FIRST; at -= WINDOW_SIZE)
		if (!qbus_claim_window(at, WINDOW_SIZE))
			break;
	if (at < WINDOW_FIRST)
		return -EBUSY;

	v->window = ioremap(QBUS_MEM_PHYS + at, WINDOW_SIZE);
	if (!v->window) {
		qbus_release_window(at, WINDOW_SIZE);
		return -ENOMEM;
	}
	v->window_at = at;
	writew(at >> 16, v->qdev->regs);
	return 0;
}

static void close_window(void *data)
{
	struct vcb02 *v = data;

	writew(0, v->qdev->regs);
	iounmap(v->window);
	qbus_release_window(v->window_at, WINDOW_SIZE);
}

/* No interrupts and no DMA any more. */
static void quieten(struct vcb02 *v)
{
	unsigned long flags;

	spin_lock_irqsave(&v->serial_lock, flags);
	allow_serial_irqs(v, 0xFF, false);
	spin_unlock_irqrestore(&v->serial_lock, flags);
	engine_write(v, ADD_INTERRUPT, 0);
	dga_write(v, DGA_CSR, 0);
	engine_write(v, ADD_COMMAND, CMD_CANCEL);
}

static void quieten_action(void *data)
{
	quieten(data);
}

DEFINE_DRM_GEM_FOPS(vcb02_fops);

static const struct drm_driver vcb02_drm_driver = {
	.driver_features	= DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.name			= "vcb02",
	.desc			= "DEC VCB02 (QDSS)",
	.major			= 1,
	.minor			= 0,
	.fops			= &vcb02_fops,
	DRM_GEM_SHMEM_DRIVER_OPS,
	DRM_FBDEV_SHMEM_DRIVER_OPS,
};

static int vcb02_probe(struct qbus_device *qdev)
{
	struct device *dev = &qdev->dev;
	struct vcb02 *v;
	unsigned int c;
	int err;

	/* The card keeps bits 4 to 8 of the vector. */
	if (qdev->vector & 15 || qdev->vector > 0x1F0)
		return dev_err_probe(dev, -EINVAL, "vector %o must end in 00, 20, 40 or 60\n",
				     qdev->vector);

	v = devm_drm_dev_alloc(dev, &vcb02_drm_driver, struct vcb02, drm);
	if (IS_ERR(v))
		return PTR_ERR(v);
	v->qdev = qdev;
	init_waitqueue_head(&v->dma_wait);
	spin_lock_init(&v->serial_lock);
	for (c = 0; c < PORTS; c++) {
		v->ports[c].card = v;
		v->ports[c].queue.buf = v->ports[c].tx;
	}

	v->buffer = dmam_alloc_coherent(dev, BUFFER_SIZE, &v->buffer_at, GFP_KERNEL);
	if (!v->buffer)
		return -ENOMEM;
	err = open_window(v);
	if (err)
		return dev_err_probe(dev, err, "no place on the bus for the card's memory\n");
	err = devm_add_action_or_reset(dev, close_window, v);
	if (err)
		return err;

	v->planes = readw(qdev->regs) & CSR_4_PLANES ? 4 : 8;
	init_serial(v);
	err = init_engine(v);
	if (err)
		return err;
	err = devm_add_action_or_reset(dev, quieten_action, v);
	if (err)
		return err;

	dga_write(v, DGA_VECTOR, qdev->vector);
	err = devm_request_irq(dev, qdev->irq, dma_interrupt, 0, "vcb02-dma", v);
	if (!err)
		err = devm_request_irq(dev, qdev->irq + 2, serial_interrupt, 0,
				       "vcb02-serial", v);
	if (err)
		return err;
	dma_stop(v);

	err = init_display(v);
	if (err)
		return err;
	err = add_ports(v);
	if (err)
		return err;
	qbus_set_drvdata(qdev, v);
	err = drm_dev_register(&v->drm, 0);
	if (err) {
		remove_ports(v);
		return err;
	}
	drm_info(&v->drm, "%u planes, window at bus address %06x\n", v->planes,
		 v->window_at);
	drm_client_setup_with_fourcc(&v->drm, DRM_FORMAT_C8);
	return 0;
}

static void vcb02_remove(struct qbus_device *qdev)
{
	struct vcb02 *v = qbus_get_drvdata(qdev);

	remove_ports(v);
	drm_dev_unregister(&v->drm);
	drm_atomic_helper_shutdown(&v->drm);
}

static void vcb02_shutdown(struct qbus_device *qdev)
{
	struct vcb02 *v = qbus_get_drvdata(qdev);

	if (!v)
		return;
	drm_atomic_helper_shutdown(&v->drm);
	quieten(v);
}

static struct qbus_driver vcb02_driver = {
	.type		= "vcb02",
	.probe		= vcb02_probe,
	.remove		= vcb02_remove,
	.shutdown	= vcb02_shutdown,
	.driver.name	= "vcb02",
};
module_qbus_driver(vcb02_driver);

MODULE_DESCRIPTION("DEC VCB02 (QDSS) display");
MODULE_ALIAS("qbus:vcb02");
MODULE_LICENSE("GPL");
