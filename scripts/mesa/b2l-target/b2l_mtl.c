// SPDX-License-Identifier: MIT
/*
 * S10 port: Metal milestone M2a (docs/metal-on-panfrost.md), the Mesa half of
 * the Metal driver: what B2LMetal.bundle (userspace/b2l-metal.c) asks for,
 * made of Gallium objects on Panfrost (b2l_mtl.h is the interface).
 *
 *   device      the process's Panfrost screen (b2l_fscreen, shared with the
 *               EAGL layer) and a pipe_context of its own, used under its lock
 *   buffer      a pipe buffer mapped once, persistently, for -contents
 *   texture     a pipe texture, or an IOSurface imported as the EAGL layer
 *               imports one (resource_from_handle on a B2LMali surface fd)
 *   sampler, depth-stencil   their CSOs
 *   library     a .metallib read by HakiOS's AIR frontend (src/compiler/air)
 *   function    one of its entries and the constants given to it, translated
 *               to NIR when a pipeline first needs it
 *   pipeline    both functions, fragment inputs linked to vertex outputs by
 *               the name Metal links them by, the half-pixel position, driver
 *               locations, then Panfrost's own shader CSOs (which compile the
 *               default variant at once), the blend and vertex element CSOs
 *   command buffer   a list of commands executed in order by cmdbuf_execute:
 *               render passes (framebuffer, load actions as clears), buffer and
 *               texture copies and fills. M2a draws nothing yet.
 *
 * B2LMali runs each job to its end before the submission returns (b2l_drm.c),
 * so a flush with a fence is the GPU's whole work for a command buffer.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "frontend/api.h"
#include "frontend/winsys_handle.h"
#include "drm-uapi/drm_fourcc.h"
#include "util/format/u_format.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"
#include "util/box.h"
#include "util/u_dynarray.h"
#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/os_time.h"
#include "util/bitscan.h"
#include "util/half_float.h"
#include "util/u_sampler.h"
#include "util/u_upload_mgr.h"
#include "util/u_gen_mipmap.h"
#include "util/macros.h"
#include "util/blob.h"
#include "util/mesa-sha1.h"
#include "util/disk_cache.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_serialize.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/glsl_types.h"
#include "nir_air.h"
#include "b2l_argbuf.h"
#include "b2l_drm.h"
#include "b2l_layer_id.h"                   /* made by build-panfrost-ios.sh: B2L_LAYER_ID */
#include "b2l_mtl.h"
#include "b2l_ycc_nir.h"
#include "b2l_pass_clock.h"
#include "b2l_written.h"
#include "b2l_surface_at.h"
#include "b2l_const_table.h"
#include "b2l_turn.h"
#include "b2l_same.h"

#define B2L_EXPORT __attribute__((visibility("default")))

B2L_EXPORT const struct b2l_mtl_api *b2l_mtl_api(uint32_t version);

/* b2l_mesa.c: the process's Panfrost screen. */
struct pipe_frontend_screen *b2l_fscreen(void);

#define MTL_AIR64_CPU 0x01000017u    /* the AIR64 slice of a fat metallib */

static void
say(char *why, size_t why_size, const char *format, ...)
{
	if (why == NULL || why_size == 0) {
		return;
	}
	va_list ap;
	va_start(ap, format);
	vsnprintf(why, why_size, format, ap);
	va_end(ap);
}

/*
 * M4 (boot 91): Metal's own GPU memory, alive in this process. backboardd's
 * textures were refused when the GPU's buffer objects ran out (768 MiB, the
 * kernel's limit) and nothing said who held them. Textures count the
 * resource they made (not views, not imported IOSurfaces), buffers their
 * length; the 600-command-buffer summary and a refusal say the totals.
 */
static uint64_t alive_textures, alive_texture_bytes, alive_buffers, alive_buffer_bytes;
/* Round 116: shared buffers (buffer_new_shared) with no GPU copy, and their bytes. */
static uint64_t alive_lazy_buffers, alive_lazy_bytes;
static uint64_t cpu_tiled_textures;             /* written by the CPU: tiled, no AFBC (texture_new_bind) */
static uint64_t upload_count, upload_bytes, upload_us;  /* replaceRegion since the last summary */

/*
 * M4 (boot 91): swiping up from the lock screen left 3.5 s without a
 * command buffer while backboardd made about ten pipelines, of which the log
 * timed one. What the Metal layer did between two command buffers, by kind
 * (count, microseconds); cmdbuf_execute says it when the gap is 0.5 s or
 * more, so a stall is either ours, by these numbers, or Core Animation's.
 */
/* Boot 94: STALL_FUNCTION, newFunction (with constants), which read the
 * whole module three times and was not counted: gaps that showed "no work"
 * had it in them. */
enum { STALL_PIPELINE, STALL_PIPELINE_LOCK, STALL_TEXTURE, STALL_UPLOAD, STALL_BUFFER, STALL_FUNCTION,
	STALL_KINDS };
static uint64_t stall_count[STALL_KINDS], stall_us[STALL_KINDS];

static void
stall_add(unsigned kind, uint64_t us)
{
	__atomic_add_fetch(&stall_count[kind], 1, __ATOMIC_RELAXED);
	__atomic_add_fetch(&stall_us[kind], us, __ATOMIC_RELAXED);
}

static void
alive_add(uint64_t *count, uint64_t *bytes, int64_t n, int64_t size)
{
	__atomic_add_fetch(count, (uint64_t)n, __ATOMIC_RELAXED);
	__atomic_add_fetch(bytes, (uint64_t)size, __ATOMIC_RELAXED);
}

static void
alive_say(char *out, size_t size)
{
	snprintf(out, size, "%llu textures %llu MB (%llu tiled, CPU-written), %llu buffers %llu MB, %llu shared buffers "
	    "without a GPU copy %llu MB",
	    (unsigned long long)__atomic_load_n(&alive_textures, __ATOMIC_RELAXED),
	    (unsigned long long)(__atomic_load_n(&alive_texture_bytes, __ATOMIC_RELAXED) >> 20),
	    (unsigned long long)__atomic_load_n(&cpu_tiled_textures, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&alive_buffers, __ATOMIC_RELAXED),
	    (unsigned long long)(__atomic_load_n(&alive_buffer_bytes, __ATOMIC_RELAXED) >> 20),
	    (unsigned long long)__atomic_load_n(&alive_lazy_buffers, __ATOMIC_RELAXED),
	    (unsigned long long)(__atomic_load_n(&alive_lazy_bytes, __ATOMIC_RELAXED) >> 20));
}

/* The bytes of a resource's levels, layers and samples (its layout's padding aside). */
static uint64_t
resource_bytes(const struct pipe_resource *r)
{
	uint64_t total = 0;
	for (unsigned l = 0; l <= r->last_level; l++) {
		total += (uint64_t)util_format_get_nblocksx(r->format, u_minify(r->width0, l)) *
		    util_format_get_nblocksy(r->format, u_minify(r->height0, l)) *
		    util_format_get_blocksize(r->format) * u_minify(r->depth0, l);
	}
	return total * MAX2(r->array_size, 1) * MAX2(r->nr_samples, 1);
}

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return mach_absolute_time() * tb.numer / tb.denom / 1000;
}

/* ---- reference counting ---- */

struct obj {
	int32_t refs;
	void (*destroy)(void *self);
	/* round 144: gone_put */
	struct obj *gone_next;
	void (*gone_locked)(void *self), (*gone_last)(void *self);
};

static void
obj_init(struct obj *o, void (*destroy)(void *))
{
	o->refs = 1;
	o->destroy = destroy;
}

static void *
obj_ref(void *p)
{
	if (p != NULL) {
		p_atomic_inc(&((struct obj *)p)->refs);
	}
	return p;
}

static void
obj_unref(void *p)
{
	struct obj *o = p;
	if (o != NULL && p_atomic_dec_zero(&o->refs)) {
		o->destroy(o);
	}
}

/* ---- the device ---- */

struct b2l_mtl_device {
	pthread_mutex_t lock;
	struct pipe_screen *screen;
	struct pipe_context *pipe;
	const nir_shader_compiler_options *nir_options;
	bool pending;                   /* GPU work since the last settle() */
	unsigned left, kept[4];         /* round 148: left to the GPU (work_leave); waited for as before, by the reason */
	/* Round 126: when the last command buffer ran, for trim_main. */
	pthread_mutex_t trim_lock;
	pthread_cond_t trim_wake;
	int64_t worked_ns;
	bool trim_armed;
	/* M2b: what a draw binds where the encoder bound nothing, and the
	 * states every draw needs one of. */
	struct pipe_resource *zero_buffer;              /* 4 KiB of zeros */
	struct pipe_resource *zero_texture;             /* 1 x 1, RGBA 0 */
	struct pipe_sampler_view *zero_view;
	void *default_sampler, *default_dsa, *default_blend, *default_velems;
	/* round 128: for a pipeline with no fragment function (no_fs is made at the first such draw) */
	void *no_fs, *no_blend;
	void *rasterizers[256 * 9];                     /* by rasterizer()'s key */
	struct biased_rasterizer {                      /* those with a depth bias (round 122) */
		unsigned key;
		float bias[3];
		void *cso;
	} biased[32];
	unsigned biased_next;
	/* Round 122: copies of constant buffers bound at an offset that is not a
	 * multiple of 16 (constant_unaligned), for one command buffer. */
	struct unaligned_copy {
		const struct b2l_mtl_buffer *buffer;
		uint64_t start;                         /* the buffer's byte that the copy begins with */
		struct pipe_resource *res;              /* a reference */
		unsigned at;
	} unaligned[32];
	unsigned unaligned_count;
	uint64_t serial;                                /* round 143: command buffers run so far, this one included */
	bool gpu_wrote;                                 /* a buffer, in this command buffer */
	bool gpu_wrote_since;                           /* in any, and not waited for yet (settle) */
	uint64_t settled;                               /* round 179: how often it was waited for (gpu_wrote_these) */
	/* visibility results (seen_set): what the command buffer in progress asked, the question that is open, and those free again */
	struct seen_ask *asks;
	unsigned num_asks, room_asks;
	struct pipe_query *asking, *free_asks[2][64];   /* by whether they count */
	unsigned num_free_asks[2], seen_said;
	struct b2l_mtl_buffer *wrote;                   /* round 144: shared buffers to give back to their callers */
	struct obj *gone;                               /* round 144: gone_put */
	/*
	 * M4 (boot 82): backboardd asked for Core Animation's generic fragment
	 * shader (fixed_frag_lph_cpf, 25,996 NIR instructions) with six pipelines
	 * that differ only in their colour format; each one translated the AIR
	 * again (1.4-2.3 s) and compiled it again (20 s), and the first frame came
	 * at 200 s. Shaders are now kept by what they are: a translated function
	 * by its bitcode and constants (translated[], under functions_lock), a
	 * Panfrost shader by the SHA-1 of its final NIR (shaders[], under lock).
	 * Bifrost's fragment variants do not depend on the colour format (the
	 * framebuffer fetch reads its conversion at draw time), so one compiled
	 * shader serves every such pipeline.
	 */
	struct shared_shader {
		unsigned char sha1[20];
		gl_shader_stage stage;
		void *cso;                              /* NULL: a free entry */
		unsigned users;                         /* pipelines holding it; 0: kept for later ones */
		uint32_t compile_ms;
	} shaders[128];
	unsigned shader_hits, shader_saved_ms;
	pthread_mutex_t functions_lock;
	struct translated_function {
		unsigned char sha1[20];
		struct b2l_mtl_function *function;     /* held */
	} translated[128];
	unsigned translated_next, translated_hits, translated_saved_ms;
	/* round 148: the big modules read last, held (shared_module); the first is the last one asked for */
	pthread_mutex_t modules_lock;
	struct shared_module *modules[2];
	/* round 174: every library there is; how many calls are reading a module now (shared_modules_let_go) */
	pthread_mutex_t libraries_lock;
	struct b2l_mtl_library *libraries;
	unsigned reading;
	/* M4: IOSurfaces whose rows the Mali cannot use (texture_shadow). */
	struct surface_shadow {
		uint32_t sid, plane, width, height;
		enum pipe_format format;
		size_t offset, stride;                  /* of the plane in the surface */
		uint32_t seed;                          /* IOSurfaceGetSeed when it was last filled */
		IOSurfaceRef surface;                   /* retained: its ID is not reused while the entry lives */
		struct pipe_resource *res;              /* held; NULL: a free entry */
		bool written;                           /* drawn into: newer than the surface */
		bool give_back;                         /* round 149: by the command buffer that runs (shadows_give_back) */
		/* Round 126: a two-plane YCbCr texture (b2l_ycc.h, texture_ycc): the
		 * shadow is RGBA8 and offset and stride are the luma plane's. */
		struct b2l_ycc ycc;                     /* bits 0: not one */
		size_t chroma_offset, chroma_stride;
		/* Round 139: its colours are worked out by the GPU (ycc_by_gpu) from the two planes, textures of the
		 * entry's own over the surface's memory; NULL: by a core (shadow_fill_ycc). */
		struct b2l_mtl_texture *planes[2];
		struct b2l_ycc_uniform uniform;         /* bound by its address (dev->bound): the same while the entry lives */
		bool stale;                             /* to be done before the next command buffer's passes */
		uint64_t used_us;                       /* when a texture of it was last alive */
	} shadows[64];
	unsigned shadow_next, shadow_made, shadow_refreshed, shadow_gone;
	IOSurfaceRef planes_drawn[16];                  /* round 153 (plane_drawn): until the command buffer's end */
	unsigned planes_drawn_count;
	struct ycc_pipeline {
		uint8_t bits, sx, sy;
		struct b2l_mtl_render_pipeline *pipeline;       /* NULL: a free entry */
	} ycc_pipelines[6];                             /* every layout there is */
	unsigned ycc_looked, ycc_right;                 /* ycc_look */
	bool ycc_on_core;                               /* the GPU's colours are not to be used */
	/* Round 126: where a YCbCr shadow's colours are worked out before they go
	 * to the texture; one for the device, as large as the largest frame so far. */
	uint8_t *ycc_pixels;
	size_t ycc_pixels_size;
	unsigned ycc_fills, ycc_passes;
	uint64_t ycc_ns;
	/*
	 * M4 (boot 84): 600 command buffers took 8.6 s of CPU to encode and 0.8 s
	 * of GPU, 57 draws each, and every draw bound everything again: both
	 * shaders (Panfrost links them again whenever either is bound), blend,
	 * depth, rasterizer, viewport, scissor, vertex buffers, up to 11
	 * constant buffers, 16 sampler views and 5 samplers. What the context
	 * holds since the last unbind_all is kept here, and a draw sets only
	 * what differs. Under lock; unbind_all forgets it.
	 */
	struct bound_cache {
		void *vs, *fs, *blend, *dsa, *rast, *velems;
		bool have_stencil, have_blend_color, have_viewport, have_scissor, have_vb;
		struct pipe_stencil_ref stencil;
		struct pipe_blend_color blend_color;
		struct pipe_viewport_state viewport;
		struct pipe_scissor_state scissor;
		struct bound_cbuf {
			bool set;
			const void *bytes;              /* an op's copy, alive while the command buffer runs */
			unsigned length;
			struct pipe_resource *res;
			unsigned offset, size;
			unsigned copied;                /* round 122: the copy holds only these first bytes, 0: all */
		} cbuf[B2L_MTL_STAGES][B2L_MTL_MAX_BUFFERS], vb[B2L_MTL_MAX_BUFFERS];
		unsigned vb_count;
		struct pipe_sampler_view *views[B2L_MTL_STAGES][B2L_MTL_MAX_TEXTURES];
		unsigned nviews[B2L_MTL_STAGES];
		unsigned nimages[B2L_MTL_STAGES];       /* round 125: image units set, see bind_stage */
		void *samplers[B2L_MTL_STAGES][B2L_MTL_MAX_SAMPLERS];
		unsigned nsamplers[B2L_MTL_STAGES];
	} bound;
	uint32_t threadgroup_places[B2L_MTL_MAX_BUFFERS];       /* round 179: exec_dispatch */
	unsigned long state_set, state_skipped;         /* for execute_summary */
	uint64_t draw_us, draw_vbo_us, linear_us;       /* M4 (boot 86): where encoding goes */
	unsigned linear_uploads, linear_unchanged, linear_writebacks;
	uint8_t *linear_room;           /* round 151: linear_room() */
	size_t linear_room_bytes;
	unsigned linear_most;           /* boot 96: the most textures on buffers one command buffer used */
	/* M4: pipelines kept by their functions and descriptor (render_pipeline_new). */
	struct kept_pipeline {
		unsigned char sha1[20];
		struct b2l_mtl_render_pipeline *pipeline;      /* held */
	} pipelines[256];
	unsigned pipeline_next, pipeline_hits;
	/* Round 136 (b2l_turn.h): the pictures of turned textures, and whether this command buffer drew into them.
	 * Not held: a texture leaves the list when it goes. Core Animation makes one for each swap surface. */
	struct turned_texture {
		struct b2l_mtl_texture *picture;        /* NULL: a free entry */
		bool drawn;
	} turned[16];
	unsigned turned_count;
	struct turn_pipeline {
		uint32_t turn, across, down;
		struct b2l_mtl_render_pipeline *pipeline;
	} turn_pipelines[8];
	unsigned turn_pipeline_next, turned_written;
	void *turn_vs;
};

static struct b2l_mtl_device *the_device;
static pthread_mutex_t open_lock = PTHREAD_MUTEX_INITIALIZER;

#define ZERO_BYTES 4096
_Static_assert(AIR_NO_BUFFER_BYTES <= ZERO_BYTES, "what stands for no buffer is inside the zeros");

/* The device's stand-ins and default states (M2b), made with its context. */
static bool
device_defaults(struct b2l_mtl_device *dev)
{
	static const uint8_t zeros[ZERO_BYTES];
	struct pipe_screen *screen = dev->screen;
	struct pipe_context *pipe = dev->pipe;
	dev->zero_buffer = pipe_buffer_create(screen, PIPE_BIND_VERTEX_BUFFER | PIPE_BIND_CONSTANT_BUFFER |
	    PIPE_BIND_SHADER_BUFFER, PIPE_USAGE_DEFAULT, ZERO_BYTES);
	if (dev->zero_buffer != NULL) {
		pipe->buffer_subdata(pipe, dev->zero_buffer, PIPE_MAP_WRITE, 0, ZERO_BYTES, zeros);
	}
	struct pipe_resource t;
	memset(&t, 0, sizeof(t));
	t.target = PIPE_TEXTURE_2D;
	t.format = PIPE_FORMAT_R8G8B8A8_UNORM;
	t.width0 = t.height0 = t.depth0 = t.array_size = 1;
	t.bind = PIPE_BIND_SAMPLER_VIEW;
	t.usage = PIPE_USAGE_DEFAULT;
	dev->zero_texture = screen->resource_create(screen, &t);
	if (dev->zero_texture != NULL) {
		struct pipe_box box;
		u_box_2d(0, 0, 1, 1, &box);
		pipe->texture_subdata(pipe, dev->zero_texture, 0, PIPE_MAP_WRITE, &box, zeros, 4, 4);
		struct pipe_sampler_view templ;
		u_sampler_view_default_template(&templ, dev->zero_texture, t.format);
		dev->zero_view = pipe->create_sampler_view(pipe, dev->zero_texture, &templ);
	}
	struct pipe_sampler_state s;
	memset(&s, 0, sizeof(s));
	s.wrap_s = s.wrap_t = s.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
	s.min_img_filter = s.mag_img_filter = PIPE_TEX_FILTER_NEAREST;
	s.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
	s.seamless_cube_map = 1;
	dev->default_sampler = pipe->create_sampler_state(pipe, &s);
	struct pipe_depth_stencil_alpha_state dsa;
	memset(&dsa, 0, sizeof(dsa));
	dev->default_dsa = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
	struct pipe_blend_state blend;
	memset(&blend, 0, sizeof(blend));
	blend.rt[0].colormask = PIPE_MASK_RGBA;
	dev->default_blend = pipe->create_blend_state(pipe, &blend);
	blend.rt[0].colormask = 0;              /* round 128: see no_fragment() */
	dev->no_blend = pipe->create_blend_state(pipe, &blend);
	/* for a vertex function with no attributes: one zero read from buffer 0 */
	struct pipe_vertex_element e;
	memset(&e, 0, sizeof(e));
	e.src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
	dev->default_velems = pipe->create_vertex_elements_state(pipe, 1, &e);
	pipe->set_sample_mask(pipe, ~0u);
	return dev->zero_buffer != NULL && dev->zero_view != NULL && dev->default_sampler != NULL &&
	    dev->default_dsa != NULL && dev->default_blend != NULL && dev->default_velems != NULL && dev->no_blend != NULL;
}

/*
 * Round 128 (boot 128): Photos ended in panfrost_update_shader_state, reading
 * 0xb0 of a NULL: the context had no fragment shader. Metal lets a pipeline
 * have none (depth and stencil are written, no colour): RenderBox draws the
 * edges of a path into the stencil that way (path_edges_vertex + nothing),
 * and this layer bound NULL, which Gallium has no draw for. Such a pipeline
 * draws with a fragment shader that does nothing and a blend state that
 * writes no colour, as Gallium's own frontends do. Made once, at the first
 * such draw; NULL: the driver made none.
 */
static void *
no_fragment(struct b2l_mtl_device *dev)
{
	if (dev->no_fs == NULL) {
		nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, dev->nir_options, "b2l-no-fragment");
		nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
		b.shader->info.separate_shader = true;  /* round 129: as every shader here, see render_pipeline_new */
		struct pipe_shader_state state;
		memset(&state, 0, sizeof(state));
		state.type = PIPE_SHADER_IR_NIR;
		state.ir.nir = b.shader;        /* the driver's from here */
		dev->no_fs = dev->pipe->create_fs_state(dev->pipe, &state);
		b2l_drm_detail("mtl: a draw with no fragment function: a fragment shader that does nothing %s",
		    dev->no_fs != NULL ? "made for it" : "could NOT be made, such draws are left out");
	}
	return dev->no_fs;
}

static void *trim_main(void *arg);

/*
 * Round 138 (boot 141): Mesa keeps its array and structure types in a table
 * made when the first user asks for it and freed with the last one. OpenGL's
 * state tracker is such a user; nothing on this side was, so the first NIR pass
 * that wanted an array type (nir_lower_scratch_to_var, round 137) read a table
 * that was not there: WidgetRenderer, then backboardd and with it iOS, at
 * RenderBox's gradients. Held here from the first device to the end of the
 * process. Called with open_lock held.
 */
static void
hold_types(void)
{
	static bool held;
	if (!held) {
		held = true;
		glsl_type_singleton_init_or_ref();
	}
}

/* patch_bi_unhandled.py: Panfrost's compiler met an operation it has no code for (it reads as 0). */
extern void (*b2l_compiler_says)(const char *name);
unsigned b2l_compile_steps(char *text, size_t size);       /* patch_bi_steps.py */

static void
compiler_says(const char *name)
{
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 40) {
		b2l_drm_note("mtl M2: THE COMPILER HAS NO CODE FOR %s: it reads as 0", name);
	}
}

static struct b2l_mtl_device *
device_open(char *why, size_t why_size)
{
	pthread_mutex_lock(&open_lock);
	if (the_device != NULL) {
		pthread_mutex_unlock(&open_lock);
		return the_device;
	}
	struct pipe_frontend_screen *fscreen = b2l_fscreen();
	struct pipe_screen *screen = fscreen != NULL ? fscreen->screen : NULL;
	if (screen == NULL) {
		say(why, why_size, "no Panfrost screen (B2LMali libdrm not opened)");
		pthread_mutex_unlock(&open_lock);
		return NULL;
	}
	hold_types();
	struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
	if (pipe == NULL) {
		say(why, why_size, "Panfrost gave no context");
		pthread_mutex_unlock(&open_lock);
		return NULL;
	}
	struct b2l_mtl_device *dev = calloc(1, sizeof(*dev));
	if (dev == NULL) {
		pipe->destroy(pipe);
		say(why, why_size, "out of memory");
		pthread_mutex_unlock(&open_lock);
		return NULL;
	}
	pthread_mutex_init(&dev->lock, NULL);
	pthread_mutex_init(&dev->functions_lock, NULL);
	pthread_mutex_init(&dev->modules_lock, NULL);
	pthread_mutex_init(&dev->libraries_lock, NULL);
	pthread_mutex_init(&dev->trim_lock, NULL);
	pthread_cond_init(&dev->trim_wake, NULL);
	dev->screen = screen;
	dev->pipe = pipe;
	dev->nir_options = screen->get_compiler_options(screen, PIPE_SHADER_IR_NIR, PIPE_SHADER_FRAGMENT);
	b2l_compiler_says = compiler_says;
	if (!device_defaults(dev)) {
		/* the device stays: what fails is a draw, which says so */
		b2l_drm_note("mtl M2: the draw defaults were not all made");
	}
	the_device = dev;
	pthread_mutex_unlock(&open_lock);
	pthread_t trimmer;
	if (pthread_create(&trimmer, NULL, trim_main, dev) == 0) {
		pthread_detach(trimmer);
	}
	b2l_drm_detail("mtl M2: device on %s, a context of its own", screen->get_name(screen));
	return dev;
}

/*
 * Round 126 (boot 126): a process that has stopped drawing gives back what it
 * freed. Panfrost keeps freed objects for its next allocation and drops the
 * stale ones only when another is freed, so an app in the background kept the
 * last of them for as long as it lived, wired: with eight apps open the GPU's
 * 2560 MB were full and backboardd was refused 4454 textures. Linux takes such
 * memory back from the kernel's side; here the process does it itself, three
 * seconds after its last command buffer (before iOS suspends an app that went
 * to the background). The thread sleeps until there has been work again.
 * Round 174: letting go of a texture or a buffer is work too (gone_put). What an
 * app frees when it is told that memory is short, or closes a document at rest,
 * went into that cache after the last look at it, and stayed.
 */
size_t b2l_panfrost_trim(struct pipe_screen *screen);   /* patch_pan_trim.py */
size_t b2l_panfrost_fresh(struct pipe_context *pipe, struct pipe_resource *res, size_t most);   /* patch_pan_fresh.py */
bool b2l_panfrost_goes_on(struct pipe_context *pipe);

#define TRIM_IDLE_NS 3000000000ll

static void
device_worked(struct b2l_mtl_device *dev)
{
	pthread_mutex_lock(&dev->trim_lock);
	dev->worked_ns = os_time_get_nano();
	if (!dev->trim_armed) {
		dev->trim_armed = true;
		pthread_cond_signal(&dev->trim_wake);
	}
	pthread_mutex_unlock(&dev->trim_lock);
}

static void shadows_let_go(struct b2l_mtl_device *dev, uint64_t now);
static void gone_take(struct b2l_mtl_device *dev);
static void shared_modules_let_go(struct b2l_mtl_device *dev);

static void *
trim_main(void *arg)
{
	struct b2l_mtl_device *dev = arg;
	unsigned said = 0;
	pthread_setname_np("b2l-mtl-trim");
	for (;;) {
		pthread_mutex_lock(&dev->trim_lock);
		while (!dev->trim_armed) {
			pthread_cond_wait(&dev->trim_wake, &dev->trim_lock);
		}
		const int64_t idle = os_time_get_nano() - dev->worked_ns;
		pthread_mutex_unlock(&dev->trim_lock);
		if (idle < TRIM_IDLE_NS) {
			usleep((useconds_t)((TRIM_IDLE_NS - idle) / 1000 + 1000));
			continue;
		}
		/* the room a video's frames were converted in (shadow_fill_ycc), and a texture's pixels copied (linear_room) */
		pthread_mutex_lock(&dev->lock);
		free(dev->ycc_pixels);
		dev->ycc_pixels = NULL;
		dev->ycc_pixels_size = 0;
		free(dev->linear_room);
		dev->linear_room = NULL;
		dev->linear_room_bytes = 0;
		shadows_let_go(dev, now_us());          /* round 139: those of a video that has ended */
		pthread_mutex_unlock(&dev->lock);
		gone_take(dev);
		shared_modules_let_go(dev);
		const size_t bytes = b2l_panfrost_trim(dev->screen);    /* the last: what went above is in its cache */
		pthread_mutex_lock(&dev->trim_lock);
		if (os_time_get_nano() - dev->worked_ns >= TRIM_IDLE_NS) {
			dev->trim_armed = false;        /* nothing since: until there is work again */
		}
		pthread_mutex_unlock(&dev->trim_lock);
		if (bytes >= (1u << 20) && said++ < 8) {
			b2l_drm_note("mtl M4: pid %d idle for 3 s: %zu MB of freed objects given back (Panfrost's cache emptied)",
			    (int)getpid(), bytes >> 20);
		}
	}
	return NULL;
}

static uint32_t
device_max_texture_2d(struct b2l_mtl_device *dev)
{
	(void)dev;
	return 8192;
}

/* The GPU's work so far finished, before the CPU reads what it wrote. */
static void
settle(struct b2l_mtl_device *dev)
{
	struct pipe_fence_handle *fence = NULL;
	dev->pipe->flush(dev->pipe, &fence, 0);
	if (fence != NULL) {
		dev->screen->fence_finish(dev->screen, NULL, fence, OS_TIMEOUT_INFINITE);
		dev->screen->fence_reference(dev->screen, &fence, NULL);
	}
	dev->pending = false;
	dev->gpu_wrote_since = false;
	dev->settled++;
}

/* ---- formats ---- */

static bool
xr_format(uint32_t mtl)
{
	return mtl >= 552 && mtl <= 555;
}

static enum pipe_format
pixel_format(uint32_t mtl)
{
	switch (mtl) {
	case 1: return PIPE_FORMAT_A8_UNORM;
	case 10: return PIPE_FORMAT_R8_UNORM;
	case 11: return PIPE_FORMAT_R8_SRGB;
	case 12: return PIPE_FORMAT_R8_SNORM;
	case 13: return PIPE_FORMAT_R8_UINT;
	case 14: return PIPE_FORMAT_R8_SINT;
	case 20: return PIPE_FORMAT_R16_UNORM;
	case 22: return PIPE_FORMAT_R16_SNORM;
	case 23: return PIPE_FORMAT_R16_UINT;
	case 24: return PIPE_FORMAT_R16_SINT;
	case 25: return PIPE_FORMAT_R16_FLOAT;
	case 30: return PIPE_FORMAT_R8G8_UNORM;
	case 31: return PIPE_FORMAT_R8G8_SRGB;
	case 32: return PIPE_FORMAT_R8G8_SNORM;
	case 33: return PIPE_FORMAT_R8G8_UINT;
	case 34: return PIPE_FORMAT_R8G8_SINT;
	case 40: return PIPE_FORMAT_B5G6R5_UNORM;
	case 42: return PIPE_FORMAT_A4B4G4R4_UNORM;
	case 43: return PIPE_FORMAT_B5G5R5A1_UNORM;
	case 53: return PIPE_FORMAT_R32_UINT;
	case 54: return PIPE_FORMAT_R32_SINT;
	case 55: return PIPE_FORMAT_R32_FLOAT;
	case 60: return PIPE_FORMAT_R16G16_UNORM;
	case 62: return PIPE_FORMAT_R16G16_SNORM;
	case 63: return PIPE_FORMAT_R16G16_UINT;
	case 64: return PIPE_FORMAT_R16G16_SINT;
	case 65: return PIPE_FORMAT_R16G16_FLOAT;
	case 70: return PIPE_FORMAT_R8G8B8A8_UNORM;
	case 71: return PIPE_FORMAT_R8G8B8A8_SRGB;
	case 72: return PIPE_FORMAT_R8G8B8A8_SNORM;
	case 73: return PIPE_FORMAT_R8G8B8A8_UINT;
	case 74: return PIPE_FORMAT_R8G8B8A8_SINT;
	case 80: return PIPE_FORMAT_B8G8R8A8_UNORM;
	case 81: return PIPE_FORMAT_B8G8R8A8_SRGB;
	case 90: return PIPE_FORMAT_R10G10B10A2_UNORM;
	case 91: return PIPE_FORMAT_R10G10B10A2_UINT;
	case 92: return PIPE_FORMAT_R11G11B10_FLOAT;
	case 93: return PIPE_FORMAT_R9G9B9E5_FLOAT;
	case 94: return PIPE_FORMAT_B10G10R10A2_UNORM;
	case 103: return PIPE_FORMAT_R32G32_UINT;
	case 104: return PIPE_FORMAT_R32G32_SINT;
	case 105: return PIPE_FORMAT_R32G32_FLOAT;
	case 110: return PIPE_FORMAT_R16G16B16A16_UNORM;
	case 112: return PIPE_FORMAT_R16G16B16A16_SNORM;
	case 113: return PIPE_FORMAT_R16G16B16A16_UINT;
	case 114: return PIPE_FORMAT_R16G16B16A16_SINT;
	case 115: return PIPE_FORMAT_R16G16B16A16_FLOAT;
	case 123: return PIPE_FORMAT_R32G32B32A32_UINT;
	case 124: return PIPE_FORMAT_R32G32B32A32_SINT;
	case 125: return PIPE_FORMAT_R32G32B32A32_FLOAT;
	/* Round 122 (boot 121): ETC2 and ASTC, which the Mali reads itself. Weather
	 * ended on an 8x8 one it was refused, Photos on a 4x4 one. */
	case 170: return PIPE_FORMAT_ETC2_R11_UNORM;
	case 172: return PIPE_FORMAT_ETC2_R11_SNORM;
	case 174: return PIPE_FORMAT_ETC2_RG11_UNORM;
	case 176: return PIPE_FORMAT_ETC2_RG11_SNORM;
	case 178: return PIPE_FORMAT_ETC2_RGBA8;
	case 179: return PIPE_FORMAT_ETC2_SRGBA8;
	case 180: return PIPE_FORMAT_ETC2_RGB8;
	case 181: return PIPE_FORMAT_ETC2_SRGB8;
	case 182: return PIPE_FORMAT_ETC2_RGB8A1;
	case 183: return PIPE_FORMAT_ETC2_SRGB8A1;
	case 186: return PIPE_FORMAT_ASTC_4x4_SRGB;
	case 187: return PIPE_FORMAT_ASTC_5x4_SRGB;
	case 188: return PIPE_FORMAT_ASTC_5x5_SRGB;
	case 189: return PIPE_FORMAT_ASTC_6x5_SRGB;
	case 190: return PIPE_FORMAT_ASTC_6x6_SRGB;
	case 192: return PIPE_FORMAT_ASTC_8x5_SRGB;
	case 193: return PIPE_FORMAT_ASTC_8x6_SRGB;
	case 194: return PIPE_FORMAT_ASTC_8x8_SRGB;
	case 195: return PIPE_FORMAT_ASTC_10x5_SRGB;
	case 196: return PIPE_FORMAT_ASTC_10x6_SRGB;
	case 197: return PIPE_FORMAT_ASTC_10x8_SRGB;
	case 198: return PIPE_FORMAT_ASTC_10x10_SRGB;
	case 199: return PIPE_FORMAT_ASTC_12x10_SRGB;
	case 200: return PIPE_FORMAT_ASTC_12x12_SRGB;
	case 204: return PIPE_FORMAT_ASTC_4x4;
	case 205: return PIPE_FORMAT_ASTC_5x4;
	case 206: return PIPE_FORMAT_ASTC_5x5;
	case 207: return PIPE_FORMAT_ASTC_6x5;
	case 208: return PIPE_FORMAT_ASTC_6x6;
	case 210: return PIPE_FORMAT_ASTC_8x5;
	case 211: return PIPE_FORMAT_ASTC_8x6;
	case 212: return PIPE_FORMAT_ASTC_8x8;
	case 213: return PIPE_FORMAT_ASTC_10x5;
	case 214: return PIPE_FORMAT_ASTC_10x6;
	case 215: return PIPE_FORMAT_ASTC_10x8;
	case 216: return PIPE_FORMAT_ASTC_10x10;
	case 217: return PIPE_FORMAT_ASTC_12x10;
	case 218: return PIPE_FORMAT_ASTC_12x12;
	/* Round 159: the HDR ones, 222 to 236. The Mali has one way of reading a block that is not sRGB, and it takes
	 * both kinds, each value a half (Panfrost's table: ASTC_2D_HDR). */
	case 222: return PIPE_FORMAT_ASTC_4x4;
	case 223: return PIPE_FORMAT_ASTC_5x4;
	case 224: return PIPE_FORMAT_ASTC_5x5;
	case 225: return PIPE_FORMAT_ASTC_6x5;
	case 226: return PIPE_FORMAT_ASTC_6x6;
	case 228: return PIPE_FORMAT_ASTC_8x5;
	case 229: return PIPE_FORMAT_ASTC_8x6;
	case 230: return PIPE_FORMAT_ASTC_8x8;
	case 231: return PIPE_FORMAT_ASTC_10x5;
	case 232: return PIPE_FORMAT_ASTC_10x6;
	case 233: return PIPE_FORMAT_ASTC_10x8;
	case 234: return PIPE_FORMAT_ASTC_10x10;
	case 235: return PIPE_FORMAT_ASTC_12x10;
	case 236: return PIPE_FORMAT_ASTC_12x12;
	case 250: return PIPE_FORMAT_Z16_UNORM;
	case 252: return PIPE_FORMAT_Z32_FLOAT;
	case 253: return PIPE_FORMAT_S8_UINT;
	case 255: return PIPE_FORMAT_Z24_UNORM_S8_UINT;
	case 260: return PIPE_FORMAT_Z32_FLOAT_S8X24_UINT;
	case 261: return PIPE_FORMAT_X32_S8X24_UINT;    /* the stencil of 260 and of 255, for a view */
	case 262: return PIPE_FORMAT_X24S8_UINT;
	/* Round 124: BGRA10_XR and BGR10_XR and their sRGB ones, drawn with eight
	 * bits and no room above white (see texture_template). */
	case 552: case 554: return PIPE_FORMAT_B8G8R8A8_UNORM;
	case 553: case 555: return PIPE_FORMAT_B8G8R8A8_SRGB;
	default: return PIPE_FORMAT_NONE;   /* A1BGR5, BC */
	}
}

static enum pipe_format
vertex_format(uint32_t mtl)
{
	switch (mtl) {
	case 1: return PIPE_FORMAT_R8G8_UINT;
	case 2: return PIPE_FORMAT_R8G8B8_UINT;
	case 3: return PIPE_FORMAT_R8G8B8A8_UINT;
	case 4: return PIPE_FORMAT_R8G8_SINT;
	case 5: return PIPE_FORMAT_R8G8B8_SINT;
	case 6: return PIPE_FORMAT_R8G8B8A8_SINT;
	case 7: return PIPE_FORMAT_R8G8_UNORM;
	case 8: return PIPE_FORMAT_R8G8B8_UNORM;
	case 9: return PIPE_FORMAT_R8G8B8A8_UNORM;
	case 10: return PIPE_FORMAT_R8G8_SNORM;
	case 11: return PIPE_FORMAT_R8G8B8_SNORM;
	case 12: return PIPE_FORMAT_R8G8B8A8_SNORM;
	case 13: return PIPE_FORMAT_R16G16_UINT;
	case 14: return PIPE_FORMAT_R16G16B16_UINT;
	case 15: return PIPE_FORMAT_R16G16B16A16_UINT;
	case 16: return PIPE_FORMAT_R16G16_SINT;
	case 17: return PIPE_FORMAT_R16G16B16_SINT;
	case 18: return PIPE_FORMAT_R16G16B16A16_SINT;
	case 19: return PIPE_FORMAT_R16G16_UNORM;
	case 20: return PIPE_FORMAT_R16G16B16_UNORM;
	case 21: return PIPE_FORMAT_R16G16B16A16_UNORM;
	case 22: return PIPE_FORMAT_R16G16_SNORM;
	case 23: return PIPE_FORMAT_R16G16B16_SNORM;
	case 24: return PIPE_FORMAT_R16G16B16A16_SNORM;
	case 25: return PIPE_FORMAT_R16G16_FLOAT;
	case 26: return PIPE_FORMAT_R16G16B16_FLOAT;
	case 27: return PIPE_FORMAT_R16G16B16A16_FLOAT;
	case 28: return PIPE_FORMAT_R32_FLOAT;
	case 29: return PIPE_FORMAT_R32G32_FLOAT;
	case 30: return PIPE_FORMAT_R32G32B32_FLOAT;
	case 31: return PIPE_FORMAT_R32G32B32A32_FLOAT;
	case 32: return PIPE_FORMAT_R32_SINT;
	case 33: return PIPE_FORMAT_R32G32_SINT;
	case 34: return PIPE_FORMAT_R32G32B32_SINT;
	case 35: return PIPE_FORMAT_R32G32B32A32_SINT;
	case 36: return PIPE_FORMAT_R32_UINT;
	case 37: return PIPE_FORMAT_R32G32_UINT;
	case 38: return PIPE_FORMAT_R32G32B32_UINT;
	case 39: return PIPE_FORMAT_R32G32B32A32_UINT;
	case 40: return PIPE_FORMAT_R10G10B10A2_SNORM;
	case 41: return PIPE_FORMAT_R10G10B10A2_UNORM;
	case 42: return PIPE_FORMAT_B8G8R8A8_UNORM;
	case 45: return PIPE_FORMAT_R8_UINT;
	case 46: return PIPE_FORMAT_R8_SINT;
	case 47: return PIPE_FORMAT_R8_UNORM;
	case 48: return PIPE_FORMAT_R8_SNORM;
	case 49: return PIPE_FORMAT_R16_UINT;
	case 50: return PIPE_FORMAT_R16_SINT;
	case 51: return PIPE_FORMAT_R16_UNORM;
	case 52: return PIPE_FORMAT_R16_SNORM;
	case 53: return PIPE_FORMAT_R16_FLOAT;
	case 54: return PIPE_FORMAT_R11G11B10_FLOAT;
	case 55: return PIPE_FORMAT_R9G9B9E5_FLOAT;
	default: return PIPE_FORMAT_NONE;
	}
}

/* ---- buffers ---- */

/* Round 143: the numbers that argument buffers name buffers, textures and samplers with (b2l_argbuf.h).
 * An object's destroy function takes its own back first and frees it only after the device's lock: what a
 * command buffer that runs (under that lock) has found here stays until it is done. */
static struct b2l_handles handles = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* `object`'s number, given at the first request and kept in *handle. */
static uint32_t
handle_of(uint32_t *handle, enum b2l_handle_kind kind, void *object)
{
	uint32_t have = __atomic_load_n(handle, __ATOMIC_ACQUIRE);
	if (have != 0) {
		return have;
	}
	const uint32_t made = b2l_handle_new(&handles, kind, object);
	if (made != 0 && !__atomic_compare_exchange_n(handle, &have, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		b2l_handle_free(&handles, made);        /* another thread was first */
		return have;
	}
	return made;
}

struct b2l_mtl_buffer {
	struct obj base;
	struct b2l_mtl_device *dev;
	struct pipe_resource *res;
	struct pipe_transfer *transfer;
	uint8_t *map;
	uint64_t length;
	/* Boot 99: newBufferWithBytesNoCopy's memory (buffer_share). Core
	 * Animation wraps images that other processes draw with the CPU (the
	 * status bar's clock from SpringBoard, Settings' labels) and puts textures
	 * on them; the copy made once at creation showed rows from before and
	 * after the drawing, as streaks, and never the next drawing. The caller's
	 * memory is now the contents: the CPU reads it, and the GPU's copy (map) is
	 * brought in step before each command buffer that uses the buffer. */
	const uint8_t *source;
	/* Round 116: made by buffer_new_shared, its GPU copy (res, map) only once
	 * the GPU uses it as a buffer (buffer_ready); counted in alive_lazy_* until then. */
	bool lazy;
	uint64_t born_us;
	struct b2l_mtl_buffer *census_prev, *census_next;
	uint32_t handle;                /* round 143: handle_of */
	uint64_t in_step;               /* the command buffer (dev->serial) that last looked at the caller's memory */
	/* Round 144: the bytes of a shared buffer that the GPU has written in its copy and the caller does not see
	 * yet (buffer_wrote): on dev->wrote while wrote_to is not 0. */
	uint64_t wrote_from, wrote_to;
	struct b2l_mtl_buffer *wrote_next;
	uint64_t gpu_wrote;             /* round 179: dev->settled + 1 when a shader wrote it: not waited for while that is so */
	bool on_surface;                /* round 179: buffer_on_surface */
	void (*over)(void *context);    /* round 144: buffer_on_release */
	void *over_context;
};

/*
 * Round 116 (boot 115): backboardd held 1500 textures (391-430 MB) and 350
 * buffers (200-213 MB) when the GPU's address range ran out, and the log could
 * not say which, nor whether something was never let go. Every texture with
 * storage of its own and every buffer is on a list; census_say groups them
 * (textures by size, format, levels and kind; buffers by kind and size class)
 * and logs the largest groups with their count, megabytes and age: at the first
 * refusal and every 500th, and when the live total passes 512 MB and every
 * 256 MB after.
 */
static pthread_mutex_t census_lock = PTHREAD_MUTEX_INITIALIZER;
static struct b2l_mtl_texture *census_textures;
static struct b2l_mtl_buffer *census_buffers;
static void census_say(const char *why);

static void
census_grew(void)
{
	static uint64_t next_mark = 512ull << 20;
	const uint64_t total = __atomic_load_n(&alive_texture_bytes, __ATOMIC_RELAXED) +
	    __atomic_load_n(&alive_buffer_bytes, __ATOMIC_RELAXED);
	uint64_t mark = __atomic_load_n(&next_mark, __ATOMIC_RELAXED);
	if (total < mark || !__atomic_compare_exchange_n(&next_mark, &mark, mark + (256ull << 20), false,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
		return;
	}
	char why[64];
	snprintf(why, sizeof(why), "alive past %llu MB", (unsigned long long)(mark >> 20));
	census_say(why);
}

/* What the CPU reads and writes of a buffer: the caller's memory when it was
 * shared (buffer_share), else the GPU copy's mapping. */
static uint8_t *
buffer_cpu(const struct b2l_mtl_buffer *b)
{
	return b->source != NULL ? (uint8_t *)(uintptr_t)b->source : b->map;
}

static void
census_buffer(struct b2l_mtl_buffer *b, bool add)
{
	pthread_mutex_lock(&census_lock);
	if (add) {
		b->born_us = now_us();
		b->census_next = census_buffers;
		if (census_buffers != NULL) {
			census_buffers->census_prev = b;
		}
		census_buffers = b;
	} else {
		if (b->census_prev != NULL) {
			b->census_prev->census_next = b->census_next;
		} else {
			census_buffers = b->census_next;
		}
		if (b->census_next != NULL) {
			b->census_next->census_prev = b->census_prev;
		}
	}
	pthread_mutex_unlock(&census_lock);
}

/*
 * Round 144: the GPU writes [from, to) of a buffer. A shared (NoCopy) one's
 * contents are the caller's memory, and what the GPU wrote stayed in its copy:
 * the caller read what was there before, and the next command buffer took that
 * back over the copy. Under dev->lock.
 */
static void
buffer_wrote(struct b2l_mtl_buffer *b, uint64_t from, uint64_t to)
{
	to = MIN2(to, b->length);
	if (b->source == NULL || b->map == NULL || from >= to) {
		return;
	}
	if (b->wrote_to == 0) {
		b->wrote_next = b->dev->wrote;
		b->dev->wrote = b;
		b->wrote_from = from;
		b->wrote_to = to;
	} else {
		b->wrote_from = MIN2(b->wrote_from, from);
		b->wrote_to = MAX2(b->wrote_to, to);
	}
}

/* Those bytes into the callers' memory. Under dev->lock, the GPU done with them (settle). Only the pieces that
 * differ: a shader's range goes to the buffer's end whatever it wrote, the caller may be writing elsewhere in it,
 * and a file mapped for reading only takes no write. */
static void
buffers_give_back(struct b2l_mtl_device *dev)
{
	while (dev->wrote != NULL) {
		struct b2l_mtl_buffer *b = dev->wrote;
		dev->wrote = b->wrote_next;
		for (uint64_t at = b->wrote_from, n; at < b->wrote_to; at += n) {
			n = MIN2(b->wrote_to - at, 4096);
			if (memcmp(buffer_cpu(b) + at, b->map + at, (size_t)n) != 0) {
				memcpy(buffer_cpu(b) + at, b->map + at, (size_t)n);
			}
		}
		static unsigned given;
		if (given < 8) {
			given++;
			b2l_drm_note("mtl: bytes %llu to %llu of a shared buffer of %llu, written by the GPU, given back to its "
			    "owner", (unsigned long long)b->wrote_from, (unsigned long long)b->wrote_to,
			    (unsigned long long)b->length);
		}
		b->wrote_from = b->wrote_to = 0;
		b->wrote_next = NULL;
	}
}

/*
 * Round 144: a texture or a buffer that nobody holds any more goes under
 * dev->lock, which a command buffer in progress has until the GPU has finished
 * it. Whoever let go of one waited there for up to a frame of the GPU: often
 * the completion queue, where Core Animation's handlers release the images of
 * one frame while the next is drawn, with that frame's other handlers behind
 * them. Now one that cannot have the lock at once leaves it on a list, which
 * is looked at after each command buffer, at each new or released texture or
 * buffer, and when the process has been idle. `locked` is called with the
 * lock, `last` without it.
 */
static void
gone_take(struct b2l_mtl_device *dev)
{
	while (__atomic_load_n(&dev->gone, __ATOMIC_SEQ_CST) != NULL && pthread_mutex_trylock(&dev->lock) == 0) {
		struct obj *list = __atomic_exchange_n(&dev->gone, NULL, __ATOMIC_SEQ_CST);
		for (struct obj *o = list; o != NULL; o = o->gone_next) {
			o->gone_locked(o);
		}
		pthread_mutex_unlock(&dev->lock);
		while (list != NULL) {
			struct obj *o = list;
			list = o->gone_next;
			o->gone_last(o);
		}
	}
}

static void
gone_put(struct b2l_mtl_device *dev, struct obj *o, void (*locked)(void *), void (*last)(void *))
{
	o->gone_locked = locked;
	o->gone_last = last;
	o->gone_next = __atomic_load_n(&dev->gone, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(&dev->gone, &o->gone_next, o, true, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
	}
	gone_take(dev);
	device_worked(dev);             /* its memory is Panfrost's to keep now: trim_main */
	if (__atomic_load_n(&dev->gone, __ATOMIC_RELAXED) != NULL) {
		static unsigned left;
		const unsigned n = __atomic_add_fetch(&left, 1, __ATOMIC_RELAXED);
		if (n == 1 || n == 100 || n % 5000 == 0) {
			b2l_drm_detail("mtl: %u textures and buffers let go of with the device busy, left for later (each waited for "
			    "the GPU before round 144)", n);
		}
	}
}

static void
buffer_gone_locked(void *self)
{
	struct b2l_mtl_buffer *b = self;
	for (struct b2l_mtl_buffer **at = &b->dev->wrote; *at != NULL; at = &(*at)->wrote_next) {
		if (*at == b) {
			*at = b->wrote_next;
			break;
		}
	}
	if (b->transfer != NULL) {
		pipe_buffer_unmap(b->dev->pipe, b->transfer);
	}
	if (b->res != NULL && b->map != NULL) {
		alive_add(&alive_buffers, &alive_buffer_bytes, -1, -(int64_t)b->length);
	} else if (b->lazy) {
		alive_add(&alive_lazy_buffers, &alive_lazy_bytes, -1, -(int64_t)b->length);
	}
	pipe_resource_reference(&b->res, NULL);
}

static void
buffer_gone_last(void *self)
{
	struct b2l_mtl_buffer *b = self;
	if (b->over != NULL) {
		b->over(b->over_context);       /* the caller's memory is the caller's alone again */
	}
	free(b);
}

static void
buffer_destroy(void *self)
{
	struct b2l_mtl_buffer *b = self;
	b2l_handle_free(&handles, b->handle);
	census_buffer(b, false);
	gone_put(b->dev, &b->base, buffer_gone_locked, buffer_gone_last);
}

/* Version 12 (round 144). */
static void
buffer_on_release(struct b2l_mtl_buffer *b, void (*over)(void *context), void *context)
{
	b->over = over;
	b->over_context = context;
}

/* Version 19 (round 179). */
static void
buffer_on_surface(struct b2l_mtl_buffer *b)
{
	b->on_surface = true;
}

/* A buffer's GPU copy: a resource mapped for good (not filled). Under
 * dev->lock; false with the reason, the buffer left without one. */
static bool
buffer_gpu_locked(struct b2l_mtl_buffer *b, char *why, size_t why_size)
{
	struct b2l_mtl_device *dev = b->dev;
	const unsigned size = (unsigned)align64(b->length, 16);
	struct pipe_resource t;
	memset(&t, 0, sizeof(t));
	t.target = PIPE_BUFFER;
	t.format = PIPE_FORMAT_R8_UNORM;
	t.width0 = size;
	t.height0 = 1;
	t.depth0 = 1;
	t.array_size = 1;
	/* Not PIPE_BIND_INDEX_BUFFER: Panfrost keeps a min/max cache for those
	 * that writes through -contents would leave stale (M2b decides). */
	t.bind = PIPE_BIND_VERTEX_BUFFER | PIPE_BIND_CONSTANT_BUFFER | PIPE_BIND_SHADER_BUFFER;
	t.usage = PIPE_USAGE_DEFAULT;
	t.flags = PIPE_RESOURCE_FLAG_MAP_PERSISTENT | PIPE_RESOURCE_FLAG_MAP_COHERENT;
	/* Round 116: refused, the GPU's work so far is finished (what it
	 * held goes back to Panfrost's cache, which a failing create empties)
	 * and the create tried once more. */
	for (unsigned attempt = 0; attempt < 2 && b->map == NULL; attempt++) {
		if (attempt == 1) {
			settle(dev);
		}
		b->res = dev->screen->resource_create(dev->screen, &t);
		if (b->res != NULL) {
			b->map = pipe_buffer_map_range(dev->pipe, b->res, 0, size,
			    PIPE_MAP_READ | PIPE_MAP_WRITE | PIPE_MAP_PERSISTENT | PIPE_MAP_COHERENT |
			    PIPE_MAP_UNSYNCHRONIZED, &b->transfer);
		}
		if (b->map == NULL) {
			say(why, why_size, "%s for %u bytes", b->res == NULL ? "no resource" : "no mapping", size);
			if (b->transfer != NULL) {
				pipe_buffer_unmap(dev->pipe, b->transfer);
				b->transfer = NULL;
			}
			pipe_resource_reference(&b->res, NULL);
		} else if (attempt == 1) {
			b2l_drm_note("mtl: a buffer of %u bytes made on the second try, after the GPU finished its work", size);
		}
	}
	if (b->map == NULL) {
		static unsigned refused;
		const unsigned n = __atomic_add_fetch(&refused, 1, __ATOMIC_RELAXED);
		if (n == 1 || n % 500 == 0) {
			char what[64];
			snprintf(what, sizeof(what), "a buffer of %u bytes refused (%u so far)", size, n);
			census_say(what);
		}
		return false;
	}
	alive_add(&alive_buffers, &alive_buffer_bytes, 1, (int64_t)b->length);
	return true;
}

static struct b2l_mtl_buffer *
buffer_new(struct b2l_mtl_device *dev, uint64_t length, const void *bytes, char *why, size_t why_size)
{
	if (length == 0 || length > (256ull << 20)) {
		say(why, why_size, "length %llu (1 byte to 256 MB)", (unsigned long long)length);
		return NULL;
	}
	struct b2l_mtl_buffer *b = calloc(1, sizeof(*b));
	if (b == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&b->base, buffer_destroy);
	b->dev = dev;
	b->length = length;
	census_buffer(b, true);
	const uint64_t b0 = now_us();
	unsigned size = (unsigned)align64(length, 16);
	gone_take(dev);
	pthread_mutex_lock(&dev->lock);
	const bool made = buffer_gpu_locked(b, why, why_size);
	pthread_mutex_unlock(&dev->lock);
	if (!made) {
		obj_unref(b);
		return NULL;
	}
	census_grew();
	if (bytes != NULL) {
		memcpy(b->map, bytes, (size_t)length);
		if (size > length) {
			memset(b->map + length, 0, size - (size_t)length);
		}
	} else {
		memset(b->map, 0, size);
	}
	stall_add(STALL_BUFFER, now_us() - b0);
	return b;
}

static void *
buffer_contents(struct b2l_mtl_buffer *b)
{
	return b != NULL ? buffer_cpu(b) : NULL;
}

/* Version 5: the buffer's contents are the caller's memory from now on. */
static void
buffer_share(struct b2l_mtl_buffer *b, const void *bytes)
{
	if (b != NULL && bytes != NULL) {
		b->source = bytes;
	}
}

/*
 * Version 6 (round 116, boot 115): Core Animation gives every image it draws
 * as a NoCopy buffer with a linear texture on it (QuartzCore's
 * MetalContext::copy_image_to_texture) and keeps both while the image lives.
 * Each one had a GPU copy of its own that nothing on the GPU read, besides the
 * texture: about 200 MB in backboardd when the GPU's addresses ran out. The
 * buffer is now the caller's memory alone until the GPU uses it as a buffer
 * (buffer_ready); its linear texture reads the caller's memory.
 */
static struct b2l_mtl_buffer *
buffer_new_shared(struct b2l_mtl_device *dev, uint64_t length, const void *bytes, char *why, size_t why_size)
{
	if (length == 0 || length > (256ull << 20) || bytes == NULL) {
		say(why, why_size, "length %llu (1 byte to 256 MB) of %s memory", (unsigned long long)length,
		    bytes == NULL ? "no" : "the caller's");
		return NULL;
	}
	struct b2l_mtl_buffer *b = calloc(1, sizeof(*b));
	if (b == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&b->base, buffer_destroy);
	b->dev = dev;
	b->length = length;
	b->source = bytes;
	b->lazy = true;
	census_buffer(b, true);
	alive_add(&alive_lazy_buffers, &alive_lazy_bytes, 1, (int64_t)length);
	return b;
}

/* Before the GPU uses a buffer as one: a shared buffer without a copy gets
 * it, filled from the caller's memory. Under dev->lock. false: none (the
 * buffer is bound as nothing, its copy or fill skipped). */
static unsigned lazy_made, lazy_refused;
static bool
buffer_ready(struct b2l_mtl_buffer *b)
{
	if (b == NULL || b->res != NULL) {
		return b != NULL;
	}
	if (b->source == NULL) {
		return false;
	}
	char why[96] = "";
	if (!buffer_gpu_locked(b, why, sizeof(why))) {
		if (++lazy_refused <= 8) {
			b2l_drm_note("mtl: a shared buffer of %llu bytes used by the GPU: no copy for it (%s)",
			    (unsigned long long)b->length, why);
		}
		return false;
	}
	const size_t size = (size_t)align64(b->length, 16);
	memcpy(b->map, b->source, (size_t)b->length);
	if (size > b->length) {
		memset(b->map + b->length, 0, size - (size_t)b->length);
	}
	if (b->lazy) {
		alive_add(&alive_lazy_buffers, &alive_lazy_bytes, -1, -(int64_t)b->length);
		b->lazy = false;
	}
	if (++lazy_made <= 8) {
		b2l_drm_detail("mtl: a shared buffer of %llu bytes used by the GPU as a buffer: its copy made (%u so far)",
		    (unsigned long long)b->length, lazy_made);
	}
	return true;
}

/* Before the GPU reads a shared buffer: its copy brought in step (whole, when
 * it differs). Under dev->lock. Since round 148 the GPU may still be reading
 * the copy for the command buffer before this one: what differs is what the
 * caller has written since, and Metal lets nobody write what the GPU still
 * needs; the rest is written over with itself. (A copy the GPU writes is never
 * in use here: work_leave.) */
static unsigned shared_refreshes, shared_unchanged;
static void
buffer_refresh(struct b2l_mtl_buffer *b)
{
	if (b == NULL || b->source == NULL) {
		return;
	}
	if (b->on_surface && b->dev->pending) {
		settle(b->dev);         /* what the GPU still draws may be this memory */
	}
	if (b->map == NULL) {
		buffer_ready(b);        /* round 116: made now, from the caller's memory */
		return;
	}
	if (memcmp(b->map, b->source, (size_t)b->length) == 0) {
		shared_unchanged++;
		return;
	}
	memcpy(b->map, b->source, (size_t)b->length);
	shared_refreshes++;
}

/*
 * Round 179: before an encoder of a command buffer that uses buffers over surfaces (buffer_on_surface). The encoder before it
 * may have written one of them, which is in the GPU's copy and not in the surface, or drawn into a texture of the surface,
 * which is not in the copy. The GPU finishes, the one goes back, the other is taken.
 */
#define SURFACE_BUFFERS 16
static void
surface_buffers_meet(struct b2l_mtl_device *dev, struct b2l_mtl_buffer *const *b, unsigned count)
{
	if (count == 0 || !dev->pending) {
		return;
	}
	settle(dev);
	buffers_give_back(dev);
	for (unsigned i = 0; i < count; i++) {
		buffer_refresh(b[i]);
	}
}

static uint64_t
buffer_length(struct b2l_mtl_buffer *b)
{
	return b != NULL ? b->length : 0;
}

/* Version 11 (round 143): -[MTLBuffer gpuAddress], what an argument buffer holds for it. */
static uint64_t
buffer_address(struct b2l_mtl_buffer *b)
{
	return b != NULL ? b2l_handle_address(handle_of(&b->handle, B2L_HANDLE_BUFFER, b), 0) : 0;
}

static void
buffer_release(struct b2l_mtl_buffer *b)
{
	obj_unref(b);
}

/* ---- textures ---- */

struct b2l_mtl_texture {
	struct obj base;
	struct b2l_mtl_device *dev;
	struct pipe_resource *res;
	enum pipe_format format;
	struct b2l_mtl_texture_desc desc;
	IOSurfaceRef surface;           /* retained, for an imported surface */
	struct pipe_sampler_view *view; /* made when a draw first samples it */
	/* M2b: a view (texture_view_new) shares its parent's resource from these
	 * level and layer offsets; a texture of its own has them at 0. */
	unsigned first_level, levels, first_layer, layers;
	enum pipe_texture_target target;
	/* M4 (boot 83): a texture on a buffer's memory (newLinearTexture...),
	 * held: its own storage, filled from the buffer before each command
	 * buffer that uses it and written back after one that draws into it. */
	struct b2l_mtl_buffer *linear_buffer;
	uint64_t linear_offset, linear_row;
	/* M4 (boot 86): the pixels last copied in or out, as a number (b2l_same.h; a
	 * copy of them until round 151); a command buffer copies the buffer in only
	 * when it is another one (832 x 466 BGRA8 is 1.5 MB at every command buffer
	 * otherwise). */
	struct b2l_same linear_same;
	size_t linear_packed_row;
	bool linear_filled;             /* round 137: the storage holds the pixels that linear_same says */
	uint64_t own_bytes;             /* M4 (boot 91): counted in alive_texture_bytes */
	bool cpu_tiled;                 /* made without AFBC, for the CPU's writes */
	/* Round 124 (boot 123): MTLPixelFormatStencil8 as an attachment, kept as
	 * Z24S8 with the stencil in the top byte (stencil8_rows). */
	bool stencil8;
	/* Round 116: on the census list while own_bytes counts (census_say). */
	uint64_t born_us;
	struct b2l_mtl_texture *census_prev, *census_next;
	char label[40];                 /* round 121: Core Animation's name for it, under census_lock */
	/* Round 136 (b2l_turn.h): a texture asked for with a rotation: this one is the picture as the caller draws
	 * it, turn_into (held) the texture over the surface, written from it at the end of a command buffer. A view
	 * of the picture holds it (turn_root), so that what is drawn through the view gets there too. */
	struct b2l_mtl_texture *turn_into, *turn_root;
	uint32_t handle;                /* round 143: handle_of */
	uint64_t in_step;               /* a texture on a buffer: as b2l_mtl_buffer's */
};

static void
texture_whole(struct b2l_mtl_texture *t)
{
	t->first_level = 0;
	t->levels = t->res->last_level + 1;
	t->first_layer = 0;
	t->layers = t->res->target == PIPE_TEXTURE_3D ? 1 : t->res->array_size;
	t->target = t->res->target;
}

/* A level a command names, in the resource. */
static unsigned
texture_level(const struct b2l_mtl_texture *t, uint32_t level)
{
	return t->first_level + level;
}

static void
census_texture(struct b2l_mtl_texture *t, bool add)
{
	pthread_mutex_lock(&census_lock);
	if (add) {
		t->born_us = now_us();
		t->census_next = census_textures;
		if (census_textures != NULL) {
			census_textures->census_prev = t;
		}
		census_textures = t;
	} else {
		if (t->census_prev != NULL) {
			t->census_prev->census_next = t->census_next;
		} else {
			census_textures = t->census_next;
		}
		if (t->census_next != NULL) {
			t->census_next->census_prev = t->census_prev;
		}
	}
	pthread_mutex_unlock(&census_lock);
}

/* Round 136: a turned texture's picture goes. Under dev->lock. */
static void
turned_forget(struct b2l_mtl_texture *t)
{
	for (unsigned i = 0; t->turn_into != NULL && i < ARRAY_SIZE(t->dev->turned); i++) {
		if (t->dev->turned[i].picture == t) {
			t->dev->turned[i].picture = NULL;
			t->dev->turned[i].drawn = false;
			t->dev->turned_count--;
		}
	}
}

static void
texture_gone_locked(void *self)
{
	struct b2l_mtl_texture *t = self;
	turned_forget(t);
	pipe_sampler_view_reference(&t->view, NULL);
	pipe_resource_reference(&t->res, NULL);
}

static void
texture_gone_last(void *self)
{
	struct b2l_mtl_texture *t = self;
	if (t->own_bytes != 0) {
		alive_add(&alive_textures, &alive_texture_bytes, -1, -(int64_t)t->own_bytes);
	}
	if (t->cpu_tiled) {
		__atomic_sub_fetch(&cpu_tiled_textures, 1, __ATOMIC_RELAXED);
	}
	if (t->surface != NULL) {
		CFRelease(t->surface);
	}
	obj_unref(t->linear_buffer);    /* after the lock: a buffer takes it to go */
	obj_unref(t->turn_into);
	obj_unref(t->turn_root);
	free(t);
}

static void
texture_destroy(void *self)
{
	struct b2l_mtl_texture *t = self;
	b2l_handle_free(&handles, t->handle);
	if (t->own_bytes != 0) {
		census_texture(t, false);
	}
	gone_put(t->dev, &t->base, texture_gone_locked, texture_gone_last);
}

static bool
texture_template(const struct b2l_mtl_texture_desc *d, struct pipe_resource *t, char *why, size_t why_size)
{
	memset(t, 0, sizeof(*t));
	t->format = pixel_format(d->pixel_format);
	if (t->format == PIPE_FORMAT_NONE) {
		say(why, why_size, "pixel format %u not handled", d->pixel_format);
		return false;
	}
	/* What draws into an XR format and what reads it back both go through here;
	 * what the CPU or another process fills one with does not, and would be
	 * taken for something else. */
	if (xr_format(d->pixel_format) && !(d->usage & 4)) {
		say(why, why_size, "pixel format %u only as a render target", d->pixel_format);
		return false;
	}
	unsigned layers = MAX2(d->array_length, 1);
	t->width0 = MAX2(d->width, 1);
	t->height0 = MAX2(d->height, 1);
	t->depth0 = 1;
	t->array_size = 1;
	switch (d->type) {
	case 0: t->target = PIPE_TEXTURE_1D; t->height0 = 1; break;
	case 1: t->target = PIPE_TEXTURE_1D_ARRAY; t->height0 = 1; t->array_size = layers; break;
	case 2: case 4: t->target = PIPE_TEXTURE_2D; break;
	case 3: case 8: t->target = PIPE_TEXTURE_2D_ARRAY; t->array_size = layers; break;
	case 5: t->target = PIPE_TEXTURE_CUBE; t->array_size = 6; break;
	case 6: t->target = PIPE_TEXTURE_CUBE_ARRAY; t->array_size = 6 * layers; break;
	case 7: t->target = PIPE_TEXTURE_3D; t->depth0 = MAX2(d->depth, 1); break;
	default:
		say(why, why_size, "texture type %u not handled", d->type);
		return false;
	}
	t->last_level = d->mip_levels > 1 ? d->mip_levels - 1 : 0;
	/* Two samples are four here (Panfrost does 4, 8 and 16 on this GPU): the texture still says two to who asks. */
	t->nr_samples = d->sample_count > 2 ? d->sample_count : d->sample_count == 2 ? 4 : 0;
	t->nr_storage_samples = t->nr_samples;
	t->usage = PIPE_USAGE_DEFAULT;
	bool zs = util_format_is_depth_or_stencil(t->format);
	/*
	 * Round 124 (boot 123): Panfrost draws into no S8 alone ("the gallium
	 * driver doesn't handle this correctly"), and RenderBox clips what it
	 * draws with one. Refused, it asks again without end: the widgets stayed
	 * black and their renderer used a core, Photos stopped for good at its
	 * share sheet, and the log got 150000 lines in three minutes. The stencil
	 * of a Z24S8 is the same eight bits for every draw.
	 */
	if (t->format == PIPE_FORMAT_S8_UINT && (d->usage == 0 || (d->usage & 4))) {
		t->format = PIPE_FORMAT_Z24_UNORM_S8_UINT;
	}
	t->bind = PIPE_BIND_SAMPLER_VIEW;
	if (util_format_is_compressed(t->format)) {
		return true;            /* only read, whatever the usage says */
	}
	/* MTLTextureUsageUnknown (0) allows everything */
	if (d->usage == 0 || (d->usage & 4)) {
		t->bind |= zs ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET;
	}
	if ((d->usage == 0 || (d->usage & 2)) && !zs) {
		t->bind |= PIPE_BIND_SHADER_IMAGE;
	}
	return true;
}

/*
 * Round 121 (boot 120): what the textures and buffers of this process may hold
 * before a texture is refused here. The kernel's limit (B2LMali.cpp) is above
 * it, so Mesa's own objects (a third as much again in boot 120) still find
 * room: a texture refused is one Core Animation does without, a refused batch
 * pool was a NULL pointer in Mesa and the end of backboardd.
 */
#define TEXTURE_BUDGET (1792ull << 20)

static bool
budget_has(const struct pipe_resource *templat)
{
	const uint64_t bytes = resource_bytes(templat);
	return bytes <= 65536 || __atomic_load_n(&alive_texture_bytes, __ATOMIC_RELAXED) +
	    __atomic_load_n(&alive_buffer_bytes, __ATOMIC_RELAXED) + bytes <= TEXTURE_BUDGET;
}

/*
 * Round 131 (boot 131): a texture the CPU fills, as it is made. An iPhone's reads zero, new memory from the
 * kernel; this one's memory is Panfrost's, from its cache of what was freed, and held what it held: the parts an
 * app never writes (the gutters of an atlas of glyphs, a texture filled a piece at a time) drew that. The small
 * ones are written with zeroes here (b2l_written.h), a layer of a level at a time, the way replaceRegion writes.
 * Under dev->lock.
 */
static void
texture_born_locked(struct b2l_mtl_texture *t)
{
	const struct pipe_resource *r = t->res;
	const unsigned pixel = util_format_get_blocksize(t->format);
	if (!t->cpu_tiled || !b2l_written_blank_wanted(resource_bytes(r), util_format_is_compressed(t->format),
	    r->nr_samples)) {
		return;
	}
	const uint64_t z0 = now_us();
	uint8_t *zeroes = calloc((size_t)r->width0 * r->height0, pixel);
	if (zeroes == NULL) {
		return;
	}
	struct pipe_context *pipe = t->dev->pipe;
	for (unsigned level = 0; level <= r->last_level; level++) {
		const unsigned w = u_minify(r->width0, level), h = u_minify(r->height0, level);
		const unsigned layers = r->target == PIPE_TEXTURE_3D ? u_minify(r->depth0, level) : MAX2(r->array_size, 1);
		for (unsigned z = 0; z < layers; z++) {
			struct pipe_box box;
			u_box_3d(0, 0, (int)z, (int)w, (int)h, 1, &box);
			pipe->texture_subdata(pipe, t->res, level, PIPE_MAP_WRITE, &box, zeroes, w * pixel,
			    (uintptr_t)w * pixel * h);
		}
	}
	static unsigned blanked;
	static uint64_t blanked_us;
	const uint64_t all_us = __atomic_add_fetch(&blanked_us, now_us() - z0, __ATOMIC_RELAXED);
	const unsigned n = __atomic_add_fetch(&blanked, 1, __ATOMIC_RELAXED);
	if (n <= 4 || n % 500 == 0) {
		b2l_drm_detail("mtl M4: a new %s %ux%u written with zeroes, as an iPhone's reads (%u so far, %llu ms in all)",
		    util_format_short_name(t->format), r->width0, r->height0, n, (unsigned long long)(all_us / 1000));
	}
	free(zeroes);
}

static struct b2l_mtl_texture *
texture_new_bind(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, unsigned extra_bind,
    char *why, size_t why_size)
{
	struct pipe_resource templat;
	if (!texture_template(desc, &templat, why, why_size)) {
		return NULL;
	}
	templat.bind |= extra_bind;
	struct b2l_mtl_texture *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&t->base, texture_destroy);
	t->dev = dev;
	t->format = templat.format;
	t->desc = *desc;
	t->stencil8 = desc->pixel_format == 253 && templat.format != PIPE_FORMAT_S8_UINT;
	const uint64_t c0 = now_us();
	gone_take(dev);         /* their memory first */
	pthread_mutex_lock(&dev->lock);
	/* A usage the Mali cannot give (an image of this format, say) is dropped
	 * rather than refusing the texture: CA asks for ShaderWrite broadly. */
	unsigned samples = MAX2(templat.nr_samples, 1);
	if ((templat.bind & PIPE_BIND_SHADER_IMAGE) &&
	    !dev->screen->is_format_supported(dev->screen, templat.format, templat.target, samples, samples,
	    templat.bind)) {
		templat.bind &= ~PIPE_BIND_SHADER_IMAGE;
	}
	/* M4: generateMipmapsForTexture: draws each level (util_gen_mipmap's
	 * blits), so a texture of several levels is a render target where the
	 * format can be one, whatever its usage says. */
	if (templat.last_level > 0 && !(templat.bind & (PIPE_BIND_RENDER_TARGET | PIPE_BIND_DEPTH_STENCIL)) &&
	    !util_format_is_depth_or_stencil(templat.format) &&
	    dev->screen->is_format_supported(dev->screen, templat.format, templat.target, samples, samples,
	    templat.bind | PIPE_BIND_RENDER_TARGET)) {
		templat.bind |= PIPE_BIND_RENDER_TARGET;
	}
	if (!dev->screen->is_format_supported(dev->screen, templat.format, templat.target, samples, samples,
	    templat.bind)) {
		pthread_mutex_unlock(&dev->lock);
		say(why, why_size, "%s %s, %u samples, bind 0x%x not supported by Panfrost",
		    util_format_short_name(templat.format), desc->type == 7 ? "3D" : "2D", samples, templat.bind);
		free(t);
		return NULL;
	}
	/*
	 * M4 (boot 91): a texture the CPU fills (Shared or Managed storage) and
	 * never renders into is not made AFBC. Each replaceRegion of an AFBC
	 * texture goes through a staging texture of GPU memory and a blit job
	 * (panfrost_ptr_map/unmap), which is what ran out under Photos'
	 * thumbnails.
	 *
	 * Boots 92-93: made linear (PIPE_BIND_CONST_BW) they came with small
	 * glitches the boots before had not: text such as the home screen's
	 * search label drawn as repeated bands of its first rows. Now they are
	 * asked for in 16x16 u-interleaved tiles, the layout these formats had
	 * before when AFBC did not take them: replaceRegion tiles on the CPU
	 * (a malloc'd copy, no GPU memory, no blit job). A render target added
	 * above for generateMipmaps draws into tiled levels.
	 */
	const uint64_t tiled = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;
	const bool flat = templat.target == PIPE_TEXTURE_2D || templat.target == PIPE_TEXTURE_RECT ||
	    templat.target == PIPE_TEXTURE_2D_ARRAY || templat.target == PIPE_TEXTURE_CUBE;
	if (desc->storage_mode <= 1 && desc->usage != 0 && !(desc->usage & 4) &&
	    !(templat.bind & (PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_LINEAR | PIPE_BIND_SHADER_IMAGE)) && flat &&
	    templat.width0 >= 2 && templat.height0 >= 2 && dev->screen->resource_create_with_modifiers != NULL) {
		t->cpu_tiled = true;
	}
	/* Round 124: Panfrost reads the stencil of an AFBC Z24S8 only after
	 * unpacking all of it into another texture, at each pass that samples it. */
	const bool as_tiles = t->cpu_tiled || (t->stencil8 && flat && templat.width0 >= 2 && templat.height0 >= 2 &&
	    dev->screen->resource_create_with_modifiers != NULL);
	bool room = budget_has(&templat);
	if (!room) {
		settle(dev);            /* what the GPU's unfinished work holds goes first */
		room = budget_has(&templat);
	}
	t->res = !room ? NULL :
	    as_tiles ? dev->screen->resource_create_with_modifiers(dev->screen, &templat, &tiled, 1) :
	    dev->screen->resource_create(dev->screen, &templat);
	/* Round 116: refused, the GPU's work so far is finished (what it held
	 * goes back to Panfrost's cache, which a failing create empties) and the
	 * create tried once more. */
	if (t->res == NULL && room) {
		settle(dev);
		t->res = as_tiles ? dev->screen->resource_create_with_modifiers(dev->screen, &templat, &tiled, 1) :
		    dev->screen->resource_create(dev->screen, &templat);
		static unsigned second;
		if (t->res != NULL && ++second <= 16) {
			b2l_drm_note("mtl: %s %ux%u made on the second try, after the GPU finished its work (%u so far)",
			    util_format_short_name(templat.format), templat.width0, templat.height0, second);
		}
	}
	if (t->res != NULL) {
		texture_born_locked(t);
	}
	pthread_mutex_unlock(&dev->lock);
	if (t->res == NULL) {
		static unsigned refused;
		const unsigned n = __atomic_add_fetch(&refused, 1, __ATOMIC_RELAXED);
		if (n == 1 || n % 500 == 0) {
			char what[96];
			snprintf(what, sizeof(what), "%s %ux%u refused (%u so far)", util_format_short_name(templat.format),
			    templat.width0, templat.height0, n);
			census_say(what);
		}
		say(why, why_size, "%s %s %ux%ux%u, %u levels, %u layers; here %llu MB in %llu "
		    "textures, %llu MB in buffers", room ? "resource_create refused" : "over this process's budget:",
		    util_format_short_name(templat.format), templat.width0, templat.height0,
		    templat.depth0, templat.last_level + 1, templat.array_size,
		    (unsigned long long)(__atomic_load_n(&alive_texture_bytes, __ATOMIC_RELAXED) >> 20),
		    (unsigned long long)__atomic_load_n(&alive_textures, __ATOMIC_RELAXED),
		    (unsigned long long)(__atomic_load_n(&alive_buffer_bytes, __ATOMIC_RELAXED) >> 20));
		free(t);
		return NULL;
	}
	stall_add(STALL_TEXTURE, now_us() - c0);
	t->own_bytes = MAX2(resource_bytes(t->res), 1);
	alive_add(&alive_textures, &alive_texture_bytes, 1, (int64_t)t->own_bytes);
	census_texture(t, true);
	census_grew();
	if (t->cpu_tiled) {
		__atomic_add_fetch(&cpu_tiled_textures, 1, __ATOMIC_RELAXED);
	}
	texture_whole(t);
	return t;
}

/* Round 116: the census (see census_lock). Textures grouped by size, format,
 * levels and kind (L on a buffer, C CPU-written tiles, R a render target, T
 * other), buffers by kind (own, shared with a GPU copy, shared without) and
 * size class (the power of two at or above). The 8 largest texture groups and
 * the 6 largest buffer groups, each with its count, MB, and the age of its
 * oldest and newest member. */
#define CENSUS_GROUPS 64
struct census_group {
	uint32_t width, height, levels, kind;
	enum pipe_format format;
	uint64_t count, bytes, oldest, newest;
};

static void
census_add(struct census_group *g, unsigned *n, const struct census_group *key, uint64_t bytes, uint64_t born,
    uint64_t *other)
{
	unsigned i = 0;
	while (i < *n && !(g[i].width == key->width && g[i].height == key->height && g[i].levels == key->levels &&
	    g[i].kind == key->kind && g[i].format == key->format)) {
		i++;
	}
	if (i == *n) {
		if (*n == CENSUS_GROUPS) {
			*other += bytes;
			return;
		}
		g[i] = *key;
		g[i].count = g[i].bytes = 0;
		g[i].oldest = g[i].newest = born;
		(*n)++;
	}
	g[i].count++;
	g[i].bytes += bytes;
	g[i].oldest = MIN2(g[i].oldest, born);
	g[i].newest = MAX2(g[i].newest, born);
}

static void
census_sort(struct census_group *g, unsigned n)
{
	for (unsigned i = 1; i < n; i++) {
		struct census_group k = g[i];
		unsigned j = i;
		while (j > 0 && g[j - 1].bytes < k.bytes) {
			g[j] = g[j - 1];
			j--;
		}
		g[j] = k;
	}
}

/* Round 121: the same textures by Core Animation's own names for them, which
 * say what keeps them (a backdrop, a flattened layer, a blur); those more than
 * 30 seconds old apart, since a frame's own come and go. */
static void
census_labels(uint64_t now)
{
	struct named {
		char label[40];
		uint64_t count, bytes, old, old_bytes;
	} *g = calloc(CENSUS_GROUPS, sizeof(*g));
	if (g == NULL) {
		return;
	}
	unsigned n = 0;
	uint64_t other = 0;
	pthread_mutex_lock(&census_lock);
	for (struct b2l_mtl_texture *t = census_textures; t != NULL; t = t->census_next) {
		unsigned i = 0;
		while (i < n && strcmp(g[i].label, t->label) != 0) {
			i++;
		}
		if (i == CENSUS_GROUPS) {
			other += t->own_bytes;
			continue;
		}
		if (i == n) {
			memcpy(g[n++].label, t->label, sizeof(g[0].label));
		}
		g[i].count++;
		g[i].bytes += t->own_bytes;
		if (now - t->born_us > 30000000) {
			g[i].old++;
			g[i].old_bytes += t->own_bytes;
		}
	}
	pthread_mutex_unlock(&census_lock);
	for (unsigned shown = 0; shown < 10; shown++) {
		unsigned most = 0;
		for (unsigned i = 1; i < n; i++) {
			if (g[i].bytes > g[most].bytes) {
				most = i;
			}
		}
		if (n == 0 || g[most].bytes == 0) {
			break;
		}
		b2l_drm_note("mtl census: named \"%s\": %llu textures, %llu MB; older than 30 s %llu, %llu MB",
		    g[most].label, (unsigned long long)g[most].count, (unsigned long long)(g[most].bytes >> 20),
		    (unsigned long long)g[most].old, (unsigned long long)(g[most].old_bytes >> 20));
		g[most].bytes = 0;
	}
	if (other != 0) {
		b2l_drm_note("mtl census: %llu MB under more than %u other names", (unsigned long long)(other >> 20),
		    CENSUS_GROUPS);
	}
	free(g);
}

static void
census_say(const char *why)
{
	static unsigned said;
	if (__atomic_add_fetch(&said, 1, __ATOMIC_RELAXED) > 24) {
		return;
	}
	struct census_group *tg = calloc(2 * CENSUS_GROUPS, sizeof(*tg));
	if (tg == NULL) {
		return;
	}
	struct census_group *bg = tg + CENSUS_GROUPS;
	unsigned tn = 0, bn = 0, textures = 0, buffers = 0;
	uint64_t tother = 0, bother = 0, tbytes = 0, bbytes = 0;
	const uint64_t now = now_us();
	pthread_mutex_lock(&census_lock);
	for (struct b2l_mtl_texture *t = census_textures; t != NULL; t = t->census_next) {
		struct census_group key = { .width = t->res->width0, .height = t->res->height0,
			.levels = t->res->last_level + 1, .format = t->format,
			.kind = t->linear_buffer != NULL ? 'L' : t->cpu_tiled ? 'C' :
			    (t->res->bind & PIPE_BIND_RENDER_TARGET) ? 'R' : 'T' };
		census_add(tg, &tn, &key, t->own_bytes, t->born_us, &tother);
		textures++;
		tbytes += t->own_bytes;
	}
	for (struct b2l_mtl_buffer *b = census_buffers; b != NULL; b = b->census_next) {
		struct census_group key = { .width = (uint32_t)util_next_power_of_two64(b->length) >> 10,
			.kind = b->source == NULL ? 'O' : b->res != NULL ? 'S' : 'N' };
		census_add(bg, &bn, &key, b->length, b->born_us, &bother);
		buffers++;
		bbytes += b->length;
	}
	pthread_mutex_unlock(&census_lock);
	census_sort(tg, tn);
	census_sort(bg, bn);
	b2l_drm_note("mtl census (%s): %u textures %llu MB in %u groups (%llu MB past %u groups), %u buffers %llu MB in "
	    "%u groups; ages in s", why, textures, (unsigned long long)(tbytes >> 20), tn,
	    (unsigned long long)(tother >> 20), CENSUS_GROUPS, buffers, (unsigned long long)(bbytes >> 20), bn);
	for (unsigned i = 0; i < tn && i < 8; i++) {
		b2l_drm_note("mtl census: texture %ux%u %s %u levels %c: %llu of them, %llu MB, ages %llu-%llu",
		    tg[i].width, tg[i].height, util_format_short_name(tg[i].format), tg[i].levels, (char)tg[i].kind,
		    (unsigned long long)tg[i].count, (unsigned long long)(tg[i].bytes >> 20),
		    (unsigned long long)((now - tg[i].newest) / 1000000), (unsigned long long)((now - tg[i].oldest) / 1000000));
	}
	for (unsigned i = 0; i < bn && i < 6; i++) {
		b2l_drm_note("mtl census: buffers %c up to %u KB: %llu of them, %llu MB, ages %llu-%llu", (char)bg[i].kind,
		    bg[i].width, (unsigned long long)bg[i].count, (unsigned long long)(bg[i].bytes >> 20),
		    (unsigned long long)((now - bg[i].newest) / 1000000), (unsigned long long)((now - bg[i].oldest) / 1000000));
	}
	free(tg);
	census_labels(now);
}

static struct b2l_mtl_texture *
texture_new(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, char *why, size_t why_size)
{
	return texture_new_bind(dev, desc, 0, why, why_size);
}

static void texture_read_locked(struct b2l_mtl_texture *t, const struct pipe_box *box, uint32_t level, uint8_t *out,
    uint64_t bytes_per_row, uint64_t bytes_per_image);

/* Room for one texture's pixels on their way in, kept from one to the next. Under dev->lock. */
static uint8_t *
linear_room(struct b2l_mtl_device *dev, size_t bytes)
{
	if (bytes > dev->linear_room_bytes) {
		free(dev->linear_room);
		dev->linear_room = malloc(bytes);
		dev->linear_room_bytes = dev->linear_room != NULL ? bytes : 0;
	}
	return dev->linear_room;
}

/* M4: the texture's pixels from its buffer, or back into it. Under dev->lock. */
static void
linear_sync(struct b2l_mtl_texture *t, bool to_buffer)
{
	struct b2l_mtl_buffer *b = t->linear_buffer;
	if (b == NULL || buffer_cpu(b) == NULL) {      /* round 116: a shared buffer may have no GPU copy */
		return;
	}
	struct b2l_mtl_device *dev = t->dev;
	const uint64_t t0 = now_us();
	struct pipe_box box;
	u_box_2d(0, 0, (int)t->res->width0, (int)t->res->height0, &box);
	const uint8_t *src = buffer_cpu(b) + t->linear_offset;
	const size_t row = t->linear_packed_row;
	const unsigned height = t->res->height0;
	if (to_buffer) {
		texture_read_locked(t, &box, 0, buffer_cpu(b) + t->linear_offset, t->linear_row, 0);
		dev->linear_writebacks++;
		t->linear_same = b2l_same_of(src, (size_t)t->linear_row, row, height);
	} else {
		/* Round 137 (boot 140): never before the first fill. What was kept to compare with came from malloc with
		 * what it held, and a label made again ("Foto", the battery's figures) often got the block its twin had
		 * just freed, with these very pixels in it: "the same", nothing copied, and the new storage was drawn with
		 * what Panfrost's cache had left there, the compressed rows of an older target. */
		if (t->linear_filled) {
			const struct b2l_same now = b2l_same_of(src, (size_t)t->linear_row, row, height);
			if (now.is[0] == t->linear_same.is[0] && now.is[1] == t->linear_same.is[1]) {
				dev->linear_unchanged++;
				dev->linear_us += now_us() - t0;
				return;
			}
		}
		/* What the caller may still be writing is read once, into the device's room for it, and the storage filled
		 * from there: the storage and its number never differ. No room: copied straight, and again next time. The
		 * map is texture_subdata's, which says nothing when it is refused: then the storage is not filled, and the
		 * next command buffer tries again. */
		const uint8_t *from = src;
		size_t from_row = (size_t)t->linear_row;
		uint8_t *room = linear_room(dev, row * height);
		if (room != NULL) {
			for (unsigned y = 0; y < height; y++) {
				memcpy(room + y * row, src + y * t->linear_row, row);
			}
			t->linear_same = b2l_same_of(room, row, row, height);
			from = room;
			from_row = row;
		}
		struct pipe_transfer *transfer = NULL;
		uint8_t *to = pipe_texture_map_3d(dev->pipe, t->res, 0, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE, 0, 0, 0,
		    (int)t->res->width0, (int)height, 1, &transfer);
		t->linear_filled = to != NULL && room != NULL;
		if (to != NULL) {
			for (unsigned y = 0; y < height; y++) {
				memcpy(to + (size_t)y * transfer->stride, from + y * from_row, row);
			}
			pipe_texture_unmap(dev->pipe, transfer);
			dev->linear_uploads++;
		} else {
			static unsigned refused;
			if (++refused <= 8 || refused % 1000 == 0) {
				b2l_drm_note("mtl M4: a texture on a buffer (%ux%u) not filled: its storage was not mapped (%u so "
				    "far)", t->res->width0, height, refused);
			}
		}
	}
	dev->linear_us += now_us() - t0;
}

/*
 * M4 (boot 83): -[MTLBuffer newLinearTextureWithDescriptor:offset:bytesPerRow:
 * bytesPerImage:], asked by backboardd once and answered nil. Metal's texture
 * shares the buffer's memory; here it has storage of its own (the Mali's
 * linear rows need 64-byte strides and Panfrost cannot alias a buffer), filled
 * from the buffer now and before each command buffer that uses it, and
 * written back after each one that draws or copies into it (cmdbuf_execute).
 * One 2D level, no samples.
 */
static struct b2l_mtl_texture *
texture_from_buffer(struct b2l_mtl_buffer *b, const struct b2l_mtl_texture_desc *desc, uint64_t offset,
    uint64_t bytes_per_row, char *why, size_t why_size)
{
	if (b == NULL || desc == NULL) {
		say(why, why_size, "no buffer");
		return NULL;
	}
	struct b2l_mtl_texture_desc d = *desc;
	d.mip_levels = 1;
	d.array_length = 1;
	d.depth = 1;
	d.sample_count = 1;
	const enum pipe_format format = pixel_format(d.pixel_format);
	if (d.type != 2 || format == PIPE_FORMAT_NONE || xr_format(d.pixel_format) || util_format_is_compressed(format) ||
	    d.width == 0 || d.height == 0) {
		say(why, why_size, "a linear texture is one 2D level of an uncompressed format (type %u, format %u)", d.type,
		    d.pixel_format);
		return NULL;
	}
	const uint64_t row = (uint64_t)d.width * util_format_get_blocksize(format);
	if (bytes_per_row < row || offset + bytes_per_row * (d.height - 1) + row > b->length) {
		say(why, why_size, "%ux%u %s, rows of %llu bytes at %llu: outside the buffer's %llu bytes", d.width, d.height,
		    util_format_short_name(format), (unsigned long long)bytes_per_row, (unsigned long long)offset,
		    (unsigned long long)b->length);
		return NULL;
	}
	/* linear, as the buffer's rows are: copies in and out are rows, not tiles */
	struct b2l_mtl_texture *t = texture_new_bind(b->dev, &d, PIPE_BIND_LINEAR, why, why_size);
	if (t == NULL) {
		t = texture_new(b->dev, &d, why, why_size);
	}
	if (t == NULL) {
		return NULL;
	}
	t->linear_buffer = obj_ref(b);
	t->linear_offset = offset;
	t->linear_row = bytes_per_row;
	t->linear_packed_row = (size_t)row;
	pthread_mutex_lock(&b->dev->lock);
	linear_sync(t, false);
	b->dev->pending = true;
	pthread_mutex_unlock(&b->dev->lock);
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 16) {
		b2l_drm_detail("mtl M4: a linear texture on a buffer: %ux%u %s, rows of %llu bytes at %llu (storage of its own, "
		    "synchronised at each command buffer)", d.width, d.height, util_format_short_name(format),
		    (unsigned long long)bytes_per_row, (unsigned long long)offset);
	}
	return t;
}

/*
 * M4 (boot 82): Core Animation gave backboardd 59 IOSurfaces whose rows the
 * Mali cannot use in place (480 bytes: 120 pixels of BGRA8), and each texture
 * was refused, so what they hold (small layers, icons) was not drawn. As the
 * EAGL layer has done since boot 55, such a surface gets storage of its own,
 * laid out as the Mali wants and filled from the surface; every texture of
 * that surface shares it, so what one draws into it the next one samples. A
 * shadow nothing has drawn into is filled again from the surface when the
 * next texture of it is made (another process may have drawn it with the
 * CPU). Round 149: one that a command buffer drew into goes back into its
 * surface when that is done (shadows_give_back).
 *
 * Round 124 (boot 123): the planes of a surface too. Photos' pictures and video
 * frames come as two planes (Y, CbCr) of 368-byte rows, and both were refused,
 * so they were not drawn. A video keeps its textures and decodes the next frame
 * into the same surface: before each command buffer, a shadow in use whose
 * surface the CPU has written since (its seed moved) is filled again.
 */
/*
 * Round 126: a YCbCr shadow's colours from the surface's two planes
 * (b2l_ycc.h). The surface is locked. Every 300th frame says what they cost:
 * the conversion runs on a core, in the process that draws the video.
 * Round 139: only where the GPU cannot (ycc_by_gpu).
 */
static bool
ycc_room(struct b2l_mtl_device *dev, size_t need)
{
	if (dev->ycc_pixels_size < need) {
		free(dev->ycc_pixels);
		dev->ycc_pixels = malloc(need);
		dev->ycc_pixels_size = dev->ycc_pixels != NULL ? need : 0;
	}
	return dev->ycc_pixels != NULL;
}

static void
shadow_fill_ycc(struct b2l_mtl_device *dev, struct surface_shadow *s, const struct pipe_box *box)
{
	const size_t row = 4 * (size_t)s->width, blend = sizeof(int32_t) * 2 * b2l_ycc_pairs(&s->ycc, s->width);
	if (!ycc_room(dev, row * s->height + blend)) {
		return;
	}
	const int64_t t0 = os_time_get_nano();
	const uint8_t *base = b2l_surface_start(s->surface);
	b2l_ycc_convert(&s->ycc, dev->ycc_pixels + blend, row, s->width, s->height, base + s->offset, s->stride,
	    base + s->chroma_offset, s->chroma_stride, (int32_t *)(void *)dev->ycc_pixels);
	const int64_t t1 = os_time_get_nano();
	dev->pipe->texture_subdata(dev->pipe, s->res, 0, PIPE_MAP_WRITE, box, dev->ycc_pixels + blend, (unsigned)row, 0);
	dev->ycc_ns += (uint64_t)(os_time_get_nano() - t0);
	if (++dev->ycc_fills % 300 == 1) {
		b2l_drm_note("mtl M4: video frames as colours: %u so far, %ux%u; this one %lld us to convert and %lld us to "
		    "hand to the GPU, %llu ms in all", dev->ycc_fills, s->width, s->height, (long long)((t1 - t0) / 1000),
		    (long long)((os_time_get_nano() - t1) / 1000), (unsigned long long)(dev->ycc_ns / 1000000));
	}
}

static void
shadow_fill(struct b2l_mtl_device *dev, struct surface_shadow *s)
{
	if (IOSurfaceLock(s->surface, kIOSurfaceLockReadOnly, NULL) != 0) {
		return;
	}
	struct pipe_box box;
	u_box_2d(0, 0, (int)s->width, (int)s->height, &box);
	s->seed = IOSurfaceGetSeed(s->surface);
	s->stale = false;
	if (s->ycc.bits != 0) {
		shadow_fill_ycc(dev, s, &box);
		IOSurfaceUnlock(s->surface, kIOSurfaceLockReadOnly, NULL);
		dev->pending = true;
		return;
	}
	dev->pipe->texture_subdata(dev->pipe, s->res, 0, PIPE_MAP_WRITE, &box,
	    b2l_surface_start(s->surface) + s->offset, (unsigned)s->stride, 0);
	IOSurfaceUnlock(s->surface, kIOSurfaceLockReadOnly, NULL);
	dev->pending = true;
}

/* A texture of this layer's own, never given out (ycc_plane). Under dev->lock. */
static void
own_texture_free(struct b2l_mtl_texture **t)
{
	if (*t != NULL) {
		pipe_sampler_view_reference(&(*t)->view, NULL);
		pipe_resource_reference(&(*t)->res, NULL);
		free(*t);
		*t = NULL;
	}
}

/* An entry of the shadows is free again; textures of it keep the storage they share. Under dev->lock. */
static void
shadow_free(struct surface_shadow *s)
{
	own_texture_free(&s->planes[0]);
	own_texture_free(&s->planes[1]);
	pipe_resource_reference(&s->res, NULL);
	if (s->surface != NULL) {
		CFRelease(s->surface);
	}
	memset(s, 0, sizeof(*s));
}

/*
 * Round 139 (boot 142): 24 shadows of a video's frames, 8 MB each, and the
 * surfaces they came from stayed in backboardd after the video, until 64 newer
 * ones took their places. One that no texture shares has nothing to give that
 * its surface does not have, unless something was drawn into it: it goes after
 * a while. Under dev->lock.
 */
#define SHADOW_IDLE_US 2000000u
static void
shadows_let_go(struct b2l_mtl_device *dev, uint64_t now)
{
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		struct surface_shadow *s = &dev->shadows[i];
		if (s->res == NULL) {
			continue;
		}
		if (s->written || p_atomic_read(&s->res->reference.count) > 1) {
			s->used_us = now;
		} else if (now - s->used_us > SHADOW_IDLE_US) {
			shadow_free(s);
			dev->shadow_gone++;
		}
	}
}

struct encoder_state;
static bool ycc_by_gpu(struct b2l_mtl_cmdbuf *cb, struct encoder_state *st, struct surface_shadow *s);

/* Under dev->lock, before a command buffer runs. */
static void
shadows_refresh(struct b2l_mtl_device *dev, struct b2l_mtl_cmdbuf *cb, struct encoder_state *st)
{
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		struct surface_shadow *s = &dev->shadows[i];
		if (s->res != NULL && !s->written && p_atomic_read(&s->res->reference.count) > 1 &&
		    (s->stale || IOSurfaceGetSeed(s->surface) != s->seed)) {
			dev->shadow_refreshed += !s->stale;     /* (a stale one was counted when it became so) */
			if (!ycc_by_gpu(cb, st, s)) {
				shadow_fill(dev, s);
			}
		}
	}
	shadows_let_go(dev, now_us());
}

/* The CPU asks for a texture's pixels: a shadow whose colours wait for the next command buffer gets them now. */
static void
shadow_ready(struct b2l_mtl_device *dev, const struct pipe_resource *res)
{
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		if (dev->shadows[i].res == res && dev->shadows[i].stale) {
			shadow_fill(dev, &dev->shadows[i]);
		}
	}
}

/*
 * Round 139: one plane of a surface as a texture of whole numbers, only read.
 * NULL where the Mali cannot take it in place (rows or a start that are no
 * multiple of 64). Under dev->lock.
 */
static struct b2l_mtl_texture *
ycc_plane(struct b2l_mtl_device *dev, IOSurfaceRef surface, size_t offset, size_t stride, uint32_t w, uint32_t h,
    enum pipe_format format)
{
	struct pipe_resource templat;
	memset(&templat, 0, sizeof(templat));
	templat.target = PIPE_TEXTURE_2D;
	templat.format = format;
	templat.width0 = w;
	templat.height0 = (uint16_t)h;
	templat.depth0 = 1;
	templat.array_size = 1;
	templat.usage = PIPE_USAGE_DEFAULT;
	templat.bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHARED | PIPE_BIND_LINEAR;
	if (offset % 64 != 0 || stride % 64 != 0 || offset > UINT32_MAX ||
	    !dev->screen->is_format_supported(dev->screen, format, PIPE_TEXTURE_2D, 1, 1, PIPE_BIND_SAMPLER_VIEW)) {
		return NULL;
	}
	const int fd = b2l_drm_surface_fd_read(IOSurfaceGetID(surface), IOSurfaceGetAllocSize(surface));
	struct b2l_mtl_texture *t = fd >= 0 ? calloc(1, sizeof(*t)) : NULL;
	if (t != NULL) {
		struct winsys_handle wh;
		memset(&wh, 0, sizeof(wh));
		wh.type = WINSYS_HANDLE_TYPE_FD;
		wh.handle = (unsigned)fd;
		wh.stride = (unsigned)stride;
		wh.offset = (unsigned)offset;
		wh.modifier = DRM_FORMAT_MOD_LINEAR;
		t->dev = dev;
		t->format = format;
		t->res = dev->screen->resource_from_handle(dev->screen, &templat, &wh, 0);
		if (t->res != NULL) {
			texture_whole(t);
		} else {
			free(t);
			t = NULL;
		}
	}
	if (fd >= 0) {
		b2l_drm_surface_fd_close(fd);
	}
	return t;
}

static struct b2l_mtl_texture *
texture_shadow(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, IOSurfaceRef surface,
    uint32_t plane, size_t offset, struct pipe_resource *templat, size_t stride, const struct b2l_ycc *ycc,
    size_t chroma_offset, size_t chroma_stride, char *why, size_t why_size)
{
	const uint32_t sid = IOSurfaceGetID(surface);
	const unsigned block = util_format_get_blocksize(templat->format);
	struct b2l_ycc kind;                    /* texture_ycc has checked the planes */
	memset(&kind, 0, sizeof(kind));
	if (ycc != NULL) {
		kind = *ycc;
	}
	if (ycc == NULL && (util_format_is_compressed(templat->format) || util_format_is_depth_or_stencil(templat->format) ||
	    stride < (size_t)templat->width0 * block ||
	    offset + stride * templat->height0 > IOSurfaceGetAllocSize(surface))) {
		say(why, why_size, "rows of %zu bytes (the Mali needs multiples of 64), no shadow for %s %ux%u", stride,
		    util_format_short_name(templat->format), templat->width0, templat->height0);
		return NULL;
	}
	templat->bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
	struct b2l_mtl_texture *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&t->base, texture_destroy);
	t->dev = dev;
	t->format = templat->format;
	t->desc = *desc;
	pthread_mutex_lock(&dev->lock);
	struct surface_shadow *s = NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(dev->shadows); i++) {
		struct surface_shadow *e = &dev->shadows[i];
		if (e->res != NULL && e->sid == sid && e->plane == plane && e->width == templat->width0 &&
		    e->height == templat->height0 && e->format == templat->format &&
		    memcmp(&e->ycc, &kind, sizeof(kind)) == 0) {
			s = e;
			break;
		}
	}
	bool fill = s == NULL || !s->written;
	bool made = s == NULL;
	if (s == NULL) {
		struct pipe_resource *res = dev->screen->is_format_supported(dev->screen, templat->format,
		    PIPE_TEXTURE_2D, 1, 1, templat->bind) ? dev->screen->resource_create(dev->screen, templat) : NULL;
		if (res == NULL) {
			pthread_mutex_unlock(&dev->lock);
			say(why, why_size, "rows of %zu bytes (the Mali needs multiples of 64), and Panfrost made no shadow "
			    "for %s %ux%u", stride, util_format_short_name(templat->format), templat->width0, templat->height0);
			free(t);
			return NULL;
		}
		/* a free entry (round 139: they come back, shadows_let_go), or the oldest one: its textures keep theirs */
		for (unsigned i = 0; i < ARRAY_SIZE(dev->shadows) && dev->shadows[dev->shadow_next % ARRAY_SIZE(dev->shadows)].res != NULL; i++) {
			dev->shadow_next++;
		}
		s = &dev->shadows[dev->shadow_next++ % ARRAY_SIZE(dev->shadows)];
		shadow_free(s);
		s->surface = (IOSurfaceRef)CFRetain(surface);
		s->res = res;
		s->sid = sid;
		s->plane = plane;
		s->offset = offset;
		s->stride = stride;
		s->width = templat->width0;
		s->height = templat->height0;
		s->format = templat->format;
		s->written = false;
		s->ycc = kind;
		s->chroma_offset = chroma_offset;
		s->chroma_stride = chroma_stride;
		if (kind.bits != 0 && !dev->ycc_on_core) {
			const bool wide = kind.bits > 8;
			s->planes[0] = ycc_plane(dev, surface, offset, stride, s->width, s->height,
			    wide ? PIPE_FORMAT_R16_UINT : PIPE_FORMAT_R8_UINT);
			s->planes[1] = s->planes[0] == NULL ? NULL : ycc_plane(dev, surface, chroma_offset, chroma_stride,
			    b2l_ycc_pairs(&kind, s->width), b2l_ycc_rows(&kind, s->height),
			    wide ? PIPE_FORMAT_R16G16_UINT : PIPE_FORMAT_R8G8_UINT);
			if (s->planes[1] == NULL) {
				own_texture_free(&s->planes[0]);
			}
			s->uniform = b2l_ycc_uniform(&kind, s->width, s->height);
		}
	}
	pipe_resource_reference(&t->res, s->res);
	s->used_us = now_us();
	if (fill && s->planes[0] != NULL && !dev->ycc_on_core) {
		s->stale = true;                        /* by the GPU, before the next command buffer's passes */
	} else if (fill) {
		shadow_fill(dev, s);
	}
	const bool by_gpu = s->stale;
	const unsigned n = made ? ++dev->shadow_made : dev->shadow_made;
	const unsigned refreshed = !made && fill ? ++dev->shadow_refreshed : dev->shadow_refreshed;
	pthread_mutex_unlock(&dev->lock);
	if ((made && (n <= 24 || n % 100 == 0)) || (!made && fill && (refreshed <= 8 || refreshed % 100 == 0))) {
		b2l_drm_note("mtl M4: IOSurface %u plane %u, %s %ux%u, rows of %zu bytes: %s (%u shadows made, %u filled again)",
		    sid, plane, util_format_short_name(templat->format), templat->width0, templat->height0, stride,
		    kind.bits != 0 ? (made ? (by_gpu ? "both planes as colours in a shadow (a YCbCr format), by the GPU" :
		    "both planes as colours in a shadow (a YCbCr format), by a core") :
		    "its colours worked out again from the planes") :
		    made ? "a shadow of its own as the Mali wants it, filled from the surface" :
		    "its shadow, not drawn into, filled again from the surface", n, refreshed);
	}
	t->surface = (IOSurfaceRef)CFRetain(surface);
	texture_whole(t);
	return t;
}

/* M4: a pass draws into a shadow: from now on it is newer than its surface.
 * Round 136: or into the picture of a turned texture, which its surface takes at the end (turned_write). */
static void
shadow_drawn(struct b2l_mtl_device *dev, const struct pipe_resource *res)
{
	for (unsigned i = 0; dev->turned_count != 0 && i < ARRAY_SIZE(dev->turned); i++) {
		if (dev->turned[i].picture != NULL && dev->turned[i].picture->res == res) {
			dev->turned[i].drawn = true;
		}
	}
	if (dev->shadow_made == 0) {
		return;
	}
	for (unsigned i = 0; i < ARRAY_SIZE(dev->shadows); i++) {
		if (dev->shadows[i].res == res) {
			dev->shadows[i].written = true;
			dev->shadows[i].give_back = true;
			return;
		}
	}
}

/*
 * Round 149. For Metal a texture over a surface is the surface: who draws into it (a wallpaper's small picture, 295 x 639
 * with rows of 1184 bytes; what VideoToolbox scales) has a surface with the picture in it when the command buffer is done,
 * for the CPU and for other processes. The shadow kept it for itself. Now, with the GPU done, the rows go back into the
 * surface, and the two are one again: the shadow is filled anew when somebody else writes there.
 * Round 153 (boot 163): the two-plane YCbCr formats too, their colours made codes again (b2l_ycc_store). VideoToolbox scales a
 * photograph into such a texture: kept here, it left the surface as it was made, all zeros, and Photos showed a green sheet.
 * Under dev->lock.
 */
static bool
shadows_to_give(const struct b2l_mtl_device *dev)
{
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		if (dev->shadows[i].give_back) {
			return true;
		}
	}
	return dev->planes_drawn_count != 0;
}

/*
 * Round 153: a pass or a kernel wrote into one plane of a YCbCr surface, in place. Who reads both planes as one texture, here or
 * in backboardd, has a shadow of it and makes it anew when the surface's seed moves, which a processor's lock does and the GPU
 * does not: it is moved by the end of the command buffer. Under dev->lock.
 */
static void
plane_drawn(struct b2l_mtl_device *dev, const struct b2l_mtl_texture *t)
{
	struct b2l_ycc ycc;
	if (t == NULL || t->surface == NULL || IOSurfaceGetPlaneCount(t->surface) != 2 ||
	    !b2l_ycc_surface(IOSurfaceGetPixelFormat(t->surface), &ycc)) {
		return;
	}
	for (unsigned i = 0; i < dev->planes_drawn_count; i++) {
		if (dev->planes_drawn[i] == t->surface) {
			return;
		}
	}
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		if (dev->shadows[i].res == t->res) {
			return;                         /* not in place: shadows_give_back */
		}
	}
	if (dev->planes_drawn_count < ARRAY_SIZE(dev->planes_drawn)) {
		dev->planes_drawn[dev->planes_drawn_count++] = (IOSurfaceRef)CFRetain(t->surface);
	}
}

static void
planes_told(struct b2l_mtl_device *dev)
{
	static unsigned told;
	for (unsigned i = 0; i < dev->planes_drawn_count; i++) {
		if (IOSurfaceLock(dev->planes_drawn[i], 0, NULL) == 0) {
			IOSurfaceUnlock(dev->planes_drawn[i], 0, NULL);
		}
		if (++told <= 4 || told % 500 == 0) {
			b2l_drm_note("mtl M4: pid %d IOSurface %u: the GPU wrote into its planes, and its readers are told (%u so far)",
			    (int)getpid(), IOSurfaceGetID(dev->planes_drawn[i]), told);
		}
		CFRelease(dev->planes_drawn[i]);
	}
	dev->planes_drawn_count = 0;
}

static void
shadows_give_back(struct b2l_mtl_device *dev)
{
	static unsigned given, kept;
	static uint64_t spent;
	for (unsigned i = 0; dev->shadow_made != 0 && i < ARRAY_SIZE(dev->shadows); i++) {
		struct surface_shadow *s = &dev->shadows[i];
		if (!s->give_back) {
			continue;
		}
		s->give_back = false;
		const uint64_t t0 = now_us();
		uint8_t *first = s->res == NULL ? NULL : (uint8_t *)(uintptr_t)b2l_surface_start(s->surface);     /* written below, under its lock */
		const char *problem = s->res == NULL ? "gone" : first == NULL ? "no pixels a processor can write" :
		    s->ycc.bits != 0 && !ycc_room(dev, 4 * (size_t)s->width * s->height) ? "no memory for its colours" :
		    IOSurfaceLock(s->surface, 0, NULL) != 0 ? "its surface could not be locked" : NULL;
		if (problem != NULL) {
			if (++kept <= 8 || kept % 500 == 0) {
				b2l_drm_note("mtl: IOSurface %u plane %u %ux%u was drawn into and is NOT written back: %s (%u so far)",
				    s->sid, s->plane, s->width, s->height, problem, kept);
			}
			continue;
		}
		struct b2l_mtl_texture t;
		memset(&t, 0, sizeof(t));
		t.dev = dev;
		t.res = s->res;
		t.format = s->format;
		struct pipe_box box;
		u_box_2d(0, 0, (int)s->width, (int)s->height, &box);
		if (s->ycc.bits != 0) {
			texture_read_locked(&t, &box, 0, dev->ycc_pixels, 4 * (size_t)s->width, 0);
			b2l_ycc_store(&s->ycc, dev->ycc_pixels, 4 * (size_t)s->width, s->width, s->height, first + s->offset,
			    s->stride, first + s->chroma_offset, s->chroma_stride);
		} else {
			texture_read_locked(&t, &box, 0, first + s->offset, s->stride, 0);
		}
		IOSurfaceUnlock(s->surface, 0, NULL);
		s->seed = IOSurfaceGetSeed(s->surface);
		s->written = false;
		s->used_us = now_us();
		spent += s->used_us - t0;
		if (++given <= 8 || given % 500 == 0) {
			b2l_drm_note("mtl: pid %d IOSurface %u plane %u %ux%u, rows of %zu bytes%s: what the GPU drew is back in it, %llu us "
			    "(%u so far, %llu ms)", (int)getpid(), s->sid, s->plane, s->width, s->height, s->stride,
			    s->ycc.bits != 0 ? ", its two planes" : "",
			    (unsigned long long)(s->used_us - t0), given, (unsigned long long)(spent / 1000));
		}
	}
}

/*
 * Round 126 (boot 126): Metal's two-plane YCbCr formats over a surface's two
 * planes (b2l_ycc.h says what they are and what was refused until now: every
 * frame of a video). The texture is asked over plane 0 and reads both. It is
 * an RGBA8 shadow like the ones above, of the luma plane's size, filled with
 * the colours; shadows_refresh fills it again when the decoder has written
 * the next frame into the surface. The matrix is the surface's when the
 * texture is made, as Metal reads it.
 */
static unsigned
ycc_matrix(IOSurfaceRef surface, char *name, size_t name_size)
{
	static CFStringRef key;
	if (key == NULL) {
		const CFStringRef *exported = dlsym(RTLD_DEFAULT, "kIOSurfaceYCbCrMatrix");
		key = exported != NULL && *exported != NULL ? *exported : CFSTR("IOSurfaceYCbCrMatrix");
	}
	snprintf(name, name_size, "none");
	CFTypeRef value = IOSurfaceCopyValue(surface, key);
	if (value == NULL) {
		return 0;
	}
	if (CFGetTypeID(value) != CFStringGetTypeID() ||
	    !CFStringGetCString((CFStringRef)value, name, (CFIndex)name_size, kCFStringEncodingUTF8)) {
		snprintf(name, name_size, "not a name");
	}
	CFRelease(value);
	if (!strcmp(name, "ITU_R_709_2") || !strcmp(name, "SMPTE_240M_1995")) {
		return 1;
	}
	return !strcmp(name, "ITU_R_2020") ? 2 : 0;
}

static struct b2l_mtl_texture *
texture_ycc(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, IOSurfaceRef surface, uint32_t plane,
    struct b2l_ycc ycc, char *why, size_t why_size)
{
	const uint32_t type = IOSurfaceGetPixelFormat(surface);
	const size_t planes = IOSurfaceGetPlaneCount(surface);
	struct b2l_ycc held;
	memset(&held, 0, sizeof(held));
	if (plane != 0 || planes != 2 || !b2l_ycc_surface(type, &held) || held.bits != ycc.bits || held.sx != ycc.sx ||
	    held.sy != ycc.sy) {
		say(why, why_size, "pixel format %u over plane %u of a '%c%c%c%c' surface of %zu planes", desc->pixel_format,
		    plane, (int)(type >> 24 & 0xff), (int)(type >> 16 & 0xff), (int)(type >> 8 & 0xff), (int)(type & 0xff),
		    planes);
		return NULL;
	}
	char matrix[32] = "of the reader";
	if (!ycc.codes) {
		ycc.video = held.video;
		ycc.matrix = (uint8_t)ycc_matrix(surface, matrix, sizeof(matrix));
	}
	struct b2l_mtl_texture_desc as = *desc;
	as.pixel_format = ycc.srgb ? 71 : 70;           /* RGBA8Unorm_sRGB, RGBA8Unorm: what the shadow holds */
	struct pipe_resource templat;
	if (!texture_template(&as, &templat, why, why_size)) {
		return NULL;
	}
	if (templat.target != PIPE_TEXTURE_2D || templat.last_level != 0 || templat.nr_samples > 1) {
		say(why, why_size, "an IOSurface texture is one 2D level");
		return NULL;
	}
	const uint32_t w = templat.width0, h = templat.height0;
	const uint32_t cw = b2l_ycc_pairs(&ycc, w), ch = b2l_ycc_rows(&ycc, h);
	const size_t luma = b2l_plane_at(surface, 0), chroma = b2l_plane_at(surface, 1);
	const size_t ls = IOSurfaceGetBytesPerRowOfPlane(surface, 0), cs = IOSurfaceGetBytesPerRowOfPlane(surface, 1);
	const size_t all = IOSurfaceGetAllocSize(surface);
	if (b2l_surface_start(surface) == NULL || w > IOSurfaceGetWidthOfPlane(surface, 0) ||
	    h > IOSurfaceGetHeightOfPlane(surface, 0) || cw > IOSurfaceGetWidthOfPlane(surface, 1) ||
	    ch > IOSurfaceGetHeightOfPlane(surface, 1) || ls < b2l_ycc_bytes(&ycc, w) ||
	    cs < b2l_ycc_bytes(&ycc, 2 * (size_t)cw) || luma > all || ls * h > all - luma || chroma > all ||
	    cs * ch > all - chroma) {
		say(why, why_size, "pixel format %u, %ux%u: the surface's planes are %zux%zu rows %zu and %zux%zu rows %zu "
		    "in %zu bytes", desc->pixel_format, w, h, IOSurfaceGetWidthOfPlane(surface, 0),
		    IOSurfaceGetHeightOfPlane(surface, 0), ls, IOSurfaceGetWidthOfPlane(surface, 1),
		    IOSurfaceGetHeightOfPlane(surface, 1), cs, all);
		return NULL;
	}
	static unsigned said;
	if (p_atomic_inc_return(&said) <= 8) {
		b2l_drm_detail("mtl M4: pid %d pixel format %u over surface %u '%c%c%c%c' %ux%u: %u bits, %s range, matrix %s",
		    (int)getpid(), desc->pixel_format, IOSurfaceGetID(surface), (int)(type >> 24 & 0xff),
		    (int)(type >> 16 & 0xff), (int)(type >> 8 & 0xff), (int)(type & 0xff), w, h, ycc.bits,
		    held.video ? "video" : "full", matrix);
	}
	return texture_shadow(dev, desc, surface, 0, luma, &templat, ls, &ycc, chroma, cs, why, why_size);
}

/*
 * Round 136 (b2l_turn.h): a texture over a surface with a rotation, as two:
 * the picture, of the asked shape in memory of its own, which is what the
 * caller draws into, samples and copies; and the texture over the surface,
 * unturned, which turned_write fills from it.
 */
static struct b2l_mtl_texture *texture_from_iosurface(struct b2l_mtl_device *dev,
    const struct b2l_mtl_texture_desc *desc, void *iosurface, uint32_t plane, char *why, size_t why_size);

static struct b2l_mtl_texture *
texture_turned(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, IOSurfaceRef surface,
    uint32_t plane, char *why, size_t why_size)
{
	uint32_t across, down;
	const size_t planes = surface != NULL ? IOSurfaceGetPlaneCount(surface) : 0;
	if (surface == NULL || !b2l_turn_surface(desc->rotation, desc->width, desc->height, &across, &down) ||
	    desc->type != 2 || desc->mip_levels > 1 || desc->array_length > 1 || desc->sample_count > 1 || plane >= MAX2(planes, 1)) {
		say(why, why_size, "rotation %u of a texture of type %u, %ux%u, %u levels, %u slices, %u samples", desc->rotation,
		    desc->type, desc->width, desc->height, desc->mip_levels, desc->array_length, desc->sample_count);
		return NULL;
	}
	const size_t sw = planes != 0 ? IOSurfaceGetWidthOfPlane(surface, plane) : IOSurfaceGetWidth(surface);
	const size_t sh = planes != 0 ? IOSurfaceGetHeightOfPlane(surface, plane) : IOSurfaceGetHeight(surface);
	const size_t stride = planes != 0 ? IOSurfaceGetBytesPerRowOfPlane(surface, plane) : IOSurfaceGetBytesPerRow(surface);
	if (across > sw || down > sh || stride % 64 != 0) {
		say(why, why_size, "rotation %u: %ux%u lies over %ux%u pixels, the surface has %zux%zu, rows of %zu bytes",
		    desc->rotation, desc->width, desc->height, across, down, sw, sh, stride);
		return NULL;
	}
	struct b2l_mtl_texture_desc flat = *desc, shape = *desc;
	flat.rotation = shape.rotation = 0;
	flat.width = across;
	flat.height = down;
	flat.swizzle = 0;
	flat.usage = shape.usage = desc->usage | 5;     /* drawn into; and the picture is read */
	struct b2l_mtl_texture *into = texture_from_iosurface(dev, &flat, surface, plane, why, why_size);
	struct b2l_mtl_texture *t = into != NULL ? texture_new(dev, &shape, why, why_size) : NULL;
	if (t == NULL || t->format != into->format) {
		if (t != NULL) {
			say(why, why_size, "rotation %u: the picture is %s, the surface %s", desc->rotation,
			    util_format_short_name(t->format), util_format_short_name(into->format));
		}
		obj_unref(t);
		obj_unref(into);
		return NULL;
	}
	t->desc = *desc;
	t->surface = (IOSurfaceRef)CFRetain(surface);
	pthread_mutex_lock(&dev->lock);
	unsigned at = 0;
	while (at < ARRAY_SIZE(dev->turned) && dev->turned[at].picture != NULL) {
		at++;
	}
	if (at < ARRAY_SIZE(dev->turned)) {
		t->turn_into = into;
		dev->turned[at].picture = t;
		dev->turned[at].drawn = false;
		dev->turned_count++;
	}
	pthread_mutex_unlock(&dev->lock);
	if (t->turn_into == NULL) {
		say(why, why_size, "rotation %u: %u turned textures already", desc->rotation, (unsigned)ARRAY_SIZE(dev->turned));
		obj_unref(t);
		obj_unref(into);
		return NULL;
	}
	static unsigned said;
	if (p_atomic_inc_return(&said) <= 12) {
		b2l_drm_detail("mtl: a turned texture: %ux%u %s, rotation %u, over surface %u (%zux%zu, rows of %zu bytes)",
		    desc->width, desc->height, util_format_short_name(t->format), desc->rotation, IOSurfaceGetID(surface), sw, sh,
		    stride);
	}
	return t;
}

static struct b2l_mtl_texture *
texture_from_iosurface(struct b2l_mtl_device *dev, const struct b2l_mtl_texture_desc *desc, void *iosurface,
    uint32_t plane, char *why, size_t why_size)
{
	IOSurfaceRef surface = iosurface;
	if (desc->rotation != 0) {
		return texture_turned(dev, desc, surface, plane, why, why_size);
	}
	struct pipe_resource templat;
	struct b2l_ycc ycc;
	memset(&ycc, 0, sizeof(ycc));
	if (surface != NULL && b2l_ycc_format(desc->pixel_format, &ycc)) {
		return texture_ycc(dev, desc, surface, plane, ycc, why, why_size);
	}
	if (surface == NULL || !texture_template(desc, &templat, why, why_size)) {
		if (surface == NULL) {
			say(why, why_size, "no IOSurface");
		}
		return NULL;
	}
	if (templat.target != PIPE_TEXTURE_2D || templat.last_level != 0 || templat.nr_samples > 1) {
		say(why, why_size, "an IOSurface texture is one 2D level");
		return NULL;
	}
	if (xr_format(desc->pixel_format)) {            /* another process reads it as what it says it is */
		say(why, why_size, "pixel format %u not in a surface", desc->pixel_format);
		return NULL;
	}
	size_t planes = IOSurfaceGetPlaneCount(surface);
	size_t stride = planes ? IOSurfaceGetBytesPerRowOfPlane(surface, plane) : IOSurfaceGetBytesPerRow(surface);
	if (plane != 0 && plane >= planes) {
		say(why, why_size, "plane %u of %zu", plane, planes);
		return NULL;
	}
	const size_t offset = b2l_plane_at(surface, plane);     /* round 146: plane 0 has a start of its own too */
	/*
	 * Round 126 (boot 126): what a surface of several planes holds when it
	 * becomes a texture. The widgets' pictures and a video's frames are both
	 * '420f' luma and chroma, and both come out black: a luma of 00 or 10 with
	 * a chroma of 80 is a black picture that was written so (whoever decoded
	 * it), anything else is a picture lost on its way to the screen. No lock:
	 * a look at bytes this process has mapped already.
	 */
	if (planes > 1 && plane < planes) {
		static unsigned said;
		const uint8_t *base = IOSurfaceGetBaseAddressOfPlane(surface, plane);
		const size_t w = IOSurfaceGetWidthOfPlane(surface, plane), h = IOSurfaceGetHeightOfPlane(surface, plane);
		if (base != NULL && w >= 4 && h >= 4 && stride >= w && p_atomic_inc_return(&said) <= 32) {
			const uint8_t *mid = base + (h / 2) * stride + (w / 2 & ~(size_t)1);
			const uint8_t *quarter = base + (h / 4) * stride + (w / 4 & ~(size_t)1);
			const uint32_t code = IOSurfaceGetPixelFormat(surface);
			b2l_drm_note("mtl M4: pid %d surface %u '%c%c%c%c' plane %u of %zu, %zux%zu rows %zu at +%zu: "
			    "middle %02x %02x %02x %02x, quarter %02x %02x %02x %02x", (int)getpid(), IOSurfaceGetID(surface),
			    (int)(code >> 24 & 0xff), (int)(code >> 16 & 0xff), (int)(code >> 8 & 0xff), (int)(code & 0xff),
			    plane, planes, w, h, stride, offset, mid[0], mid[1], mid[2], mid[3], quarter[0], quarter[1],
			    quarter[2], quarter[3]);
		}
	}
	if (stride % 64 || offset % 64) {
		return texture_shadow(dev, desc, surface, plane, offset, &templat, stride, NULL, 0, 0, why, why_size);
	}
	if (stride < (size_t)templat.width0 * util_format_get_blocksize(templat.format)) {
		say(why, why_size, "rows of %zu bytes for %u pixels of %s", stride, templat.width0,
		    util_format_short_name(templat.format));
		return NULL;
	}
	int fd = b2l_drm_surface_fd(IOSurfaceGetID(surface), IOSurfaceGetAllocSize(surface));
	if (fd < 0) {
		say(why, why_size, "no surface fd");
		return NULL;
	}
	struct winsys_handle wh;
	memset(&wh, 0, sizeof(wh));
	wh.type = WINSYS_HANDLE_TYPE_FD;
	wh.handle = (unsigned)fd;
	wh.stride = (unsigned)stride;
	wh.offset = (unsigned)offset;
	wh.modifier = DRM_FORMAT_MOD_LINEAR;
	templat.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SHARED | PIPE_BIND_LINEAR;
	struct b2l_mtl_texture *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		b2l_drm_surface_fd_close(fd);
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&t->base, texture_destroy);
	t->dev = dev;
	t->format = templat.format;
	t->desc = *desc;
	pthread_mutex_lock(&dev->lock);
	t->res = dev->screen->resource_from_handle(dev->screen, &templat, &wh, PIPE_HANDLE_USAGE_FRAMEBUFFER_WRITE);
	pthread_mutex_unlock(&dev->lock);
	b2l_drm_surface_fd_close(fd);
	if (t->res == NULL) {
		say(why, why_size, "resource_from_handle refused surface %u, %s %ux%u rows %zu", IOSurfaceGetID(surface),
		    util_format_short_name(templat.format), templat.width0, templat.height0, stride);
		free(t);
		return NULL;
	}
	t->surface = (IOSurfaceRef)CFRetain(surface);
	texture_whole(t);
	return t;
}

static enum pipe_texture_target
target_of(uint32_t type, enum pipe_texture_target fallback)
{
	switch (type) {
	case 0: return PIPE_TEXTURE_1D;
	case 1: return PIPE_TEXTURE_1D_ARRAY;
	case 2: case 4: return PIPE_TEXTURE_2D;
	case 3: case 8: return PIPE_TEXTURE_2D_ARRAY;
	case 5: return PIPE_TEXTURE_CUBE;
	case 6: return PIPE_TEXTURE_CUBE_ARRAY;
	case 7: return PIPE_TEXTURE_3D;
	default: return fallback;
	}
}

/* newTextureViewWithPixelFormat:textureType:levels:slices: the parent's
 * resource, another format of the same size per pixel, a sub-range. */
static struct b2l_mtl_texture *
texture_view_new(struct b2l_mtl_texture *base, uint32_t mtl_format, uint32_t type, uint32_t first_level,
    uint32_t levels, uint32_t first_slice, uint32_t slices, uint32_t swizzle, char *why, size_t why_size)
{
	if (base == NULL) {
		say(why, why_size, "no texture");
		return NULL;
	}
	enum pipe_format format = base->stencil8 && mtl_format == 253 ? base->format : pixel_format(mtl_format);
	if (format == PIPE_FORMAT_NONE) {
		say(why, why_size, "pixel format %u not handled", mtl_format);
		return NULL;
	}
	if (util_format_get_blocksize(format) != util_format_get_blocksize(base->format)) {
		say(why, why_size, "a view of %s as %s, another size per pixel", util_format_short_name(base->format),
		    util_format_short_name(format));
		return NULL;
	}
	levels = MAX2(levels, 1);
	slices = MAX2(slices, 1);
	bool is3d = base->res->target == PIPE_TEXTURE_3D;
	if (first_level + levels > base->levels || (!is3d && first_slice + slices > base->layers)) {
		say(why, why_size, "levels %u+%u, slices %u+%u outside the texture (%u levels, %u slices)", first_level,
		    levels, first_slice, slices, base->levels, base->layers);
		return NULL;
	}
	struct b2l_mtl_texture *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&t->base, texture_destroy);
	t->dev = base->dev;
	t->format = format;
	t->stencil8 = base->stencil8;
	t->desc = base->desc;
	t->desc.pixel_format = mtl_format;
	t->desc.type = type;
	t->desc.mip_levels = levels;
	t->desc.array_length = is3d ? 1 : slices;
	t->desc.swizzle = b2l_mtl_swizzle_over(base->desc.swizzle, swizzle);
	pthread_mutex_lock(&base->dev->lock);
	pipe_resource_reference(&t->res, base->res);
	pthread_mutex_unlock(&base->dev->lock);
	if (base->surface != NULL) {
		t->surface = (IOSurfaceRef)CFRetain(base->surface);
	}
	t->turn_root = obj_ref(base->turn_into != NULL ? base : base->turn_root);       /* round 136 */
	t->first_level = base->first_level + first_level;
	t->levels = levels;
	t->first_layer = is3d ? 0 : base->first_layer + first_slice;
	t->layers = is3d ? 1 : slices;
	t->target = target_of(type, base->target);
	return t;
}

/* The layer (array slice, cube face) or depth plane a command names. */
static unsigned
texture_layer(const struct b2l_mtl_texture *t, uint32_t slice, uint32_t depth_plane)
{
	return t->res->target == PIPE_TEXTURE_3D ? depth_plane : t->first_layer + slice;
}

static void
texture_box(const struct b2l_mtl_texture *t, const struct b2l_mtl_region *r, uint32_t slice, struct pipe_box *box)
{
	bool is3d = t->res->target == PIPE_TEXTURE_3D;
	u_box_3d(r->x, r->y, is3d ? r->z : t->first_layer + slice, MAX2(r->width, 1), MAX2(r->height, 1),
	    is3d ? MAX2(r->depth, 1) : 1, box);
}

/*
 * Round 124: the pixels of a Stencil8 texture on their way in or out. The
 * caller's are a byte each, the resource's four with the stencil in the last
 * one, so its own row of bytes must never be used as a row of the resource.
 * The depth written with them is 1, which is what a cleared one holds.
 */
static void
stencil8_rows(struct b2l_mtl_texture *t, const struct pipe_box *box, uint32_t level, uint8_t *out,
    const uint8_t *in, uint64_t bytes_per_row, uint64_t bytes_per_image)
{
	struct pipe_context *pipe = t->dev->pipe;
	struct pipe_transfer *transfer = NULL;
	uint8_t *map = pipe_texture_map_3d(pipe, t->res, level, in != NULL ? PIPE_MAP_WRITE : PIPE_MAP_READ, box->x,
	    box->y, box->z, box->width, box->height, box->depth, &transfer);
	if (map == NULL) {
		return;
	}
	const uint64_t image = bytes_per_image != 0 ? bytes_per_image : bytes_per_row * (uint64_t)box->height;
	for (int z = 0; z < box->depth; z++) {
		for (int y = 0; y < box->height; y++) {
			const uint64_t at = (uint64_t)z * image + (uint64_t)y * bytes_per_row;
			uint32_t *texel = (uint32_t *)(void *)(map + (size_t)z * transfer->layer_stride +
			    (size_t)y * transfer->stride);
			for (int x = 0; x < box->width; x++) {
				if (in != NULL) {
					texel[x] = (uint32_t)in[at + (uint64_t)x] << 24 | 0xffffffu;
				} else {
					out[at + (uint64_t)x] = (uint8_t)(texel[x] >> 24);
				}
			}
		}
	}
	pipe_texture_unmap(pipe, transfer);
}

static void
texture_replace(struct b2l_mtl_texture *t, const struct b2l_mtl_region *region, uint32_t level, uint32_t slice,
    const void *bytes, uint64_t bytes_per_row, uint64_t bytes_per_image)
{
	if (t == NULL || bytes == NULL || texture_level(t, level) > t->res->last_level) {
		return;
	}
	struct pipe_box box;
	texture_box(t, region, slice, &box);
	/* bytes_per_row is a row of blocks for a compressed format */
	uint64_t image = bytes_per_image != 0 ? bytes_per_image :
	    bytes_per_row * util_format_get_nblocksy(t->format, box.height);
	const uint64_t u0 = now_us();
	pthread_mutex_lock(&t->dev->lock);
	if (t->stencil8) {
		stencil8_rows(t, &box, texture_level(t, level), NULL, bytes, bytes_per_row, bytes_per_image);
	} else {
		t->dev->pipe->texture_subdata(t->dev->pipe, t->res, texture_level(t, level), PIPE_MAP_WRITE, &box, bytes,
		    (unsigned)bytes_per_row, (uintptr_t)image);
	}
	pthread_mutex_unlock(&t->dev->lock);
	__atomic_add_fetch(&upload_count, 1, __ATOMIC_RELAXED);
	__atomic_add_fetch(&upload_bytes, (uint64_t)util_format_get_nblocks(t->format, box.width, box.height) *
	    box.depth * util_format_get_blocksize(t->format), __ATOMIC_RELAXED);
	const uint64_t u1 = now_us() - u0;
	__atomic_add_fetch(&upload_us, u1, __ATOMIC_RELAXED);
	stall_add(STALL_UPLOAD, u1);
}

/* Rows of a mapped texture into memory laid out as the caller asked. */
static void
texture_read_locked(struct b2l_mtl_texture *t, const struct pipe_box *box, uint32_t level, uint8_t *out,
    uint64_t bytes_per_row, uint64_t bytes_per_image)
{
	if (t->stencil8) {
		stencil8_rows(t, box, level, out, NULL, bytes_per_row, bytes_per_image);
		return;
	}
	struct pipe_context *pipe = t->dev->pipe;
	struct pipe_transfer *transfer = NULL;
	const uint8_t *map = pipe_texture_map_3d(pipe, t->res, level, PIPE_MAP_READ, box->x, box->y, box->z,
	    box->width, box->height, box->depth, &transfer);
	if (map == NULL) {
		return;
	}
	size_t row = (size_t)util_format_get_nblocksx(t->format, box->width) * util_format_get_blocksize(t->format);
	const unsigned rows = util_format_get_nblocksy(t->format, box->height);
	uint64_t image = bytes_per_image != 0 ? bytes_per_image : bytes_per_row * (uint64_t)rows;
	for (int z = 0; z < box->depth; z++) {
		for (unsigned y = 0; y < rows; y++) {
			memcpy(out + (uint64_t)z * image + (uint64_t)y * bytes_per_row,
			    map + (size_t)z * transfer->layer_stride + (size_t)y * transfer->stride, row);
		}
	}
	pipe_texture_unmap(pipe, transfer);
}

static void
texture_get(struct b2l_mtl_texture *t, const struct b2l_mtl_region *region, uint32_t level, uint32_t slice,
    void *bytes, uint64_t bytes_per_row, uint64_t bytes_per_image)
{
	if (t == NULL || bytes == NULL || texture_level(t, level) > t->res->last_level) {
		return;
	}
	struct pipe_box box;
	texture_box(t, region, slice, &box);
	pthread_mutex_lock(&t->dev->lock);
	shadow_ready(t->dev, t->res);
	texture_read_locked(t, &box, texture_level(t, level), bytes, bytes_per_row, bytes_per_image);
	pthread_mutex_unlock(&t->dev->lock);
}

static uint64_t
texture_allocated_size(struct b2l_mtl_texture *t)
{
	return t != NULL ? resource_bytes(t->res) : 0;   /* blocks, not pixels, for a compressed format */
}

static void
texture_label(struct b2l_mtl_texture *t, const char *label)
{
	if (t == NULL || label == NULL) {
		return;
	}
	pthread_mutex_lock(&census_lock);
	snprintf(t->label, sizeof(t->label), "%s", label);
	pthread_mutex_unlock(&census_lock);
}

static uint64_t
alive_bytes(void)
{
	return __atomic_load_n(&alive_texture_bytes, __ATOMIC_RELAXED) +
	    __atomic_load_n(&alive_buffer_bytes, __ATOMIC_RELAXED);
}

static void
texture_release(struct b2l_mtl_texture *t)
{
	obj_unref(t);
}

/* Version 11 (round 143): -[MTLTexture gpuResourceID]. */
static uint64_t
texture_handle(struct b2l_mtl_texture *t)
{
	return t != NULL ? b2l_handle_address(handle_of(&t->handle, B2L_HANDLE_TEXTURE, t), 0) : 0;
}

/* ---- samplers and depth-stencil states ---- */

struct b2l_mtl_sampler {
	struct obj base;
	struct b2l_mtl_device *dev;
	void *cso;
	uint32_t handle;                /* round 143: handle_of */
};

static void
sampler_destroy(void *self)
{
	struct b2l_mtl_sampler *s = self;
	b2l_handle_free(&handles, s->handle);
	pthread_mutex_lock(&s->dev->lock);
	if (s->cso != NULL) {
		s->dev->pipe->delete_sampler_state(s->dev->pipe, s->cso);
	}
	pthread_mutex_unlock(&s->dev->lock);
	free(s);
}

static unsigned
sampler_wrap(uint32_t mode)
{
	switch (mode) {
	case 1: return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE;
	case 2: return PIPE_TEX_WRAP_REPEAT;
	case 3: return PIPE_TEX_WRAP_MIRROR_REPEAT;
	case 4: case 5: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
	default: return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
	}
}

/* Version 11 (round 143): -[MTLSamplerState gpuResourceID]. */
static uint64_t
sampler_handle(struct b2l_mtl_sampler *s)
{
	return s != NULL ? b2l_handle_address(handle_of(&s->handle, B2L_HANDLE_SAMPLER, s), 0) : 0;
}

static struct b2l_mtl_sampler *
sampler_new(struct b2l_mtl_device *dev, const struct b2l_mtl_sampler_desc *d)
{
	struct pipe_sampler_state s;
	memset(&s, 0, sizeof(s));
	s.wrap_s = sampler_wrap(d->address[0]);
	s.wrap_t = sampler_wrap(d->address[1]);
	s.wrap_r = sampler_wrap(d->address[2]);
	s.min_img_filter = d->min_filter == 1 ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
	s.mag_img_filter = d->mag_filter == 1 ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
	s.min_mip_filter = d->mip_filter == 2 ? PIPE_TEX_MIPFILTER_LINEAR :
	    d->mip_filter == 1 ? PIPE_TEX_MIPFILTER_NEAREST : PIPE_TEX_MIPFILTER_NONE;
	s.compare_mode = d->compare != 0 ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE;
	s.compare_func = d->compare & 7;      /* Metal's order is Gallium's */
	s.unnormalized_coords = !d->normalized;
	s.max_anisotropy = d->max_anisotropy > 1 ? MIN2(d->max_anisotropy, 16) : 0;
	s.seamless_cube_map = 1;
	s.min_lod = d->lod_min;
	s.max_lod = d->mip_filter == 0 ? d->lod_min : d->lod_max;
	/* ClampToZero is transparent black; ClampToBorderColor the given one */
	bool border = d->address[0] == 5 || d->address[1] == 5 || d->address[2] == 5;
	float alpha = border && d->border != 0 ? 1.0f : 0.0f;
	float colour = border && d->border == 2 ? 1.0f : 0.0f;
	s.border_color.f[0] = s.border_color.f[1] = s.border_color.f[2] = colour;
	s.border_color.f[3] = alpha;
	struct b2l_mtl_sampler *out = calloc(1, sizeof(*out));
	if (out == NULL) {
		return NULL;
	}
	obj_init(&out->base, sampler_destroy);
	out->dev = dev;
	pthread_mutex_lock(&dev->lock);
	out->cso = dev->pipe->create_sampler_state(dev->pipe, &s);
	pthread_mutex_unlock(&dev->lock);
	if (out->cso == NULL) {
		free(out);
		return NULL;
	}
	return out;
}

static void
sampler_release(struct b2l_mtl_sampler *s)
{
	obj_unref(s);
}

struct b2l_mtl_depth_stencil {
	struct obj base;
	struct b2l_mtl_device *dev;
	void *cso;
};

static void
depth_stencil_destroy(void *self)
{
	struct b2l_mtl_depth_stencil *s = self;
	pthread_mutex_lock(&s->dev->lock);
	if (s->cso != NULL) {
		s->dev->pipe->delete_depth_stencil_alpha_state(s->dev->pipe, s->cso);
	}
	pthread_mutex_unlock(&s->dev->lock);
	free(s);
}

static unsigned
stencil_op(uint32_t op)
{
	switch (op) {
	case 1: return PIPE_STENCIL_OP_ZERO;
	case 2: return PIPE_STENCIL_OP_REPLACE;
	case 3: return PIPE_STENCIL_OP_INCR;
	case 4: return PIPE_STENCIL_OP_DECR;
	case 5: return PIPE_STENCIL_OP_INVERT;
	case 6: return PIPE_STENCIL_OP_INCR_WRAP;
	case 7: return PIPE_STENCIL_OP_DECR_WRAP;
	default: return PIPE_STENCIL_OP_KEEP;
	}
}

static struct b2l_mtl_depth_stencil *
depth_stencil_new(struct b2l_mtl_device *dev, const struct b2l_mtl_depth_stencil_desc *d)
{
	struct pipe_depth_stencil_alpha_state s;
	memset(&s, 0, sizeof(s));
	s.depth_enabled = d->depth_compare != 7 || d->depth_write;
	s.depth_writemask = d->depth_write;
	s.depth_func = d->depth_compare & 7;
	for (unsigned i = 0; i < 2 && d->stencil; i++) {
		const struct b2l_mtl_stencil_desc *f = i == 0 ? &d->front : &d->back;
		s.stencil[i].enabled = 1;
		s.stencil[i].func = f->compare & 7;
		s.stencil[i].fail_op = stencil_op(f->fail);
		s.stencil[i].zfail_op = stencil_op(f->depth_fail);
		s.stencil[i].zpass_op = stencil_op(f->pass);
		s.stencil[i].valuemask = f->read_mask & 0xff;
		s.stencil[i].writemask = f->write_mask & 0xff;
	}
	struct b2l_mtl_depth_stencil *out = calloc(1, sizeof(*out));
	if (out == NULL) {
		return NULL;
	}
	obj_init(&out->base, depth_stencil_destroy);
	out->dev = dev;
	pthread_mutex_lock(&dev->lock);
	out->cso = dev->pipe->create_depth_stencil_alpha_state(dev->pipe, &s);
	pthread_mutex_unlock(&dev->lock);
	if (out->cso == NULL) {
		free(out);
		return NULL;
	}
	return out;
}

static void
depth_stencil_release(struct b2l_mtl_depth_stencil *s)
{
	obj_unref(s);
}

/* ---- libraries and functions ---- */

struct b2l_mtl_library {
	struct obj base;
	struct b2l_mtl_device *dev;
	void *mem;                      /* ralloc: the parsed library */
	const uint8_t *map;             /* the file, mapped, or ... */
	size_t map_size;
	uint8_t *copy;                  /* ... the bytes given, copied */
	struct air_metallib lib;
	const uint8_t *thin;            /* in the file or the copy: the library itself */
	size_t thin_size;
	/* Boot 94: each function's module, read when a function of it is first
	 * made and kept (air_module_open). Core Animation made about twenty
	 * specialisations of one fragment function on the first swipe, and each
	 * read the same bytes four times. modules_lock guards the arrays; what
	 * this one holds can be another library's too (shared_module).
	 * Round 174: kept until the process goes quiet, no longer until the
	 * library goes: once read, a module takes twenty to forty times its bytes
	 * (VTMTSComputeFunction: 499 KB, 20 MB). What newFunction asks of it is
	 * kept beside it, and stays. */
	pthread_mutex_t modules_lock;
	struct shared_module **modules;
	struct module_facts **facts;
	struct b2l_mtl_library *next, **at;     /* dev->libraries, under its lock; at NULL: not in it */
};

/* The stage, the constants with no value yet, their names: one ralloc block. */
struct module_facts {
	int32_t stage;
	unsigned num_constants, num_decls;
	struct air_constant_value *constants;
	struct air_constant_decl *decls;
};

static void
library_destroy(void *self)
{
	struct b2l_mtl_library *l = self;
	if (l->at != NULL) {
		pthread_mutex_lock(&l->dev->libraries_lock);
		*l->at = l->next;
		if (l->next != NULL) {
			l->next->at = l->at;
		}
		pthread_mutex_unlock(&l->dev->libraries_lock);
	}
	for (uint32_t i = 0; l->modules != NULL && i < l->lib.num_functions; i++) {
		obj_unref(l->modules[i]);
	}
	for (uint32_t i = 0; l->facts != NULL && i < l->lib.num_functions; i++) {
		ralloc_free(l->facts[i]);
	}
	free(l->modules);
	free(l->facts);
	pthread_mutex_destroy(&l->modules_lock);
	ralloc_free(l->mem);
	if (l->map != NULL) {
		munmap((void *)l->map, l->map_size);
	}
	free(l->copy);
	free(l);
}

/* b2l_native_metallib (tests/test_native_metallib.py takes it from here) */
/*
 * Round 179: that section can hold several metallibs, one after another from a multiple of 16: some with one function made for
 * given constants, and the one with all of them. That is the one wanted, which in the Celosia wallpaper's file is the last of four
 * (the library was of no use). The first when they say nothing of how long they are, as before.
 */
static const uint8_t *
fullest_metallib(const uint8_t *data, size_t size, size_t *out_size)
{
	const uint8_t *best = data;
	uint32_t most = 0;
	for (size_t at = 0; at < size && size - at >= 32 && memcmp(data + at, "MTLB", 4) == 0;) {
		uint64_t extent[2];                                     /* how long it all is, where its functions are listed */
		uint32_t count = 0;
		memcpy(extent, data + at + 16, sizeof(extent));
		if (extent[0] < 32 || extent[0] > size - at) {
			break;
		}
		if (extent[1] <= extent[0] - sizeof(count)) {
			memcpy(&count, data + at + extent[1], sizeof(count));
		}
		if (count > most) {
			most = count;
			if (at != 0) {
				best = data + at;
				*out_size = (size_t)extent[0];
			}
		}
		at += (size_t)((extent[0] + 15) & ~(uint64_t)15);
	}
	return best;
}

/*
 * Round 142: a .metallib that is no metallib but a program for Apple's own GPU (a 64-bit Mach-O of the GPU's kind):
 * iOS's astronomy wallpapers come so. The shaders as everyone can read them are inside, whole, in its section
 * "__metallib"; without it, or with a file cut short, NULL.
 */
static const uint8_t *
native_metallib(const uint8_t *data, size_t size, size_t *out_size)
{
	uint32_t head[8], command[2], sections, where[1];
	uint64_t extent[2];
	if (size < sizeof(head)) {
		return NULL;
	}
	memcpy(head, data, sizeof(head));
	if (head[0] != 0xfeedfacfu) {
		return NULL;
	}
	size_t at = sizeof(head);
	for (uint32_t i = 0; i < head[4] && at + sizeof(command) <= size; i++) {
		memcpy(command, data + at, sizeof(command));
		if (command[1] < sizeof(command) || command[1] > size - at) {
			return NULL;
		}
		if (command[0] == 0x19 && command[1] >= 72) {           /* LC_SEGMENT_64 */
			memcpy(&sections, data + at + 64, sizeof(sections));
			for (uint32_t s = 0; s < sections && 72 + 80 * ((size_t)s + 1) <= command[1]; s++) {
				const uint8_t *section = data + at + 72 + 80 * (size_t)s;
				if (memcmp(section, "__metallib\0", 11) != 0) {
					continue;
				}
				memcpy(extent, section + 32, sizeof(extent));   /* address, size */
				memcpy(where, section + 48, sizeof(where));     /* place in the file */
				if (where[0] > size || extent[1] > size - where[0] || extent[1] < 4 ||
				    memcmp(data + where[0], "MTLB", 4) != 0) {
					return NULL;
				}
				*out_size = (size_t)extent[1];
				return fullest_metallib(data + where[0], (size_t)extent[1], out_size);
			}
		}
		at += command[1];
	}
	return NULL;
}
/* b2l_native_metallib end */

/* The AIR64 slice of a fat (0xCAFEBABE, big-endian) metallib, or the whole
 * file when it is thin; NULL when it has no AIR64 slice, nor a slice for
 * Apple's GPU that carries the same inside. */
static const uint8_t *
thin_slice(const uint8_t *data, size_t size, size_t *out_size)
{
	if (size >= 4 && data[0] == 0xcf && data[1] == 0xfa && data[2] == 0xed && data[3] == 0xfe) {
		return native_metallib(data, size, out_size);
	}
	if (size < 8 || data[0] != 0xca || data[1] != 0xfe || data[2] != 0xba || data[3] != 0xbe) {
		*out_size = size;
		return data;
	}
	const uint8_t *inside = NULL;
	size_t inside_size = 0;
	uint32_t n = (uint32_t)data[4] << 24 | (uint32_t)data[5] << 16 | (uint32_t)data[6] << 8 | data[7];
	for (uint32_t i = 0; i < n && 8 + 20 * (size_t)i + 20 <= size; i++) {
		const uint8_t *e = data + 8 + 20 * i;
		uint32_t cpu = (uint32_t)e[0] << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3];
		uint32_t off = (uint32_t)e[8] << 24 | (uint32_t)e[9] << 16 | (uint32_t)e[10] << 8 | e[11];
		uint32_t len = (uint32_t)e[12] << 24 | (uint32_t)e[13] << 16 | (uint32_t)e[14] << 8 | e[15];
		if (cpu == MTL_AIR64_CPU && (size_t)off + len <= size) {
			*out_size = len;
			return data + off;
		}
		if (inside == NULL && (size_t)off + len <= size) {
			inside = native_metallib(data + off, len, &inside_size);
		}
	}
	*out_size = inside_size;
	return inside;
}

static struct b2l_mtl_library *
library_parse(struct b2l_mtl_library *l, const uint8_t *data, size_t size, char *why, size_t why_size)
{
	size_t thin_size = 0;
	const uint8_t *thin = thin_slice(data, size, &thin_size);
	const char *error = NULL;
	l->mem = ralloc_context(NULL);
	if (thin == NULL || !air_metallib_parse(l->mem, thin, thin_size, &l->lib, &error)) {
		say(why, why_size, "%s", thin == NULL ? "no AIR64 slice" : error != NULL ? error : "not a metallib");
		obj_unref(l);
		return NULL;
	}
	l->thin = thin;
	l->thin_size = thin_size;
	pthread_mutex_lock(&l->dev->libraries_lock);
	l->next = l->dev->libraries;
	l->at = &l->dev->libraries;
	if (l->next != NULL) {
		l->next->at = &l->next;
	}
	l->dev->libraries = l;
	pthread_mutex_unlock(&l->dev->libraries_lock);
	return l;
}

static struct b2l_mtl_library *
library_open(struct b2l_mtl_device *dev, const char *path, char *why, size_t why_size)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) {
		say(why, why_size, "%s: cannot open (errno %d)", path, errno);
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	size_t size = (size_t)st.st_size;
	const uint8_t *data = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (data == MAP_FAILED) {
		say(why, why_size, "%s: mmap failed (errno %d)", path, errno);
		return NULL;
	}
	struct b2l_mtl_library *l = calloc(1, sizeof(*l));
	if (l == NULL) {
		munmap((void *)data, size);
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&l->base, library_destroy);
	pthread_mutex_init(&l->modules_lock, NULL);
	l->dev = dev;
	l->map = data;
	l->map_size = size;
	return library_parse(l, data, size, why, why_size);
}

static struct b2l_mtl_library *
library_new_data(struct b2l_mtl_device *dev, const void *bytes, size_t size, char *why, size_t why_size)
{
	struct b2l_mtl_library *l = calloc(1, sizeof(*l));
	if (l == NULL || bytes == NULL || size == 0 || (l->copy = malloc(size)) == NULL) {
		free(l);
		say(why, why_size, bytes == NULL || size == 0 ? "no bytes" : "out of memory");
		return NULL;
	}
	obj_init(&l->base, library_destroy);
	pthread_mutex_init(&l->modules_lock, NULL);
	l->dev = dev;
	memcpy(l->copy, bytes, size);
	return library_parse(l, l->copy, size, why, why_size);
}

static uint32_t
library_count(struct b2l_mtl_library *l)
{
	return l != NULL ? l->lib.num_functions : 0;
}

static const char *
library_name(struct b2l_mtl_library *l, uint32_t index)
{
	return l != NULL && index < l->lib.num_functions ? l->lib.functions[index].name : NULL;
}

static int32_t
library_find(struct b2l_mtl_library *l, const char *name)
{
	for (uint32_t i = 0; l != NULL && name != NULL && i < l->lib.num_functions; i++) {
		if (l->lib.functions[i].name != NULL && strcmp(l->lib.functions[i].name, name) == 0) {
			return (int32_t)i;
		}
	}
	return -1;
}

static void
library_release(struct b2l_mtl_library *l)
{
	obj_unref(l);
}

/*
 * A module as read, for every library that holds the same bytes.
 *
 * Boot 154: a wallpaper's picture is decoded in tiles, and for each of them
 * VideoToolbox makes a transfer session of its own, with a library of its own
 * from the same file. Each poster read the same two modules 50 to 100 times,
 * 60 to 150 ms a time with six posters at it, and freed them again; iOS closes
 * a poster that takes 10 s. The last big ones read stay in the device for the
 * next library that brings the same bytes, compared as bytes: until two others
 * have come, or until the process has done nothing for three seconds
 * (trim_main). Small modules cost less than the comparison is worth.
 *
 * bitcode is a copy of its own, so that a module outlives the library whose
 * file it came from. ready is held while it is being read: a second library
 * waits for that instead of reading the same bytes beside it.
 */
struct shared_module {
	struct obj base;
	pthread_mutex_t ready;
	void *mem;
	uint8_t *bitcode;
	size_t size;
	struct air_module *module;      /* NULL: read once and not understood, never read again (round 139) */
	char reason[96];
};

#define MODULE_SHARED_FROM 32768u

static void
shared_module_destroy(void *self)
{
	struct shared_module *s = self;
	ralloc_free(s->mem);
	pthread_mutex_destroy(&s->ready);
	free(s->bitcode);
	free(s);
}

/* The module of these bytes, held for the caller; NULL without memory. *us:
 * the time it took to read, 0 when it was there. */
static struct shared_module *
shared_module_get(struct b2l_mtl_device *dev, const void *bitcode, size_t size, uint64_t *us)
{
	const bool share = size >= MODULE_SHARED_FROM;
	struct shared_module *s = NULL, *out = NULL;
	*us = 0;
	if (share) {
		pthread_mutex_lock(&dev->modules_lock);
		for (unsigned i = 0; i < ARRAY_SIZE(dev->modules); i++) {
			struct shared_module *k = dev->modules[i];
			if (k != NULL && k->size == size && memcmp(k->bitcode, bitcode, size) == 0) {
				s = obj_ref(k);
				/* the one asked for last is the last to go */
				memmove(&dev->modules[1], &dev->modules[0], i * sizeof(dev->modules[0]));
				dev->modules[0] = k;
				break;
			}
		}
		if (s != NULL) {
			pthread_mutex_unlock(&dev->modules_lock);
			pthread_mutex_lock(&s->ready);          /* until it has been read */
			pthread_mutex_unlock(&s->ready);
			return s;
		}
	}
	s = calloc(1, sizeof(*s));
	if (s != NULL && (s->bitcode = malloc(size != 0 ? size : 1)) == NULL) {
		free(s);
		s = NULL;
	}
	if (s == NULL) {
		if (share) {
			pthread_mutex_unlock(&dev->modules_lock);
		}
		return NULL;
	}
	obj_init(&s->base, shared_module_destroy);
	pthread_mutex_init(&s->ready, NULL);
	memcpy(s->bitcode, bitcode, size);
	s->size = size;
	pthread_mutex_lock(&s->ready);
	if (share) {
		const unsigned last = ARRAY_SIZE(dev->modules) - 1;
		out = dev->modules[last];
		memmove(&dev->modules[1], &dev->modules[0], last * sizeof(dev->modules[0]));
		dev->modules[0] = obj_ref(s);
		pthread_mutex_unlock(&dev->modules_lock);
		obj_unref(out);
	}
	const uint64_t t0 = now_us();
	const char *error = NULL;
	s->mem = ralloc_context(NULL);
	s->module = air_module_open(s->mem, s->bitcode, s->size, &error);
	if (s->module == NULL) {
		snprintf(s->reason, sizeof(s->reason), "%s", error != NULL ? error : "no reason");
	}
	*us = MAX2(now_us() - t0, 1);
	pthread_mutex_unlock(&s->ready);
	return s;
}

/*
 * The process has gone quiet: what only the device still holds goes, and (round 174) what the libraries hold, which Core
 * Animation, RenderBox and VideoToolbox keep as long as the process lives. A translation that is neither in memory nor on the
 * disk reads its module again. One that was not understood stays: there is nothing in it, and nobody should read it again.
 */
static void
shared_modules_let_go(struct b2l_mtl_device *dev)
{
	struct shared_module *out[ARRAY_SIZE(dev->modules)], **theirs = NULL;
	size_t count = 0, room = 0;
	pthread_mutex_lock(&dev->modules_lock);
	memcpy(out, dev->modules, sizeof(out));
	memset(dev->modules, 0, sizeof(dev->modules));
	pthread_mutex_unlock(&dev->modules_lock);
	for (unsigned i = 0; i < ARRAY_SIZE(out); i++) {
		obj_unref(out[i]);
	}
	pthread_mutex_lock(&dev->libraries_lock);
	for (struct b2l_mtl_library *l = dev->libraries; l != NULL; l = l->next) {
		pthread_mutex_lock(&l->modules_lock);
		/* whoever has a module's address counted itself first; whoever comes now waits for this lock and finds none */
		for (uint32_t i = 0; l->modules != NULL && i < l->lib.num_functions &&
		    __atomic_load_n(&dev->reading, __ATOMIC_SEQ_CST) == 0; i++) {
			if (l->modules[i] == NULL || l->modules[i]->module == NULL) {
				continue;
			}
			if (count == room) {
				struct shared_module **more = realloc(theirs, (room + 64) * sizeof(*theirs));
				if (more == NULL) {
					break;
				}
				theirs = more;
				room += 64;
			}
			theirs[count++] = l->modules[i];
			l->modules[i] = NULL;
		}
		pthread_mutex_unlock(&l->modules_lock);
	}
	pthread_mutex_unlock(&dev->libraries_lock);
	while (count != 0) {
		obj_unref(theirs[--count]);
	}
	free(theirs);
}

/* Before the first library_module() of a call (1) and after the last use of what it gave (-1). */
static void
modules_reading(struct b2l_mtl_device *dev, int by)
{
	__atomic_add_fetch(&dev->reading, (unsigned)by, __ATOMIC_SEQ_CST);
}

/* Boot 94: the module of function index, read once (see modules above);
 * NULL when it cannot be read, and then a translation reads the bytes as
 * before and fails the way it always did. */
static const struct air_module *
library_module(struct b2l_mtl_library *l, uint32_t index)
{
	static unsigned reads, reuses, shared;
	const struct shared_module *m = NULL;
	bool new_here = false;
	uint64_t us = 0;
	pthread_mutex_lock(&l->modules_lock);
	if (l->modules == NULL && l->lib.num_functions != 0) {
		l->modules = calloc(l->lib.num_functions, sizeof(*l->modules));
	}
	if (l->modules != NULL && index < l->lib.num_functions) {
		if (l->modules[index] == NULL) {
			const struct air_metallib_function *mf = &l->lib.functions[index];
			l->modules[index] = shared_module_get(l->dev, mf->bitcode, mf->bitcode_size, &us);
			new_here = l->modules[index] != NULL;
		}
		m = l->modules[index];
	}
	pthread_mutex_unlock(&l->modules_lock);
	if (new_here && us != 0) {
		const unsigned n = __atomic_add_fetch(&reads, 1, __ATOMIC_RELAXED);
		if (m->module == NULL || ((n <= 12 || n % 50 == 0) && b2l_drm_talks())) {
			b2l_drm_note("mtl M4: %s: module read once in %llu ms (%u bytes of bitcode)%s%s; %u read so far",
			    l->lib.functions[index].name, (unsigned long long)(us / 1000),
			    (unsigned)l->lib.functions[index].bitcode_size,
			    m->module != NULL ? ", kept with its library" : ", unreadable: ", m->reason, n);
		}
	} else if (new_here) {
		const unsigned n = __atomic_add_fetch(&shared, 1, __ATOMIC_RELAXED);
		if (n <= 2 || n % 50 == 0) {
			b2l_drm_detail("mtl M4: %s: module of an earlier library with the same bytes (%u times so far, %u modules read)",
			    l->lib.functions[index].name, n, __atomic_load_n(&reads, __ATOMIC_RELAXED));
		}
	} else if (m != NULL && m->module != NULL) {
		const unsigned n = __atomic_add_fetch(&reuses, 1, __ATOMIC_RELAXED);
		if (n == 1 || n == 10 || n % 100 == 0) {
			b2l_drm_detail("mtl M4: a module read before used again (%u times so far, %u modules read)", n,
			    __atomic_load_n(&reads, __ATOMIC_RELAXED));
		}
	}
	return m != NULL ? m->module : NULL;
}

/* Whether library_module() has read function index and did not understand it. */
static bool
library_module_unreadable(struct b2l_mtl_library *l, uint32_t index)
{
	pthread_mutex_lock(&l->modules_lock);
	const bool unreadable = l->modules != NULL && index < l->lib.num_functions && l->modules[index] != NULL &&
	    l->modules[index]->module == NULL;
	pthread_mutex_unlock(&l->modules_lock);
	return unreadable;
}

/* Round 174: what function_new() wants to know of function index, asked of its module once; NULL when it cannot be read. */
static const struct module_facts *
library_facts(struct b2l_mtl_library *l, uint32_t index)
{
	pthread_mutex_lock(&l->modules_lock);
	const struct module_facts *known = l->facts != NULL ? l->facts[index] : NULL;
	pthread_mutex_unlock(&l->modules_lock);
	if (known != NULL) {
		return known;
	}
	modules_reading(l->dev, 1);
	const struct air_module *module = library_module(l, index);
	struct module_facts *made = module != NULL ? rzalloc(NULL, struct module_facts) : NULL;
	if (made != NULL) {
		made->stage = air_module_stage_of(made, module, NULL);
		made->num_constants = air_module_function_constants_of(made, module, &made->constants);
		made->num_decls = air_module_function_constant_decls_of(made, module, &made->decls);
	}
	modules_reading(l->dev, -1);
	if (made == NULL) {
		return NULL;
	}
	pthread_mutex_lock(&l->modules_lock);
	if (l->facts == NULL) {
		l->facts = calloc(l->lib.num_functions, sizeof(*l->facts));
	}
	if (l->facts != NULL && l->facts[index] == NULL) {
		l->facts[index] = made;
		made = NULL;
	}
	known = l->facts != NULL ? l->facts[index] : NULL;
	pthread_mutex_unlock(&l->modules_lock);
	ralloc_free(made);                      /* another call was faster */
	return known;
}

struct b2l_mtl_function {
	struct obj base;
	struct b2l_mtl_library *library;        /* held: the module is in its bytes */
	uint32_t index;
	void *mem;
	struct air_constant_value *constants;
	struct air_constant_decl *decls;        /* round 159: their names and types, as the module has them */
	unsigned num_constants, num_decls;
	int32_t stage;
	pthread_mutex_t lock;
	nir_shader *nir;                        /* translated and cleaned up, kept for every pipeline */
	struct air_shader_info info;
	bool failed;
	char error[192];
	uint32_t translate_ms, instructions;
	/* M4: an earlier function with the same bitcode and constants, held;
	 * nir and info are then its own (read only, in its memory). */
	struct b2l_mtl_function *twin;
	unsigned char key[20];                  /* M4: function_key(), when keyed */
	bool keyed;
	/* Round 159: made of another function, held (its constants are that one's), and of those the pipeline
	 * links to it, held too (function_linked). */
	struct b2l_mtl_function *of;
	struct b2l_mtl_linked *linked;
	unsigned num_linked;
};

static void
function_destroy(void *self)
{
	struct b2l_mtl_function *f = self;
	for (unsigned i = 0; i < f->num_linked; i++) {
		obj_unref(f->linked[i].function);
	}
	obj_unref(f->of);
	ralloc_free(f->mem);
	pthread_mutex_destroy(&f->lock);
	obj_unref(f->twin);
	obj_unref(f->library);
	free(f);
}

static struct b2l_mtl_function *
function_new(struct b2l_mtl_library *l, uint32_t index, const struct b2l_mtl_constant *given, uint32_t count,
    char *why, size_t why_size)
{
	if (l == NULL || index >= l->lib.num_functions) {
		say(why, why_size, "no function %u", index);
		return NULL;
	}
	const struct air_metallib_function *mf = &l->lib.functions[index];
	struct b2l_mtl_function *f = calloc(1, sizeof(*f));
	if (f == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&f->base, function_destroy);
	pthread_mutex_init(&f->lock, NULL);
	f->library = obj_ref(l);
	f->index = index;
	f->mem = ralloc_context(NULL);
	const uint64_t made0 = now_us();
	const char *error = NULL;
	struct air_constant_decl *decls = NULL;
	unsigned num_decls = 0;
	const struct module_facts *known = library_facts(l, index);
	if (known != NULL) {
		f->stage = known->stage;
		f->num_constants = known->num_constants;
		f->constants = rzalloc_array(f->mem, struct air_constant_value, MAX2(known->num_constants, 1));
		for (unsigned k = 0; k < known->num_constants; k++) {
			f->constants[k] = known->constants[k];
		}
		num_decls = known->num_decls;
		decls = known->decls;           /* the library's, which the function holds */
	} else if (library_module_unreadable(l, index)) {
		/* Round 139: what the three calls below answer for bytes the reader does
		 * not take, without reading them three times more. Weather asks for every
		 * function of its effects library again and again (boot 142: 1645 and then
		 * 1548 times, about a hundred each); one of its 17 is not understood, 6 ms
		 * a read, and the app stood still for 0.9 and 1.3 s. */
		f->stage = -1;
	} else {
		f->stage = air_module_stage(f->mem, mf->bitcode, mf->bitcode_size, NULL, &error);
		f->num_constants = air_module_function_constants(f->mem, mf->bitcode, mf->bitcode_size, &f->constants);
		num_decls = air_module_function_constant_decls(f->mem, mf->bitcode, mf->bitcode_size, &decls);
	}
	f->decls = decls;
	f->num_decls = num_decls;
	unsigned unmatched = 0;
	for (uint32_t i = 0; i < count; i++) {
		int32_t want = given[i].index;
		if (want < 0 && given[i].name != NULL) {
			for (unsigned k = 0; k < num_decls; k++) {
				if (decls[k].name != NULL && strcmp(decls[k].name, given[i].name) == 0) {
					want = (int32_t)decls[k].index;
					break;
				}
			}
		}
		bool found = false;
		for (unsigned k = 0; want >= 0 && k < f->num_constants; k++) {
			if (f->constants[k].index == (unsigned)want) {
				uint64_t bits[2] = { 0, 0 };     /* up to a float4 (boot 91) */
				memcpy(bits, given[i].bytes, MIN2(given[i].size, sizeof(bits)));
				f->constants[k].bits = bits[0];
				f->constants[k].bits_hi = bits[1];
				f->constants[k].supplied = true;
				found = true;
			}
		}
		unmatched += !found;
	}
	unsigned supplied = 0;
	for (unsigned k = 0; k < f->num_constants; k++) {
		supplied += f->constants[k].supplied;
	}
	if (unmatched != 0) {
		/* Metal ignores a constant the function does not declare. */
		say(why, why_size, "%u of %u constants given are not this function's; %u of %u declared supplied",
		    unmatched, count, supplied, f->num_constants);
	} else {
		/* S10 port: the plug-in logs this for the first functions (boot 72). */
		say(why, why_size, "%u of %u declared constants supplied (%u named decls)", supplied, f->num_constants,
		    num_decls);
	}
	stall_add(STALL_FUNCTION, now_us() - made0);
	return f;
}

/*
 * Round 159 (boot 175): a function with those a pipeline links to it (MTLLinkedFunctions). iOS's icons are drawn so:
 * RenderBox's shader calls "custom_fn" and only declares it, and the pipeline says which function that is. Without
 * this the shader was refused, or drew without its effect.
 */
static struct b2l_mtl_function *
function_linked(struct b2l_mtl_function *of, const struct b2l_mtl_linked *linked, uint32_t count, char *why, size_t why_size)
{
	if (of == NULL || of->num_linked != 0 || count == 0 || count > B2L_MTL_MOST_LINKED) {
		say(why, why_size, "%u functions to link", count);
		return NULL;
	}
	struct b2l_mtl_function *f = calloc(1, sizeof(*f));
	void *mem = f != NULL ? ralloc_context(NULL) : NULL;
	struct b2l_mtl_linked *list = mem != NULL ? rzalloc_array(mem, struct b2l_mtl_linked, count) : NULL;
	if (list == NULL) {
		ralloc_free(mem);
		free(f);
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&f->base, function_destroy);
	pthread_mutex_init(&f->lock, NULL);
	f->library = obj_ref(of->library);
	f->index = of->index;
	f->mem = mem;
	f->constants = of->constants;
	f->num_constants = of->num_constants;
	f->decls = of->decls;
	f->num_decls = of->num_decls;
	f->stage = of->stage;
	f->of = obj_ref(of);
	f->linked = list;
	for (uint32_t i = 0; i < count; i++) {
		list[i].name = ralloc_strdup(mem, linked[i].name);
		list[i].function = obj_ref(linked[i].function);
		f->num_linked++;
	}
	return f;
}

static int32_t
function_stage(struct b2l_mtl_function *f)
{
	return f != NULL ? f->stage : -1;
}

static const char *
function_name(struct b2l_mtl_function *f)
{
	return f != NULL ? f->library->lib.functions[f->index].name : NULL;
}

/*
 * Round 143: the argument buffer a function takes, for Metal's -newArgumentEncoderWithBufferIndex: (VectorKit's way).
 */
/* b2l_mtl.h, version 14 */
static const void *
function_library(struct b2l_mtl_function *f, size_t *size)
{
	*size = f != NULL ? f->library->thin_size : 0;
	return f != NULL ? f->library->thin : NULL;
}

static bool
function_arguments_off(struct b2l_mtl_function *f, uint32_t off[B2L_MTL_MOST_ARGUMENTS / 32], uint32_t *count)
{
	_Static_assert(B2L_MTL_MOST_ARGUMENTS == AIR_MOST_ARGS, "as many as the translator tells");
	if (f == NULL) {
		return false;
	}
	void *mem = ralloc_context(NULL);
	const struct air_metallib_function *mf = &f->library->lib.functions[f->index];
	modules_reading(f->library->dev, 1);
	const struct air_to_nir_options options = {
		.constants = f->constants, .num_constants = f->num_constants, .interface_only = true,
		.module = library_module(f->library, f->index),
	};
	struct air_shader_info info;
	const char *error = NULL;
	(void)air_to_nir(mem, mf->bitcode, mf->bitcode_size, NULL, &options, f->library->dev->nir_options, &info, &error);
	modules_reading(f->library->dev, -1);
	*count = info.num_args;
	memcpy(off, info.args_off, sizeof(info.args_off));
	ralloc_free(mem);
	return info.num_args != 0;
}

/* b2l_mtl.h, version 15 */
static bool
function_constant(struct b2l_mtl_function *f, uint32_t which, struct b2l_mtl_constant_decl *decl)
{
	if (f == NULL || which >= f->num_decls) {
		return false;
	}
	*decl = (struct b2l_mtl_constant_decl){
		.name = f->decls[which].name, .type = f->decls[which].type_name, .index = f->decls[which].index,
		.required = f->decls[which].required,
	};
	return true;
}

/* b2l_mtl.h, version 16 */
static char *
kept_text(char **at, const char *text)
{
	char *const to = *at;
	const size_t size = text != NULL ? strlen(text) + 1 : 1;
	memcpy(to, text != NULL ? text : "", size);
	*at += size;
	return to;
}

static struct b2l_mtl_signature *
function_signature(struct b2l_mtl_function *f, char *why, size_t why_size)
{
	/* the two are one shape, told twice so that iOS's side needs no header of the translator */
	_Static_assert(sizeof(struct b2l_mtl_signature_type) == sizeof(struct air_signature_type) &&
	    sizeof(struct b2l_mtl_signature_field) == sizeof(struct air_signature_field) &&
	    sizeof(struct b2l_mtl_signature) == sizeof(struct air_signature) &&
	    offsetof(struct b2l_mtl_signature_type, depth) == offsetof(struct air_signature_type, depth) &&
	    offsetof(struct b2l_mtl_signature_type, element) == offsetof(struct air_signature_type, element) &&
	    offsetof(struct b2l_mtl_signature_field, type) == offsetof(struct air_signature_field, type) &&
	    offsetof(struct b2l_mtl_signature, returns) == offsetof(struct air_signature, returns), "as nir_air.h has them");
	struct b2l_mtl_signature *out = NULL;

	why[0] = 0;
	if (f == NULL) {
		return NULL;
	}
	void *mem = ralloc_context(NULL);
	const struct air_metallib_function *mf = &f->library->lib.functions[f->index];
	modules_reading(f->library->dev, 1);
	const struct air_module *module = library_module(f->library, f->index);
	const char *error = NULL;
	if (module == NULL) {
		module = air_module_open(mem, mf->bitcode, mf->bitcode_size, &error);
	}
	const struct air_signature *s = module != NULL ? air_module_signature_of(mem, module, mf->name, &error) : NULL;
	modules_reading(f->library->dev, -1);
	if (error != NULL) {
		say(why, why_size, "%s", error);
	}
	if (s != NULL) {
		const size_t types = s->num_types * sizeof(*s->types), fields = s->num_fields * sizeof(*s->fields);
		size_t names = 0;
		for (uint32_t i = 0; i < s->num_types; i++) {
			names += (s->types[i].name != NULL ? strlen(s->types[i].name) : 0) + 1;
		}
		for (uint32_t i = 0; i < s->num_fields; i++) {
			names += (s->fields[i].name != NULL ? strlen(s->fields[i].name) : 0) + 1;
		}
		out = malloc(sizeof(*out) + types + fields + names);
		if (out != NULL) {
			memcpy(out, s, sizeof(*out));
			out->types = (struct b2l_mtl_signature_type *)(out + 1);
			out->fields = (struct b2l_mtl_signature_field *)((char *)out->types + types);
			char *at = (char *)out->fields + fields;
			if (types != 0) {
				memcpy(out->types, s->types, types);
			}
			if (fields != 0) {
				memcpy(out->fields, s->fields, fields);
			}
			for (uint32_t i = 0; i < out->num_types; i++) {
				out->types[i].name = kept_text(&at, s->types[i].name);
			}
			for (uint32_t i = 0; i < out->num_fields; i++) {
				out->fields[i].name = kept_text(&at, s->fields[i].name);
			}
		} else {
			say(why, why_size, "no memory");
		}
	}
	ralloc_free(mem);
	return out;
}

static int32_t
function_argument_buffer(struct b2l_mtl_function *f, uint32_t buffer, const uint32_t *path, uint32_t steps,
    struct b2l_mtl_argument_member *members, uint32_t max, uint32_t *size, char *why, size_t why_size)
{
	if (f == NULL) {
		say(why, why_size, "no function");
		return -1;
	}
	void *mem = ralloc_context(NULL);
	const struct air_metallib_function *mf = &f->library->lib.functions[f->index];
	modules_reading(f->library->dev, 1);
	const struct air_module *module = library_module(f->library, f->index);
	const char *error = NULL;
	if (module == NULL) {
		module = air_module_open(mem, mf->bitcode, mf->bitcode_size, &error);
	}
	struct air_set_member *found = NULL;
	unsigned bytes = 0, ids[AIR_ARGBUF_STEPS] = { 0 };
	int count = -1;
	if (steps > AIR_ARGBUF_STEPS) {
		error = "a set inside too many others";
	} else if (module != NULL) {
		for (uint32_t i = 0; i < steps; i++) {
			ids[i] = path[i];
		}
		count = air_module_argument_buffer(mem, module, buffer, ids, steps, &found, &bytes, &error);
	}
	modules_reading(f->library->dev, -1);
	if (count < 0) {
		say(why, why_size, "%s", error != NULL ? error : "the module cannot be read");
	}
	for (int i = 0; i < count && (uint32_t)i < max; i++) {
		static const uint32_t kinds[] = {
			[AIR_SET_VALUE] = B2L_MTL_ARGUMENT_VALUE, [AIR_SET_BUFFER] = B2L_MTL_ARGUMENT_BUFFER,
			[AIR_SET_TEXTURE] = B2L_MTL_ARGUMENT_TEXTURE, [AIR_SET_SAMPLER] = B2L_MTL_ARGUMENT_SAMPLER,
			[AIR_SET_SET] = B2L_MTL_ARGUMENT_SET, [AIR_SET_OTHER] = B2L_MTL_ARGUMENT_OTHER,
		};
		members[i] = (struct b2l_mtl_argument_member){
			.id = found[i].id, .count = found[i].count, .offset = found[i].offset, .stride = found[i].stride,
			.size = found[i].size, .kind = kinds[found[i].kind],
		};
	}
	if (size != NULL) {
		*size = bytes;
	}
	ralloc_free(mem);
	return count;
}

static void
function_release(struct b2l_mtl_function *f)
{
	obj_unref(f);
}

static unsigned
count_instrs(nir_shader *nir)
{
	unsigned n = 0;
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				n++;
			}
		}
	}
	return n;
}

/* NIR's usual clean-up to a fixed point: what folding the constants left. */
static void
tidy(nir_shader *nir)
{
	bool progress = true;
	for (unsigned i = 0; progress && i < 16; i++) {
		progress = false;
		progress |= nir_copy_prop(nir);
		progress |= nir_opt_constant_folding(nir);
		progress |= nir_opt_dce(nir);
		progress |= nir_opt_dead_cf(nir);
		progress |= nir_opt_cse(nir);
	}
}

/* M4: what a translation depends on, the function's bitcode and the
 * constants as given (which were supplied, and their bits). */
static void
function_key(const struct b2l_mtl_function *f, unsigned char sha1[20])
{
	const struct air_metallib_function *mf = &f->library->lib.functions[f->index];
	struct mesa_sha1 ctx;
	_mesa_sha1_init(&ctx);
	_mesa_sha1_update(&ctx, mf->bitcode, mf->bitcode_size);
	/* Round 104: a function translated without its discards (B2L_AIR_NODEMOTE,
	 * air_intrinsics.c) is another translation, in memory and on disk. */
	const char *keep = getenv("B2L_AIR_NODEMOTE");
	if (keep != NULL && mf->name != NULL && strcmp(keep, mf->name) == 0) {
		static const char salt[] = "b2l:nodemote";
		_mesa_sha1_update(&ctx, salt, sizeof(salt));
		static unsigned noted;
		if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) == 0) {
			b2l_drm_note("mtl M2: %s is translated without its discards (B2L_AIR_NODEMOTE: a test)", mf->name);
		}
	}
	for (unsigned k = 0; k < f->num_constants; k++) {
		const uint64_t entry[3] = { f->constants[k].index, f->constants[k].bits, f->constants[k].supplied };
		_mesa_sha1_update(&ctx, entry, sizeof(entry));
		if (f->constants[k].bits_hi != 0) {     /* a wider value; the key of others unchanged */
			_mesa_sha1_update(&ctx, &f->constants[k].bits_hi, sizeof(f->constants[k].bits_hi));
		}
	}
	for (unsigned k = 0; k < f->num_linked; k++) {   /* round 159: the shader is these too, under these names */
		static const char salt[] = "b2l:linked";
		unsigned char own[20];
		function_key(f->linked[k].function, own);
		_mesa_sha1_update(&ctx, salt, sizeof(salt));
		_mesa_sha1_update(&ctx, f->linked[k].name, strlen(f->linked[k].name) + 1);
		_mesa_sha1_update(&ctx, own, sizeof(own));
	}
	_mesa_sha1_final(&ctx, sha1);
}

/* M4: an earlier translation of the same function with the same constants
 * (Core Animation makes a new MTLFunction for every pipeline): shared, its
 * NIR cloned by each pipeline as f's own would be. */
static bool
function_share(struct b2l_mtl_device *dev, struct b2l_mtl_function *f, const unsigned char sha1[20])
{
	struct b2l_mtl_function *twin = NULL;
	pthread_mutex_lock(&dev->functions_lock);
	for (unsigned i = 0; i < ARRAY_SIZE(dev->translated); i++) {
		if (dev->translated[i].function != NULL && memcmp(dev->translated[i].sha1, sha1, 20) == 0) {
			twin = obj_ref(dev->translated[i].function);
			break;
		}
	}
	/* round 177: a refused one is kept as well. Its key covers its bytes and its constants, so the answer cannot change, and an app
	 * that asks again at every picture paid for the whole translation each time. */
	const bool refused = twin != NULL && twin->failed;
	unsigned hits = twin != NULL && !refused ? ++dev->translated_hits : 0;
	if (twin != NULL) {
		dev->translated_saved_ms += twin->translate_ms;
	}
	unsigned saved = dev->translated_saved_ms;
	pthread_mutex_unlock(&dev->functions_lock);
	if (twin == NULL) {
		return false;
	}
	if (refused) {
		f->failed = true;
		memcpy(f->error, twin->error, sizeof(f->error));
		obj_unref(twin);
		return true;
	}
	f->twin = twin;
	f->nir = twin->nir;
	f->info = twin->info;
	f->instructions = twin->instructions;
	f->translate_ms = 0;
	if (hits <= 40 || hits % 100 == 0) {
		b2l_drm_detail("mtl M4: %s: translated before with the same constants, shared (%u ms saved; %u shared, "
		    "%u ms in all)", twin->library->lib.functions[twin->index].name, twin->translate_ms, hits, saved);
	}
	return true;
}

static void
function_keep(struct b2l_mtl_device *dev, struct b2l_mtl_function *f, const unsigned char sha1[20])
{
	pthread_mutex_lock(&dev->functions_lock);
	struct translated_function *slot = &dev->translated[dev->translated_next++ % ARRAY_SIZE(dev->translated)];
	struct b2l_mtl_function *old = slot->function;
	memcpy(slot->sha1, sha1, 20);
	slot->function = obj_ref(f);
	pthread_mutex_unlock(&dev->functions_lock);
	obj_unref(old);
}

/*
 * M4 (boot 89): with Panfrost's shaders read from the disk cache, the AIR
 * translation was what remained: 217 pipelines, 40 s of translating in a
 * boot, up to 2.2 s at a time (the lock screen's stops). A translated function
 * (its NIR, cleaned up, and the air_shader_info beside it) is stored in the
 * same disk cache by its key (function_key: bitcode and constants), and the
 * next boot reads it back instead of translating. The key holds B2L_LAYER_ID,
 * a SHA-1 of every file under scripts/mesa, the translator included (the
 * cache's own name for the driver covers only what compiles, round 144).
 */
#define AIR_DISK_MAGIC 0x42324c41u              /* "B2LA" */
#define AIR_DISK_VERSION 3u                      /* round 179: 2, with air_argbuf_pick; 3, with a varying's component, an image's levels and threadgroup_places */
#define ARGBUF_STEPS 0x80000000u                /* in front of the number of an argument buffer's addresses */

static struct disk_cache *
air_disk(struct b2l_mtl_device *dev)
{
	return dev->screen->get_disk_shader_cache != NULL ? dev->screen->get_disk_shader_cache(dev->screen) : NULL;
}

static void
air_disk_key(struct disk_cache *dc, const unsigned char key[20], cache_key out)
{
	unsigned char data[28 + sizeof(B2L_LAYER_ID)];
	memcpy(data, "b2l:air:", 8);
	memcpy(data + 8, key, 20);
	memcpy(data + 28, B2L_LAYER_ID, sizeof(B2L_LAYER_ID));
	disk_cache_compute_key(dc, data, sizeof(data), out);
}

static void
blob_write_str(struct blob *b, const char *s)
{
	blob_write_uint8(b, s != NULL);
	if (s != NULL) {
		blob_write_string(b, s);
	}
}

static const char *
blob_read_str(struct blob_reader *r, void *mem)
{
	if (!blob_read_uint8(r)) {
		return NULL;
	}
	const char *s = blob_read_string(r);
	return s != NULL ? ralloc_strdup(mem, s) : NULL;
}

static void
air_info_write(struct blob *b, const struct air_shader_info *info)
{
	blob_write_uint32(b, AIR_DISK_MAGIC);
	blob_write_uint32(b, AIR_DISK_VERSION);
	blob_write_uint32(b, (uint32_t)info->stage);
	blob_write_str(b, info->entry_point);
	blob_write_uint32(b, info->num_resources);
	for (unsigned i = 0; i < info->num_resources; i++) {
		const struct air_resource *r = &info->resources[i];
		blob_write_uint32(b, (uint32_t)r->kind);
		blob_write_uint32(b, r->index);
		blob_write_uint32(b, r->size);
		blob_write_uint8(b, r->read);
		blob_write_uint8(b, r->write);
		blob_write_uint8(b, r->ir_write);
		blob_write_uint8(b, r->null_texture);
		blob_write_uint32(b, r->level_of);
		blob_write_uint32(b, r->level);
		blob_write_uint32(b, r->param);
		blob_write_str(b, r->name);
		blob_write_str(b, r->type_name);
		blob_write_uint8(b, r->inline_sampler);
		blob_write_uint64(b, r->sampler_state);
		blob_write_bytes(b, &r->sampler, sizeof(r->sampler));
		blob_write_uint32(b, (uint32_t)r->raster_order_group);
		blob_write_uint32(b, r->argbuf_set);
		blob_write_uint32(b, r->argbuf_id);
		/* round 143: a record of before has a byte offset here, below 2^31, and is made again if it has a set */
		blob_write_uint32(b, r->argbuf_set == ~0u ? 0 : ARGBUF_STEPS | r->argbuf_steps);
		for (unsigned k = 0; r->argbuf_set != ~0u && k < r->argbuf_steps; k++) {
			blob_write_uint32(b, r->argbuf_path[k]);
		}
		blob_write_uint32(b, r->argbuf_set == ~0u ? AIR_PICK_NONE : (uint32_t)r->pick.by);
		if (r->argbuf_set != ~0u && r->pick.by != AIR_PICK_NONE) {
			const uint32_t pick[] = { r->pick.set, r->pick.steps, r->pick.offset, r->pick.stride, r->pick.scale,
			    r->pick.first, r->pick.end };
			blob_write_str(b, r->pick.link);
			blob_write_bytes(b, pick, sizeof(pick));
			blob_write_bytes(b, r->pick.path, sizeof(r->pick.path));
		}
	}
	blob_write_uint32(b, info->num_varyings);
	for (unsigned i = 0; i < info->num_varyings; i++) {
		const struct air_varying *v = &info->varyings[i];
		blob_write_str(b, v->name);
		blob_write_str(b, v->link);
		blob_write_uint32(b, v->slot);
		blob_write_uint32(b, v->component);
		blob_write_uint32(b, v->components);
		blob_write_uint8(b, v->flat);
		blob_write_uint8(b, v->centroid);
		blob_write_uint8(b, v->sample);
		blob_write_uint8(b, v->no_perspective);
		blob_write_uint8(b, v->instance);
	}
	blob_write_uint32(b, info->num_vertex_attributes);
	for (unsigned i = 0; i < info->num_vertex_attributes; i++) {
		const struct air_vertex_attribute *a = &info->vertex_attributes[i];
		blob_write_uint32(b, a->index);
		blob_write_uint32(b, a->location);
		blob_write_uint32(b, a->components);
		blob_write_uint32(b, a->driver_location);
		blob_write_uint32(b, a->bit_size);
		blob_write_uint32(b, (uint32_t)a->base_type);
		blob_write_str(b, a->name);
		blob_write_str(b, a->type_name);
		blob_write_uint8(b, a->used);
		blob_write_str(b, a->function_constant);
	}
	blob_write_uint32(b, info->vertex_attributes_read);
	blob_write_uint32(b, info->num_render_targets);
	blob_write_uint32(b, info->fbfetch_targets);
	blob_write_uint32(b, info->raster_order_groups);
	blob_write_uint32(b, info->num_notes);
	for (unsigned i = 0; i < info->num_notes; i++) {
		blob_write_str(b, info->notes[i]);
	}
	blob_write_uint32(b, info->threadgroup_bytes);
	blob_write_uint8(b, info->has_threadgroup_arg);
	blob_write_uint32(b, info->threadgroup_arg_base);
	blob_write_uint32(b, info->threadgroup_places);
}

static bool
air_info_read(struct blob_reader *r, void *mem, struct air_shader_info *info)
{
	memset(info, 0, sizeof(*info));
	if (blob_read_uint32(r) != AIR_DISK_MAGIC || blob_read_uint32(r) != AIR_DISK_VERSION) {
		return false;
	}
	info->stage = (gl_shader_stage)blob_read_uint32(r);
	info->entry_point = blob_read_str(r, mem);
	info->num_resources = blob_read_uint32(r);
	if (r->overrun || info->num_resources > 4096) {
		return false;
	}
	info->resources = rzalloc_array(mem, struct air_resource, MAX2(info->num_resources, 1));
	for (unsigned i = 0; i < info->num_resources && !r->overrun; i++) {
		struct air_resource *x = &info->resources[i];
		x->kind = (enum air_resource_kind)blob_read_uint32(r);
		x->index = blob_read_uint32(r);
		x->size = blob_read_uint32(r);
		x->read = blob_read_uint8(r);
		x->write = blob_read_uint8(r);
		x->ir_write = blob_read_uint8(r);
		x->null_texture = blob_read_uint8(r);
		x->level_of = blob_read_uint32(r);
		x->level = blob_read_uint32(r);
		x->param = blob_read_uint32(r);
		x->name = blob_read_str(r, mem);
		x->type_name = blob_read_str(r, mem);
		x->inline_sampler = blob_read_uint8(r);
		x->sampler_state = blob_read_uint64(r);
		blob_copy_bytes(r, &x->sampler, sizeof(x->sampler));
		x->raster_order_group = (int)blob_read_uint32(r);
		x->argbuf_set = blob_read_uint32(r);
		x->argbuf_id = blob_read_uint32(r);
		const uint32_t steps = blob_read_uint32(r);
		if (x->argbuf_set != ~0u) {
			x->argbuf_steps = steps & ~ARGBUF_STEPS;
			if ((steps & ARGBUF_STEPS) == 0 || x->argbuf_steps == 0 || x->argbuf_steps > AIR_ARGBUF_STEPS) {
				return false;
			}
			for (unsigned k = 0; k < x->argbuf_steps; k++) {
				x->argbuf_path[k] = blob_read_uint32(r);
			}
		}
		x->pick.by = (enum air_pick_by)blob_read_uint32(r);
		if (x->pick.by != AIR_PICK_NONE) {
			uint32_t pick[7] = { 0 };
			x->pick.link = blob_read_str(r, mem);
			blob_copy_bytes(r, pick, sizeof(pick));
			blob_copy_bytes(r, x->pick.path, sizeof(x->pick.path));
			if (x->argbuf_set == ~0u || x->pick.by > AIR_PICK_INPUT || pick[1] > AIR_ARGBUF_STEPS ||
			    (x->pick.by == AIR_PICK_INPUT) != (x->pick.link != NULL)) {
				return false;
			}
			x->pick.set = pick[0];
			x->pick.steps = pick[1];
			x->pick.offset = pick[2];
			x->pick.stride = pick[3];
			x->pick.scale = pick[4];
			x->pick.first = pick[5];
			x->pick.end = pick[6];
		}
	}
	info->num_varyings = blob_read_uint32(r);
	if (r->overrun || info->num_varyings > 4096) {
		return false;
	}
	info->varyings = rzalloc_array(mem, struct air_varying, MAX2(info->num_varyings, 1));
	for (unsigned i = 0; i < info->num_varyings && !r->overrun; i++) {
		struct air_varying *v = &info->varyings[i];
		v->name = blob_read_str(r, mem);
		v->link = blob_read_str(r, mem);
		v->slot = blob_read_uint32(r);
		v->component = blob_read_uint32(r);
		v->components = blob_read_uint32(r);
		v->flat = blob_read_uint8(r);
		v->centroid = blob_read_uint8(r);
		v->sample = blob_read_uint8(r);
		v->no_perspective = blob_read_uint8(r);
		v->instance = blob_read_uint8(r);
	}
	info->num_vertex_attributes = blob_read_uint32(r);
	if (r->overrun || info->num_vertex_attributes > 4096) {
		return false;
	}
	info->vertex_attributes = rzalloc_array(mem, struct air_vertex_attribute, MAX2(info->num_vertex_attributes, 1));
	for (unsigned i = 0; i < info->num_vertex_attributes && !r->overrun; i++) {
		struct air_vertex_attribute *a = &info->vertex_attributes[i];
		a->index = blob_read_uint32(r);
		a->location = blob_read_uint32(r);
		a->components = blob_read_uint32(r);
		a->driver_location = blob_read_uint32(r);
		a->bit_size = blob_read_uint32(r);
		a->base_type = (enum air_attribute_base_type)blob_read_uint32(r);
		a->name = blob_read_str(r, mem);
		a->type_name = blob_read_str(r, mem);
		a->used = blob_read_uint8(r);
		a->function_constant = blob_read_str(r, mem);
	}
	info->vertex_attributes_read = blob_read_uint32(r);
	info->num_render_targets = blob_read_uint32(r);
	info->fbfetch_targets = blob_read_uint32(r);
	info->raster_order_groups = blob_read_uint32(r);
	info->num_notes = blob_read_uint32(r);
	if (r->overrun || info->num_notes > 4096) {
		return false;
	}
	info->notes = rzalloc_array(mem, const char *, MAX2(info->num_notes, 1));
	for (unsigned i = 0; i < info->num_notes && !r->overrun; i++) {
		info->notes[i] = blob_read_str(r, mem);
	}
	info->threadgroup_bytes = blob_read_uint32(r);
	info->has_threadgroup_arg = blob_read_uint8(r);
	info->threadgroup_arg_base = blob_read_uint32(r);
	info->threadgroup_places = blob_read_uint32(r);
	return !r->overrun && info->threadgroup_places <= B2L_MTL_MAX_BUFFERS;
}

static bool
function_from_disk(struct b2l_mtl_device *dev, struct b2l_mtl_function *f, const unsigned char key[20])
{
	struct disk_cache *dc = air_disk(dev);
	if (dc == NULL) {
		return false;
	}
	cache_key ck;
	air_disk_key(dc, key, ck);
	size_t size = 0;
	void *data = disk_cache_get(dc, ck, &size);
	if (data == NULL) {
		return false;
	}
	struct blob_reader r;
	blob_reader_init(&r, data, size);
	struct air_shader_info info;
	bool ok = air_info_read(&r, f->mem, &info);
	nir_shader *nir = ok ? nir_deserialize(f->mem, dev->nir_options, &r) : NULL;
	ok = nir != NULL && !r.overrun;
	free(data);
	if (!ok) {
		return false;
	}
	f->nir = nir;
	f->info = info;
	f->instructions = count_instrs(nir);
	return true;
}

static void
function_to_disk(struct b2l_mtl_device *dev, struct b2l_mtl_function *f, const unsigned char key[20])
{
	struct disk_cache *dc = air_disk(dev);
	if (dc == NULL || f->nir == NULL) {
		return;
	}
	struct blob b;
	blob_init(&b);
	air_info_write(&b, &f->info);
	nir_serialize(&b, f->nir, false);
	if (!b.out_of_memory) {
		cache_key ck;
		air_disk_key(dc, key, ck);
		disk_cache_put(dc, ck, b.data, b.size, NULL);
	}
	blob_finish(&b);
}

/* Translated once, with the function's constants, and kept. */
static bool
function_translate(struct b2l_mtl_device *dev, struct b2l_mtl_function *f)
{
	pthread_mutex_lock(&f->lock);
	unsigned char key[20];
	bool keyed = false;
	if (f->nir == NULL && !f->failed) {
		function_key(f, key);
		memcpy(f->key, key, sizeof(key));
		f->keyed = true;
		keyed = true;
		if (function_share(dev, f, key)) {
			keyed = false;
		}
	}
	if (f->nir == NULL && !f->failed && keyed) {
		const uint64_t d0 = now_us();
		if (function_from_disk(dev, f, key)) {
			f->translate_ms = (uint32_t)((now_us() - d0) / 1000);
			static unsigned from_disk;
			const unsigned n = __atomic_add_fetch(&from_disk, 1, __ATOMIC_RELAXED);
			if (n <= 24 || n % 100 == 0) {
				b2l_drm_detail("mtl M4: %s: translation read from the disk cache in %u ms (%u so far)",
				    f->library->lib.functions[f->index].name, f->translate_ms, n);
			}
			function_keep(dev, f, key);
			keyed = false;
		}
	}
	if (f->nir == NULL && !f->failed) {
		const struct air_metallib_function *mf = &f->library->lib.functions[f->index];
		struct air_to_nir_options options;
		memset(&options, 0, sizeof(options));
		options.constants = f->constants;
		options.num_constants = f->num_constants;
		struct air_linked_function links[B2L_MTL_MOST_LINKED];
		memset(links, 0, sizeof(links));
		modules_reading(dev, 1);
		for (unsigned i = 0; i < f->num_linked; i++) {
			const struct b2l_mtl_function *g = f->linked[i].function;
			const struct air_metallib_function *mg = &g->library->lib.functions[g->index];
			links[i].name = f->linked[i].name;
			links[i].bitcode = mg->bitcode;
			links[i].size = mg->bitcode_size;
			links[i].module = library_module(g->library, g->index);
			links[i].constants = g->constants;
			links[i].num_constants = g->num_constants;
		}
		options.linked = links;
		options.num_linked = f->num_linked;
		const char *error = NULL;
		uint64_t t0 = now_us();
		options.module = library_module(f->library, f->index);
		f->nir = air_to_nir(f->mem, mf->bitcode, mf->bitcode_size, NULL, &options, dev->nir_options, &f->info,
		    &error);
		modules_reading(dev, -1);
		if (f->nir == NULL) {
			f->failed = true;
			snprintf(f->error, sizeof(f->error), "%s: %s", mf->name, error != NULL ? error : "refused");
		} else {
			/* round 146: before anything else, so that the choices of a known place fold */
			static unsigned noted;
			const struct b2l_const_tables t = b2l_const_tables(f->nir);
			if ((t.reads != 0 || t.left != 0) && (t.left != 0 || __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24)) {
				b2l_drm_detail("mtl M2: %s: %u reads of a table of constants made choices, of %u places at most%s",
				    mf->name, t.reads, t.places, t.left != 0 ? "; SOME LEFT, they read 0" : "");
			}
			tidy(f->nir);
			f->instructions = count_instrs(f->nir);
		}
		f->translate_ms = (uint32_t)((now_us() - t0) / 1000);
		if (keyed) {
			function_keep(dev, f, key);
			if (f->nir != NULL) {
				function_to_disk(dev, f, key);
			}
		}
	}
	bool ok = f->nir != NULL;
	pthread_mutex_unlock(&f->lock);
	return ok;
}

/* ---- render pipelines ---- */

/* What a stage of a pipeline reads, from its functions' interface (M2b):
 * Metal's [[buffer(n)]] constant is UBO n, a device buffer SSBO n,
 * [[texture(n)]] sampler view n, [[sampler(n)]] sampler state n. */
struct stage_bindings {
	unsigned ubos;                          /* the shader's UBO count, before Panfrost's sysvals */
	uint32_t ssbo_mask, ssbo_written;
	uint32_t texture_mask, null_texture_mask;
	uint32_t sampler_mask;
	uint32_t image_mask, image_written;     /* textures written (storage images) */
	uint8_t level_of[B2L_MTL_MAX_TEXTURES], level[B2L_MTL_MAX_TEXTURES];    /* round 179: a unit that is one level of image level_of - 1 */
	void *inline_samplers[B2L_MTL_MAX_SAMPLERS];    /* constexpr samplers, made here */
	/* round 143: the resources that are members of argument buffers (b2l_argbuf.h) */
	unsigned nargs, args_left_out;
	struct b2l_arg args[48];
	/* round 179: those chosen by the instance: args[i] by picks[pick_of[i] - 1] */
	uint8_t npicks, pick_of[48];
	struct b2l_pick picks[12];
	/* round 122: the bytes of each constant buffer the shader reads when it
	 * reads fixed ones only, 0 when it also computes where to read */
	uint32_t ubo_bytes[B2L_MTL_MAX_BUFFERS];
	/* round 128: the Metal buffer index of each UBO: its own number, or what
	 * compact_ubos() left of them */
	uint8_t ubo_slot[B2L_MTL_MAX_BUFFERS];
	uint32_t ubos_read;                     /* compact_ubos: the Metal indexes, 0 when left as they were */
	uint32_t wide_able;                     /* round 172, wide_get(): the Metal indexes of arrays with no known end */
};

struct wide_code;

struct b2l_mtl_render_pipeline {
	struct obj base;
	struct b2l_mtl_device *dev;
	struct b2l_mtl_function *vertex, *fragment;     /* held */
	void *vs, *fs, *blend, *velems;
	unsigned num_elements;
	uint32_t vb_mask;                       /* vertex buffer slots the elements read */
	unsigned vb_count;                      /* the highest of them + 1 */
	int zero_slot;                          /* the slot of the attributes not described, -1: none */
	bool point_size;                        /* the vertex function writes [[point_size]] */
	unsigned clip_planes;                   /* how many [[clip_distance]] it writes, 0 to 8 */
	bool vs_shared, fs_shared;              /* M4: vs, fs are entries of dev->shaders */
	struct stage_bindings bind[2];          /* B2L_MTL_VERTEX, B2L_MTL_FRAGMENT */
	struct wide_code *wide[2];                   /* round 172; NULL: nothing in it can be longer than a UBO */
	struct b2l_mtl_render_pipeline_desc desc;
};

/* M4: a shader's identity, the SHA-1 of its final NIR; false if it could not
 * be serialized (then it is not shared). */
static bool
shader_key(const nir_shader *nir, unsigned char sha1[20])
{
	struct blob blob;
	blob_init(&blob);
	nir_serialize(&blob, nir, false);
	bool ok = !blob.out_of_memory;
	if (ok) {
		_mesa_sha1_compute(blob.data, blob.size, sha1);
	}
	blob_finish(&blob);
	return ok;
}

static void
shader_delete(struct b2l_mtl_device *dev, void *cso, gl_shader_stage stage)
{
	if (stage == MESA_SHADER_VERTEX) {
		dev->pipe->delete_vs_state(dev->pipe, cso);
	} else {
		dev->pipe->delete_fs_state(dev->pipe, cso);
	}
}

/*
 * M4: the Panfrost shader for this NIR, which the driver then owns: one made
 * before for the same NIR if there is one (the NIR is freed), otherwise a new
 * one, kept for later pipelines while there is room (an entry no pipeline
 * holds makes room). Under dev->lock. *shared: the shader is an entry
 * (shader_put gives it back); *ms: the time it took to make, 0 if shared.
 */
static void *
shader_get(struct b2l_mtl_device *dev, nir_shader *nir, const unsigned char *key, bool *shared, bool *hit,
    uint32_t *ms)
{
	const gl_shader_stage stage = nir->info.stage;
	struct shared_shader *empty = NULL, *idle = NULL;
	*shared = *hit = false;
	*ms = 0;
	for (unsigned i = 0; key != NULL && i < ARRAY_SIZE(dev->shaders); i++) {
		struct shared_shader *s = &dev->shaders[i];
		if (s->cso == NULL) {
			if (empty == NULL) {
				empty = s;
			}
			continue;
		}
		if (s->stage == stage && memcmp(s->sha1, key, 20) == 0) {
			s->users++;
			dev->shader_hits++;
			dev->shader_saved_ms += s->compile_ms;
			*shared = *hit = true;
			ralloc_free(nir);
			return s->cso;
		}
		if (s->users == 0 && idle == NULL) {
			idle = s;
		}
	}
	struct pipe_shader_state state;
	memset(&state, 0, sizeof(state));
	state.type = PIPE_SHADER_IR_NIR;
	state.ir.nir = nir;
	const uint64_t t0 = now_us();
	void *cso = stage == MESA_SHADER_VERTEX ? dev->pipe->create_vs_state(dev->pipe, &state) :
	    dev->pipe->create_fs_state(dev->pipe, &state);
	*ms = (uint32_t)((now_us() - t0) / 1000);
	struct shared_shader *slot = empty != NULL ? empty : idle;
	if (cso == NULL || key == NULL || slot == NULL) {
		return cso;
	}
	if (slot->cso != NULL) {
		shader_delete(dev, slot->cso, slot->stage);
	}
	memcpy(slot->sha1, key, 20);
	slot->stage = stage;
	slot->cso = cso;
	slot->users = 1;
	slot->compile_ms = *ms;
	*shared = true;
	return cso;
}

/* Under dev->lock. */
static void
shader_put(struct b2l_mtl_device *dev, void *cso, gl_shader_stage stage, bool shared)
{
	if (cso == NULL) {
		return;
	}
	if (shared) {
		for (unsigned i = 0; i < ARRAY_SIZE(dev->shaders); i++) {
			if (dev->shaders[i].cso == cso) {
				if (dev->shaders[i].users != 0) {
					dev->shaders[i].users--;
				}
				return;
			}
		}
	}
	shader_delete(dev, cso, stage);
}

/*
 * Round 172 (the planets of the Astronomy wallpaper, cut off in the middle of a row).
 *
 * Metal's `constant' buffers are UBOs here, and a UBO of this GPU ends after 64 KB: what lies further on reads zero. On Apple's
 * GPUs they have no end. NanoUniverse keeps the 24 patches of a planet, 17 by 17 vertices of 16 bytes each, in one constant
 * array: 110976 bytes. The first 4096 vertices came, fourteen patches and two rows of the next, and nothing of the rest.
 *
 * A stage that computes where it reads in an array whose length its function does not say keeps its NIR. At a draw where such an
 * array has more than a UBO shows, the stage is made once more with that array read from memory, as Metal's `device' buffers are.
 * Only then: a UBO that is read past its end gives zero, memory that is read past its end ends the job.
 */
#define UBO_MOST                65536u
#define WIDE_KINDS              4

struct wide_code {
	size_t size;
	uint8_t *nir;                   /* serialized */
	uint32_t made;
	struct {
		uint32_t mask;          /* the Metal indexes read from memory */
		void *cso;              /* NULL: Panfrost refused it */
	} of[WIDE_KINDS];
};

static struct wide_code *
wide_keep(const nir_shader *nir, uint32_t able)
{
	struct wide_code *w = able != 0 ? calloc(1, sizeof(*w)) : NULL;
	if (w == NULL) {
		return NULL;
	}
	struct blob blob;
	blob_init(&blob);
	nir_serialize(&blob, nir, true);
	if (!blob.out_of_memory && (w->nir = malloc(blob.size)) != NULL) {
		memcpy(w->nir, blob.data, blob.size);
		w->size = blob.size;
	}
	blob_finish(&blob);
	if (w->nir == NULL) {
		free(w);
		return NULL;
	}
	return w;
}

/* The loads of the constant buffers in `mask' (Metal indexes; slot[]: the index of each UBO) as loads from memory. */
static unsigned
constants_from_memory(nir_shader *nir, const uint8_t slot[B2L_MTL_MAX_BUFFERS], uint32_t mask)
{
	unsigned changed = 0;
	nir_foreach_function_impl(impl, nir) {
		nir_builder b = nir_builder_at(nir_before_impl(impl));
		nir_foreach_block(block, impl) {
			nir_foreach_instr_safe(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				if (in->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(in->src[0]) ||
				    nir_src_as_uint(in->src[0]) >= B2L_MTL_MAX_BUFFERS) {
					continue;
				}
				const unsigned index = slot[nir_src_as_uint(in->src[0])];
				if ((mask & (1u << index)) == 0) {
					continue;
				}
				b.cursor = nir_before_instr(instr);
				nir_def *from = nir_load_ssbo(&b, in->def.num_components, in->def.bit_size, nir_imm_int(&b, (int)index),
				    in->src[1].ssa, .access = ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER,
				    .align_mul = nir_intrinsic_align_mul(in), .align_offset = nir_intrinsic_align_offset(in));
				nir_def_rewrite_uses(&in->def, from);
				nir_instr_remove(instr);
				nir->info.num_ssbos = MAX2(nir->info.num_ssbos, index + 1);
				changed++;
			}
		}
		nir_metadata_preserve(impl, nir_metadata_control_flow);
	}
	return changed;
}

/* The stage with those arrays read from memory; NULL: none, the pipeline's own does. Under dev->lock. */
static void *
wide_get(struct b2l_mtl_device *dev, struct wide_code *w, const struct stage_bindings *b, uint32_t mask, gl_shader_stage stage,
    unsigned shared_bytes, const char *name)
{
	for (uint32_t i = 0; i < w->made; i++) {
		if (w->of[i].mask == mask) {
			return w->of[i].cso;
		}
	}
	if (w->made == WIDE_KINDS) {
		return NULL;
	}
	struct blob_reader r;
	blob_reader_init(&r, w->nir, w->size);
	const uint64_t t0 = now_us();
	nir_shader *nir = nir_deserialize(NULL, dev->nir_options, &r);
	void *cso = NULL;
	if (nir != NULL && (r.overrun || constants_from_memory(nir, b->ubo_slot, mask) == 0)) {
		ralloc_free(nir);
	} else if (nir != NULL && stage == MESA_SHADER_COMPUTE) {
		struct pipe_compute_state cs;
		memset(&cs, 0, sizeof(cs));
		cs.ir_type = PIPE_SHADER_IR_NIR;
		cs.prog = nir;
		cs.static_shared_mem = shared_bytes;
		cso = dev->pipe->create_compute_state(dev->pipe, &cs);
	} else if (nir != NULL) {
		bool shared = false, hit = false;
		uint32_t ms = 0;
		cso = shader_get(dev, nir, NULL, &shared, &hit, &ms);
	}
	w->of[w->made].mask = mask;
	w->of[w->made++].cso = cso;
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 16 || cso == NULL) {
		b2l_drm_note("mtl M2: %s: constant arrays 0x%x longer than 64 KB, read from memory: %s in %u ms", name, mask,
		    cso != NULL ? "made" : "REFUSED", (unsigned)((now_us() - t0) / 1000));
	}
	return cso;
}

/* Under dev->lock. */
static void
wide_drop(struct b2l_mtl_device *dev, struct wide_code *w, gl_shader_stage stage)
{
	if (w == NULL) {
		return;
	}
	for (uint32_t i = 0; i < w->made; i++) {
		if (w->of[i].cso == NULL) {
			continue;
		}
		if (stage == MESA_SHADER_COMPUTE) {
			dev->pipe->delete_compute_state(dev->pipe, w->of[i].cso);
		} else {
			shader_put(dev, w->of[i].cso, stage, false);
		}
	}
	free(w->nir);
	free(w);
}

static void
render_pipeline_destroy(void *self)
{
	struct b2l_mtl_render_pipeline *p = self;
	struct pipe_context *pipe = p->dev->pipe;
	pthread_mutex_lock(&p->dev->lock);
	for (unsigned s = 0; s < 2; s++) {
		for (unsigned i = 0; i < B2L_MTL_MAX_SAMPLERS; i++) {
			if (p->bind[s].inline_samplers[i] != NULL) {
				pipe->delete_sampler_state(pipe, p->bind[s].inline_samplers[i]);
			}
		}
	}
	wide_drop(p->dev, p->wide[B2L_MTL_VERTEX], MESA_SHADER_VERTEX);
	wide_drop(p->dev, p->wide[B2L_MTL_FRAGMENT], MESA_SHADER_FRAGMENT);
	shader_put(p->dev, p->vs, MESA_SHADER_VERTEX, p->vs_shared);
	shader_put(p->dev, p->fs, MESA_SHADER_FRAGMENT, p->fs_shared);
	if (p->blend != NULL) {
		pipe->delete_blend_state(pipe, p->blend);
	}
	if (p->velems != NULL) {
		pipe->delete_vertex_elements_state(pipe, p->velems);
	}
	pthread_mutex_unlock(&p->dev->lock);
	obj_unref(p->vertex);
	obj_unref(p->fragment);
	free(p);
}

/* Metal's [[position]] has its origin at the top left, as the Mali's pixel
 * coordinate does, and its centre at the half pixel; Bifrost lowers
 * load_frag_coord to the integer pixel coordinate, so the half is added. */
static bool
frag_coord_center(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
	if (intr->intrinsic != nir_intrinsic_load_frag_coord) {
		return false;
	}
	b->cursor = nir_after_instr(&intr->instr);
	nir_def *wpos = nir_fadd(b, &intr->def, nir_imm_vec4(b, 0.5f, 0.5f, 0.0f, 0.0f));
	nir_def_rewrite_uses_after(&intr->def, wpos, wpos->parent_instr);
	return true;
}

/*
 * Each fragment input takes the slot of the vertex output with the same link
 * name (the frontend numbers each stage's varyings in its own order); one the
 * vertex function does not write gets a slot of its own nothing writes.
 */
static void
link_varyings(nir_shader *fs, const struct air_shader_info *vi, const struct air_shader_info *fi,
    struct b2l_mtl_pipeline_report *report)
{
	uint64_t written = 0;
	for (unsigned i = 0; i < vi->num_varyings; i++) {
		if (vi->varyings[i].slot < 64) {
			written |= BITFIELD64_BIT(vi->varyings[i].slot);
		}
	}
	uint64_t taken = written, old_bits = 0, new_bits = 0;
	unsigned spare = VARYING_SLOT_VAR31;
	nir_foreach_shader_in_variable(var, fs) {
		const struct air_varying *in = NULL;
		for (unsigned j = 0; j < fi->num_varyings; j++) {
			if ((int)fi->varyings[j].slot == var->data.location) {
				in = &fi->varyings[j];
				break;
			}
		}
		if (in == NULL) {
			continue;
		}
		int to = -1;
		for (unsigned k = 0; in->link != NULL && k < vi->num_varyings; k++) {
			if (vi->varyings[k].link != NULL && strcmp(vi->varyings[k].link, in->link) == 0) {
				to = (int)vi->varyings[k].slot;
				break;
			}
		}
		if (to < 0) {
			while (spare > VARYING_SLOT_VAR0 && (taken & BITFIELD64_BIT(spare))) {
				spare--;
			}
			to = (int)spare;
			taken |= BITFIELD64_BIT(spare);
			report->varyings_unmatched++;
			/* Round 130: which one (boot 130: the widgets' image pipeline has one, Maps' glyphs three; a
			 * vertex function leaves out what its constants make it not write, and the fragment's then
			 * reads zeros there) */
			static unsigned said;
			if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 24) {
				b2l_drm_detail("mtl M2: fragment input %s (%s, %u components) is no output of the vertex function "
				    "(%u outputs): it reads zeros", in->link != NULL ? in->link : "?", in->name != NULL ? in->name : "?",
				    in->components, vi->num_varyings);
			}
		} else {
			report->varyings_linked++;
		}
		old_bits |= BITFIELD64_BIT(var->data.location);
		new_bits |= BITFIELD64_BIT(to);
		var->data.location = to;
	}
	fs->info.inputs_read = (fs->info.inputs_read & ~old_bits) | new_bits;
}

/*
 * Round 179: a function with more than 32 values to or from the other stage has them share slots (place_varying, air_to_nir.c),
 * each stage as it found room. The places are given again here, where both are known: what the fragment function does not read has
 * none (and is not written), what it reads and the vertex function does not write is zero, and a slot has one kind of
 * interpolation, which only the fragment function says. False: there is no room even so.
 */
static bool
varyings_share(const struct air_shader_info *info)
{
	for (unsigned i = 0; i < info->num_varyings; i++) {
		if (info->varyings[i].component != 0) {
			return true;
		}
	}
	return false;
}

/* The loads and the stores of the variables in the set go: a load is zero. */
static bool
without_varying(nir_builder *b, nir_intrinsic_instr *in, void *gone)
{
	const bool store = in->intrinsic == nir_intrinsic_store_deref;
	if (!store && in->intrinsic != nir_intrinsic_load_deref && in->intrinsic != nir_intrinsic_interp_deref_at_centroid &&
	    in->intrinsic != nir_intrinsic_interp_deref_at_sample && in->intrinsic != nir_intrinsic_interp_deref_at_offset &&
	    in->intrinsic != nir_intrinsic_interp_deref_at_vertex) {
		return false;
	}
	const nir_variable *var = nir_intrinsic_get_var(in, 0);
	if (var == NULL || _mesa_set_search(gone, var) == NULL) {
		return false;
	}
	b->cursor = nir_before_instr(&in->instr);
	if (!store) {
		nir_def_rewrite_uses(&in->def, nir_imm_zero(b, in->def.num_components, in->def.bit_size));
	}
	nir_instr_remove(&in->instr);
	return true;
}

static void
drop_varyings(nir_shader *nir, nir_variable_mode mode, struct set *gone)
{
	if (gone->entries != 0) {
		nir_shader_intrinsics_pass(nir, without_varying, nir_metadata_control_flow, gone);
		nir_remove_dead_derefs(nir);
		nir_foreach_variable_with_modes_safe(var, nir, mode) {
			if (_mesa_set_search(gone, var) != NULL) {
				exec_node_remove(&var->node);
			}
		}
	}
	_mesa_set_destroy(gone, NULL);
}

struct shared_varying {
	nir_variable *var;
	const struct air_varying *is;
	bool linked;
};

static unsigned
shared_varyings(nir_shader *nir, nir_variable_mode mode, const struct air_shader_info *info, struct shared_varying out[4 * AIR_VARYING_SLOTS])
{
	unsigned n = 0;
	nir_foreach_variable_with_modes(var, nir, mode) {
		for (unsigned i = 0; i < info->num_varyings && n < 4 * AIR_VARYING_SLOTS; i++) {
			const struct air_varying *v = &info->varyings[i];
			if ((int)v->slot == var->data.location && v->component == var->data.location_frac) {
				out[n++] = (struct shared_varying){ .var = var, .is = v };
				break;
			}
		}
	}
	return n;
}

static bool
share_varyings(nir_shader *vs, nir_shader *fs, const struct air_shader_info *vi, const struct air_shader_info *fi,
    struct b2l_mtl_pipeline_report *report)
{
	struct shared_varying out[4 * AIR_VARYING_SLOTS], in[4 * AIR_VARYING_SLOTS];
	const unsigned outs = shared_varyings(vs, nir_var_shader_out, vi, out), ins = shared_varyings(fs, nir_var_shader_in, fi, in);
	struct set *unread = _mesa_pointer_set_create(NULL), *unwritten = _mesa_pointer_set_create(NULL);
	struct air_varying_room room;
	bool fits = true;
	memset(&room, 0, sizeof(room));
	for (unsigned i = 0; i < outs; i++) {
		struct shared_varying *r = NULL;
		for (unsigned k = 0; k < ins && r == NULL; k++) {
			if (!in[k].linked && in[k].is->link != NULL && out[i].is->link != NULL && strcmp(in[k].is->link, out[i].is->link) == 0) {
				r = &in[k];
			}
		}
		if (r == NULL) {
			_mesa_set_add(unread, out[i].var);
			continue;
		}
		const unsigned kind = (r->var->data.interpolation & 7u) << 3 | r->var->data.centroid << 2 | r->var->data.sample << 1 |
		    !glsl_type_is_float_16_32(r->var->type);
		const int place = air_varying_place(&room, 1 + kind, MAX2(out[i].is->components, r->is->components));
		if (place < 0) {
			fits = false;
			break;
		}
		r->linked = true;
		r->var->data.location = out[i].var->data.location = (int)VARYING_SLOT_VAR0 + place / 4;
		r->var->data.location_frac = out[i].var->data.location_frac = (unsigned)place % 4;
		report->varyings_linked++;
	}
	for (unsigned k = 0; k < ins; k++) {
		if (!in[k].linked) {
			_mesa_set_add(unwritten, in[k].var);
			report->varyings_unmatched++;
		}
	}
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24) {
		unsigned slots = 0;
		while (slots < AIR_VARYING_SLOTS && room.used[slots] != 0) {
			slots++;
		}
		b2l_drm_detail("mtl M2: %u outputs and %u inputs share %u slots: %u linked, %u not read, %u not written (zeros)%s", outs, ins,
		    slots, report->varyings_linked, unread->entries, unwritten->entries, fits ? "" : "; THERE IS NO ROOM");
	}
	drop_varyings(vs, nir_var_shader_out, unread);
	drop_varyings(fs, nir_var_shader_in, unwritten);
	return fits;
}

/*
 * Round 132: the same rule where a function writes a texture. Panfrost's
 * image store takes its value from 32-bit registers too
 * (bi_emit_image_store: the type "does not work for 16-bit stores", another
 * assert a release build does not have), and AIR's write of a half or of a
 * short came through 16-bit: a kernel writing halves (Core Image's, a video
 * scaler's) would have written what the varyings drew (widen_varyings). The
 * value is widened by its own kind and the store typed 32-bit.
 */
static bool
widen_image_store(nir_builder *b, nir_intrinsic_instr *in, void *count)
{
	if (in->intrinsic != nir_intrinsic_image_store || in->src[3].ssa->bit_size >= 32) {
		return false;
	}
	const nir_alu_type base = nir_alu_type_get_base_type(nir_intrinsic_src_type(in));
	nir_def *value = in->src[3].ssa;
	b->cursor = nir_before_instr(&in->instr);
	nir_src_rewrite(&in->src[3], base == nir_type_float ? nir_f2f32(b, value) :
	    base == nir_type_int ? nir_i2i32(b, value) : nir_u2u32(b, value));
	nir_intrinsic_set_src_type(in,
	    (nir_alu_type)((base == nir_type_float || base == nir_type_int ? base : nir_type_uint) | 32));
	++*(unsigned *)count;
	return true;
}

/*
 * Round 177: a texture or a sampler chosen while the shader runs (air_choice.c). Mali looks one up for all the threads that go
 * together, by the number the first of them has; where they may have chosen different ones each number gets its own turn. A number
 * that is the same for all (out of a constant buffer) stays one lookup. Round 179: and an image, or a level of one
 * (air_level_units). Panfrost has turns of its own for those (bi_lower_divergent_indirects), but asks for them with a comparison of
 * one bit when such are already lowered, and the compiler knows none: the process fell (CoreRE's generateLatLongMap).
 */
static void
chosen_textures(nir_shader *nir)
{
	const nir_lower_non_uniform_access_options turns = {
		.types = nir_lower_non_uniform_texture_access | nir_lower_non_uniform_image_access,
	};
	if (!nir_has_non_uniform_access(nir, turns.types)) {
		return;
	}
	nir_opt_non_uniform_access(nir);
	const bool any = nir_lower_non_uniform_access(nir, &turns);
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24) {
		b2l_drm_detail("mtl M2: a %s function chooses its texture or image while it runs: %s",
		    nir->info.stage == MESA_SHADER_COMPUTE ? "compute" : nir->info.stage == MESA_SHADER_FRAGMENT ? "fragment" :
		    "vertex", any ? "each number in a turn of its own" : "the same one for all");
	}
}

/* What a Gallium frontend gives the driver: system values lowered, the
 * fragment position at the half pixel, driver locations. */
/*
 * Round 177: a colour of two or three half-precision numbers, made four. Panfrost fills up a shorter one with constants, and the
 * step that joins them knows no 16-bit constant beside a half register (bi_src_color_vec4, bi_make_vec16_to): the compiler stopped
 * at an instruction that does not exist and took the process with it (VFX's particle_*_deferred, with a half2 for the motion). The
 * numbers nothing writes are 0, 0, 1, as there; the blending masks them.
 */
static bool
whole_half_color(nir_builder *b, nir_intrinsic_instr *in, UNUSED void *data)
{
	if (in->intrinsic != nir_intrinsic_store_deref) {
		return false;
	}
	nir_variable *var = nir_intrinsic_get_var(in, 0);
	const unsigned n = in->num_components;
	if (var == NULL || var->data.mode != nir_var_shader_out || in->src[1].ssa->bit_size != 16 || n == 4 || n == 1 ||
	    var->data.location < FRAG_RESULT_DATA0 || nir_src_as_deref(in->src[0])->type != glsl_f16vec_type(n) ||
	    nir_intrinsic_write_mask(in) != BITFIELD_MASK(n)) {
		return false;
	}
	b->cursor = nir_before_instr(&in->instr);
	nir_def *color[4];
	for (unsigned i = 0; i < 4; i++) {
		color[i] = i < n ? nir_channel(b, in->src[1].ssa, i) : nir_imm_float16(b, i == 3 ? 1.0f : 0.0f);
	}
	nir_deref_instr *deref = nir_src_as_deref(in->src[0]);
	var->type = deref->type = glsl_f16vec_type(4);
	nir_store_deref(b, deref, nir_vec(b, color, 4), 0xf);
	nir_instr_remove(&in->instr);
	return true;
}

/*
 * Round 177: how many SIMD groups there are in a threadgroup whose size only the dispatch says. Panfrost works it out from the size
 * the shader declares, which is none here (QuartzCore's compute_apl_fast): of eight threads each, all but the last.
 */
static bool
simd_groups(nir_builder *b, nir_intrinsic_instr *in, UNUSED void *data)
{
	if (in->intrinsic != nir_intrinsic_load_num_subgroups) {
		return false;
	}
	b->cursor = nir_before_instr(&in->instr);
	nir_def *size = nir_load_workgroup_size(b);
	nir_def *threads = nir_imul(b, nir_imul(b, nir_channel(b, size, 0), nir_channel(b, size, 1)), nir_channel(b, size, 2));
	nir_def_replace(&in->def, nir_ushr_imm(b, nir_iadd_imm(b, threads, 7), 3));
	return true;
}

/* Round 177: the layer or the viewport a vertex function chooses. A pass has one of each here; where the GPU would write the place
 * alone (IDVS) this number went over it. */
static bool
no_layer(UNUSED nir_builder *b, nir_intrinsic_instr *in, UNUSED void *data)
{
	const nir_variable *var = in->intrinsic == nir_intrinsic_store_deref ? nir_intrinsic_get_var(in, 0) : NULL;
	if (var == NULL || var->data.mode != nir_var_shader_out ||
	    (var->data.location != VARYING_SLOT_LAYER && var->data.location != VARYING_SLOT_VIEWPORT)) {
		return false;
	}
	nir_instr_remove(&in->instr);
	return true;
}

static void
prepare_for_gallium(nir_shader *nir)
{
	if (nir->info.stage == MESA_SHADER_VERTEX && nir_shader_intrinsics_pass(nir, no_layer, nir_metadata_control_flow, NULL)) {
		nir_remove_dead_derefs(nir);
		nir_remove_dead_variables(nir, nir_var_shader_out, NULL);
	}
	chosen_textures(nir);
	if (nir->info.stage == MESA_SHADER_COMPUTE && nir->info.workgroup_size_variable) {
		nir_shader_intrinsics_pass(nir, simd_groups, nir_metadata_control_flow, NULL);
	}
	if (nir->info.stage == MESA_SHADER_FRAGMENT) {
		nir_shader_intrinsics_pass(nir, whole_half_color, nir_metadata_control_flow, NULL);
	}
	/* round 132: a texture is written from 32-bit registers (widen_image_store) */
	unsigned stores = 0;
	nir_shader_intrinsics_pass(nir, widen_image_store, nir_metadata_control_flow, &stores);
	static unsigned noted;
	if (stores != 0 && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24) {
		b2l_drm_detail("mtl M2: %u writes of a texture narrower than 32 bits made 32-bit (a %s function)", stores,
		    nir->info.stage == MESA_SHADER_COMPUTE ? "compute" : nir->info.stage == MESA_SHADER_FRAGMENT ? "fragment" :
		    "vertex");
	}
	nir_lower_system_values(nir);
	if (nir->info.stage == MESA_SHADER_COMPUTE) {
		nir_lower_compute_system_values(nir, NULL);
	}
	if (nir->info.stage == MESA_SHADER_FRAGMENT) {
		nir_shader_intrinsics_pass(nir, frag_coord_center, nir_metadata_control_flow, NULL);
	}
	/* The frontend sets the framebuffer-fetch facts itself (no gather runs on
	 * HakiOS's path); kept across the gather Panfrost's CSOs rely on. */
	bool fs = nir->info.stage == MESA_SHADER_FRAGMENT;
	bool fbfetch = fs && nir->info.fs.uses_fbfetch_output, coherent = fs && nir->info.fs.fbfetch_coherent;
	uint64_t outputs_read = nir->info.outputs_read;
	nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
	nir->info.outputs_read |= outputs_read;
	if (fbfetch) {
		nir->info.fs.uses_fbfetch_output = true;
	}
	if (coherent) {
		nir->info.fs.fbfetch_coherent = true;
	}
	nir_assign_io_var_locations(nir, nir_var_shader_in, &nir->num_inputs, nir->info.stage);
	nir_assign_io_var_locations(nir, nir_var_shader_out, &nir->num_outputs, nir->info.stage);
	/* Round 127: Metal's [[buffer(0)]] is UBO 0 and may be any buffer, not
	 * OpenGL's uniforms, which Panfrost copies on the CPU: a real buffer there
	 * left the draw without its table of buffers (boot 127: the widgets and
	 * Maps black). See scripts/mesa/b2l-drm/patch_pan_push_ubo.py. */
	nir->info.first_ubo_is_default_ubo = false;
}

static unsigned
blend_factor(uint32_t f)
{
	switch (f) {
	case 0: return PIPE_BLENDFACTOR_ZERO;
	case 1: return PIPE_BLENDFACTOR_ONE;
	case 2: return PIPE_BLENDFACTOR_SRC_COLOR;
	case 3: return PIPE_BLENDFACTOR_INV_SRC_COLOR;
	case 4: return PIPE_BLENDFACTOR_SRC_ALPHA;
	case 5: return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
	case 6: return PIPE_BLENDFACTOR_DST_COLOR;
	case 7: return PIPE_BLENDFACTOR_INV_DST_COLOR;
	case 8: return PIPE_BLENDFACTOR_DST_ALPHA;
	case 9: return PIPE_BLENDFACTOR_INV_DST_ALPHA;
	case 10: return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
	case 11: return PIPE_BLENDFACTOR_CONST_COLOR;
	case 12: return PIPE_BLENDFACTOR_INV_CONST_COLOR;
	case 13: return PIPE_BLENDFACTOR_CONST_ALPHA;
	case 14: return PIPE_BLENDFACTOR_INV_CONST_ALPHA;
	case 15: return PIPE_BLENDFACTOR_SRC1_COLOR;
	case 16: return PIPE_BLENDFACTOR_INV_SRC1_COLOR;
	case 17: return PIPE_BLENDFACTOR_SRC1_ALPHA;
	case 18: return PIPE_BLENDFACTOR_INV_SRC1_ALPHA;
	default: return PIPE_BLENDFACTOR_ONE;
	}
}

static unsigned
blend_op(uint32_t op)
{
	switch (op) {
	case 1: return PIPE_BLEND_SUBTRACT;
	case 2: return PIPE_BLEND_REVERSE_SUBTRACT;
	case 3: return PIPE_BLEND_MIN;
	case 4: return PIPE_BLEND_MAX;
	default: return PIPE_BLEND_ADD;
	}
}

/*
 * Round 128 (boot 128: Maps drew part of the map and left the rest as it was;
 * 195 fragment jobs stopped reading address 0, each one a frame cut short).
 *
 * A Metal buffer index is the UBO's number, so a function that names
 * [[buffer(26)]] had 27 UBOs, whichever of them it reads. In the whole system
 * only three pipelines had more than 16, VectorKit's DaVinci ground, fill and
 * stroke, and the jobs that stopped were the passes that draw with them.
 * Panfrost itself offers 16 constant buffers a stage and nobody has run this
 * GPU with more; an entry of the table the shader does not read is left zero.
 *
 * A shader with 16 UBOs or more gets them numbered again from 0, the ones it
 * reads and no others (after the function constants are folded in,
 * ground_fragment reads 3 to 6 of its 22). slot[n] is the Metal index of UBO
 * n. Shaders with fewer are left as they are: they work.
 * Returns -1 when the shader is left as it was (fewer than 16, or an index
 * that is computed), else how many it reads.
 */
#define COMPACT_UBOS_FROM 16
static int
compact_ubos(nir_shader *nir, uint8_t slot[B2L_MTL_MAX_BUFFERS], uint32_t *read)
{
	*read = 0;
	if (nir->info.num_ubos < COMPACT_UBOS_FROM) {
		return -1;
	}
	uint32_t seen = 0;
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				const nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				if (in->intrinsic != nir_intrinsic_load_ubo) {
					continue;
				}
				if (!nir_src_is_const(in->src[0]) || nir_src_as_uint(in->src[0]) >= B2L_MTL_MAX_BUFFERS) {
					return -1;
				}
				seen |= 1u << nir_src_as_uint(in->src[0]);
			}
		}
	}
	unsigned dense[B2L_MTL_MAX_BUFFERS] = { 0 }, n = 0;
	for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
		if (seen & (1u << i)) {
			dense[i] = n;
			slot[n++] = (uint8_t)i;
		}
	}
	nir_foreach_function_impl(impl, nir) {
		nir_builder b = nir_builder_at(nir_before_impl(impl));
		nir_foreach_block(block, impl) {
			nir_foreach_instr_safe(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				if (in->intrinsic != nir_intrinsic_load_ubo) {
					continue;
				}
				b.cursor = nir_before_instr(instr);
				nir_src_rewrite(&in->src[0], nir_imm_int(&b, (int)dense[nir_src_as_uint(in->src[0])]));
			}
		}
		nir_metadata_preserve(impl, nir_metadata_control_flow);
	}
	nir_opt_dce(nir);               /* the old indexes */
	nir->info.num_ubos = n;
	*read = seen;
	return (int)n;
}

static void collect_bindings(const struct air_shader_info *info, const nir_shader *nir, struct stage_bindings *b);

/* Round 172: of the UBOs the shader computes where to read in (their numbers in b->wide_able), the arrays the function does not
 * say the end of, or that are longer than a UBO; now by their Metal index. */
static void
wide_arrays(const struct air_shader_info *info, struct stage_bindings *b)
{
	const uint32_t computed = b->wide_able;
	uint32_t arrays = 0;
	for (unsigned i = 0; i < info->num_resources; i++) {
		const struct air_resource *r = &info->resources[i];
		if (r->kind == AIR_RESOURCE_CONSTANT_BUFFER && r->index < B2L_MTL_MAX_BUFFERS && (r->size == 0 || r->size > UBO_MOST)) {
			arrays |= 1u << r->index;
		}
	}
	b->wide_able = 0;
	for (unsigned i = 0; i < b->ubos; i++) {
		if (computed & (1u << i)) {
			b->wide_able |= arrays & (1u << b->ubo_slot[i]);
		}
	}
}

/* compact_ubos, then what the stage reads; one line for a shader that was renumbered (the first 24). */
static void
stage_bindings_of(const struct air_shader_info *info, nir_shader *nir, const char *name, struct stage_bindings *b)
{
	uint8_t slot[B2L_MTL_MAX_BUFFERS] = { 0 };
	uint32_t read = 0;
	const unsigned before = nir->info.num_ubos;
	const int n = compact_ubos(nir, slot, &read);
	collect_bindings(info, nir, b);
	if (n >= 0) {
		memcpy(b->ubo_slot, slot, sizeof(b->ubo_slot));
	}
	wide_arrays(info, b);
	if (n < 0) {
		return;
	}
	b->ubos_read = read;
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24) {
		b2l_drm_detail("mtl M2: %s: %u constant buffers by number, %d read (0x%x): numbered again from 0%s", name, before, n,
		    read, n >= COMPACT_UBOS_FROM ? "; STILL 16 or more" : "");
	}
}

/* What one stage reads (struct stage_bindings), from its interface. */
static void
collect_bindings(const struct air_shader_info *info, const nir_shader *nir, struct stage_bindings *b)
{
	memset(b, 0, sizeof(*b));
	for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
		b->ubo_slot[i] = (uint8_t)i;
	}
	b->ubos = MIN2(nir->info.num_ubos, B2L_MTL_MAX_BUFFERS);
	bool computed[B2L_MTL_MAX_BUFFERS] = { false };
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				const nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				if (in->intrinsic != nir_intrinsic_load_ubo) {
					continue;
				}
				if (!nir_src_is_const(in->src[0])) {
					memset(computed, true, sizeof(computed));
					continue;
				}
				const uint64_t ubo = nir_src_as_uint(in->src[0]);
				if (ubo >= B2L_MTL_MAX_BUFFERS) {
					continue;
				}
				if (!nir_src_is_const(in->src[1])) {
					computed[ubo] = true;
					continue;
				}
				const uint64_t end = nir_src_as_uint(in->src[1]) + in->def.num_components * (in->def.bit_size / 8u);
				if (end > 65536) {
					computed[ubo] = true;
				}
				b->ubo_bytes[ubo] = (uint32_t)MAX2(b->ubo_bytes[ubo], MIN2(end, 65536));
			}
		}
	}
	for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
		if (computed[i]) {
			b->ubo_bytes[i] = 0;
			b->wide_able |= 1u << i;        /* UBO numbers still: wide_arrays() */
		}
	}
	for (unsigned i = 0; i < info->num_resources; i++) {
		const struct air_resource *r = &info->resources[i];
		if (r->argbuf_set != ~0u) {
			_Static_assert(AIR_ARGBUF_STEPS == B2L_ARG_STEPS, "the translator's paths");
			const bool fits = r->index < (r->kind == AIR_RESOURCE_SAMPLER ? B2L_MTL_MAX_SAMPLERS :
			    r->kind == AIR_RESOURCE_TEXTURE || r->kind == AIR_RESOURCE_IMAGE ? B2L_MTL_MAX_TEXTURES :
			    B2L_MTL_MAX_BUFFERS);
			if (!fits || r->argbuf_set >= B2L_MTL_MAX_BUFFERS || b->nargs == ARRAY_SIZE(b->args) ||
			    (r->pick.by != AIR_PICK_NONE && (r->pick.set >= B2L_MTL_MAX_BUFFERS || b->npicks == ARRAY_SIZE(b->picks)))) {
				b->args_left_out++;
				continue;
			}
			struct b2l_arg *a = &b->args[b->nargs++];
			a->kind = r->kind == AIR_RESOURCE_SAMPLER ? B2L_HANDLE_SAMPLER :
			    r->kind == AIR_RESOURCE_TEXTURE || r->kind == AIR_RESOURCE_IMAGE ? B2L_HANDLE_TEXTURE :
			    B2L_HANDLE_BUFFER;
			a->index = (uint8_t)r->index;
			a->root = (uint8_t)r->argbuf_set;
			a->steps = (uint8_t)r->argbuf_steps;
			memcpy(a->path, r->argbuf_path, sizeof(a->path));
			if (r->pick.by != AIR_PICK_NONE) {
				struct b2l_pick *p = &b->picks[b->npicks++];
				b->pick_of[a - b->args] = b->npicks;
				p->root = (uint8_t)r->pick.set;
				p->steps = (uint8_t)r->pick.steps;
				memcpy(p->path, r->pick.path, sizeof(p->path));
				p->offset = r->pick.offset;
				p->stride = r->pick.stride;
				p->scale = r->pick.scale;
				p->first = r->pick.first;
				p->end = r->pick.end;
			}
		}
		switch (r->kind) {
		case AIR_RESOURCE_DEVICE_BUFFER:
			if (r->index < B2L_MTL_MAX_BUFFERS) {
				b->ssbo_mask |= 1u << r->index;
				if (r->ir_write) {
					b->ssbo_written |= 1u << r->index;
				}
			}
			break;
		case AIR_RESOURCE_TEXTURE:
			if (r->index < B2L_MTL_MAX_TEXTURES) {
				b->texture_mask |= 1u << r->index;
				if (r->null_texture) {
					b->null_texture_mask |= 1u << r->index;
				}
			}
			break;
		case AIR_RESOURCE_SAMPLER:
			if (r->index < B2L_MTL_MAX_SAMPLERS && !r->inline_sampler) {
				b->sampler_mask |= 1u << r->index;
			}
			break;
		case AIR_RESOURCE_IMAGE:
			if (r->index < B2L_MTL_MAX_TEXTURES) {
				b->image_mask |= 1u << r->index;
				if (r->write || r->ir_write) {
					b->image_written |= 1u << r->index;
				}
				b->level_of[r->index] = r->level_of <= B2L_MTL_MAX_TEXTURES ? (uint8_t)r->level_of : 0;
				b->level[r->index] = (uint8_t)r->level;
			}
			break;
		default:
			break;
		}
	}
}

/* For a pipeline's line in the log: how much of it comes through argument buffers. */
static const char *
arguments_text(const struct stage_bindings *a, const struct stage_bindings *b, char *text, size_t size)
{
	const unsigned n = a->nargs + (b != NULL ? b->nargs : 0), out = a->args_left_out + (b != NULL ? b->args_left_out : 0);
	const unsigned picks = a->npicks + (b != NULL ? b->npicks : 0);
	text[0] = 0;
	if (n + out != 0) {
		snprintf(text, size, "; %u through argument buffers", n);
	}
	if (picks != 0) {
		snprintf(text + strlen(text), size - strlen(text), " (%u by the instance)", picks);
	}
	if (out != 0) {
		snprintf(text + strlen(text), size - strlen(text), ", %u NOT bound", out);
	}
	return text;
}

static unsigned
inline_wrap(enum air_sampler_address a)
{
	switch (a) {
	case AIR_SAMPLER_CLAMP_TO_EDGE: return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
	case AIR_SAMPLER_REPEAT: return PIPE_TEX_WRAP_REPEAT;
	case AIR_SAMPLER_MIRRORED_REPEAT: return PIPE_TEX_WRAP_MIRROR_REPEAT;
	default: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;      /* clamp to zero, clamp to border */
	}
}

/* A constexpr sampler of the shader's own as a CSO (the device lock held).
 * The compare function is left off: AIR numbers it as metal_stdlib does,
 * not as the API does, and none of QuartzCore's three samplers sets it. */
static void *
inline_sampler(struct b2l_mtl_device *dev, const struct air_sampler_state *a)
{
	struct pipe_sampler_state s;
	memset(&s, 0, sizeof(s));
	s.wrap_s = inline_wrap(a->address[0]);
	s.wrap_t = inline_wrap(a->address[1]);
	s.wrap_r = inline_wrap(a->address[2]);
	s.min_img_filter = a->min_filter == AIR_SAMPLER_NEAREST ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
	s.mag_img_filter = a->mag_filter == AIR_SAMPLER_NEAREST ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
	s.min_mip_filter = a->mip_filter == AIR_SAMPLER_MIP_LINEAR ? PIPE_TEX_MIPFILTER_LINEAR :
	    a->mip_filter == AIR_SAMPLER_MIP_NEAREST ? PIPE_TEX_MIPFILTER_NEAREST : PIPE_TEX_MIPFILTER_NONE;
	s.unnormalized_coords = a->pixel_coord;
	s.max_anisotropy = a->max_anisotropy > 1 ? MIN2(a->max_anisotropy, 16) : 0;
	s.seamless_cube_map = 1;
	s.min_lod = _mesa_half_to_float(a->lod_min);
	s.max_lod = _mesa_half_to_float(a->lod_max);
	/* clamp to zero: transparent black; clamp to border: metal_stdlib's
	 * border_color (transparent black, opaque black, opaque white) */
	bool to_border = false;
	for (unsigned i = 0; i < 3; i++) {
		to_border |= a->address[i] == AIR_SAMPLER_CLAMP_TO_BORDER;
	}
	if (to_border) {
		float colour = a->border_color == 2 ? 1.0f : 0.0f;
		s.border_color.f[0] = s.border_color.f[1] = s.border_color.f[2] = colour;
		s.border_color.f[3] = a->border_color != 0 ? 1.0f : 0.0f;
	}
	return dev->pipe->create_sampler_state(dev->pipe, &s);
}

/* MTLColorWriteMask: red 8, green 4, blue 2, alpha 1. */
static unsigned
write_mask(uint32_t m)
{
	return ((m & 8) ? PIPE_MASK_R : 0) | ((m & 4) ? PIPE_MASK_G : 0) | ((m & 2) ? PIPE_MASK_B : 0) |
	    ((m & 1) ? PIPE_MASK_A : 0);
}

/*
 * S10 port, M2c (boot 74): what a fragment shader made of its constants.
 * Core Animation's 60 (fc_framebuffer_fetch 1, fc_attachment_count 1,
 * fc_blend_function 0x3e: blending in the shader, from dest_0) gave the same
 * 278 NIR instructions as the test's single one, and its frame stayed zero.
 * One line per fragment shader (the first 40 of a process): the constants it
 * was translated with (count, nonzero, a digest), what it writes, how many
 * output stores, framebuffer fetches, UBO loads and discards it has.
 */
static unsigned
note_fragment(struct b2l_mtl_function *f, nir_shader *fs)
{
	static unsigned noted;
	unsigned fetches = 0, stores = 0, discards = 0, ubo_loads = 0, scratch_loads = 0, scratch_stores = 0;
	nir_foreach_function_impl(impl, fs) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				switch (in->intrinsic) {
				case nir_intrinsic_load_output:
					fetches++;
					break;
				case nir_intrinsic_store_output:
					stores++;
					break;
				case nir_intrinsic_store_deref:
					stores += nir_deref_mode_is(nir_src_as_deref(in->src[0]), nir_var_shader_out);
					break;
				case nir_intrinsic_terminate:
				case nir_intrinsic_terminate_if:
				case nir_intrinsic_demote:
				case nir_intrinsic_demote_if:
					discards++;
					break;
				case nir_intrinsic_load_ubo:
					ubo_loads++;
					break;
				case nir_intrinsic_load_scratch:
					scratch_loads++;
					break;
				case nir_intrinsic_store_scratch:
					scratch_stores++;
					break;
				default:
					break;
				}
			}
		}
	}
	uint32_t digest = 2166136261u;
	unsigned supplied = 0, nonzero = 0;
	for (unsigned k = 0; k < f->num_constants; k++) {
		if (!f->constants[k].supplied) {
			continue;
		}
		supplied++;
		nonzero += f->constants[k].bits != 0;
		uint64_t v = (uint64_t)f->constants[k].index << 32 ^ f->constants[k].bits;
		for (unsigned b = 0; b < 8; b++) {
			digest = (digest ^ (uint8_t)(v >> (8 * b))) * 16777619u;
		}
	}
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 40) {
		b2l_drm_detail("mtl M2: fragment %s: %u of %u constants supplied (%u nonzero, digest %08x); writes 0x%llx, "
		    "%u output stores, %u framebuffer fetches%s, %u UBO loads, %u discards, scratch %u loads %u stores",
		    function_name(f), supplied, f->num_constants, nonzero, digest,
		    (unsigned long long)fs->info.outputs_written, stores, fetches,
		    fs->info.fs.uses_fbfetch_output ? " (fbfetch on)" : "", ubo_loads, discards, scratch_loads,
		    scratch_stores);
	}
	return nonzero;
}

/*
 * S10 port, M2c (boot 75): every function constant set gave the same fragment
 * shader (writes 0x70, 3 stores, 2 fetches, fbfetch on even with
 * fc_framebuffer_fetch 0), and Core Animation's draw by hand left its target
 * untouched either way. The whole NIR of the first fragment shader with a
 * nonzero constant and of its vertex shader, as the driver gets them: one
 * log line per NIR line, cut at 220 bytes ('+' when cut), once a process.
 */
static void
dump_nir(const char *what, nir_shader *nir)
{
	char *text = nir_shader_as_str(nir, NULL);
	if (text == NULL) {
		return;
	}
	unsigned line = 0;
	for (const char *p = text; *p != 0 && line < 1500; line++) {
		const char *end = strchr(p, '\n');
		size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
		b2l_drm_note("mtl M2: nir %s %u: %.*s%s", what, line, (int)(n > 220 ? 220 : n), p, n > 220 ? "+" : "");
		p += n + (end != NULL);
	}
	ralloc_free(text);
}

/*
 * S10 port, M2c (boot 77): fixed_vert_lph_spc drew nothing with any data
 * (NDC, buffer 0, no indices, no constants), while std_vert0 drew Core
 * Animation's own data right. Its two [[point_size]] outputs, point_size_per
 * and point_size_lin (chosen by function constants that are not folded), both
 * take VARYING_SLOT_PSIZ, and in boot 76's dump one of them is stored to
 * without being declared. Before the driver sees a shader: stores to output
 * variables it does not declare are dropped, and of several declared
 * [[point_size]] outputs only the first is kept (only one exists for any set
 * of constants, and Panfrost reads it only for points); `no_psiz` removes them
 * all. The tests' pipeline label "b2l:keep" skips this (their control), and
 * "b2l:no-psiz" asks for the second.
 */
static void
fix_outputs(nir_shader *nir, bool no_psiz, const char *name)
{
	struct set *declared = _mesa_pointer_set_create(NULL), *removed = _mesa_pointer_set_create(NULL);
	bool have_psiz = false;
	nir_foreach_shader_out_variable_safe(var, nir) {
		if (var->data.location == VARYING_SLOT_PSIZ && (no_psiz || have_psiz)) {
			exec_node_remove(&var->node);
			_mesa_set_add(removed, var);
			continue;
		}
		have_psiz |= var->data.location == VARYING_SLOT_PSIZ;
		_mesa_set_add(declared, var);
	}
	unsigned dangling = 0, psiz_stores = 0;
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr_safe(instr, block) {
				if (instr->type != nir_instr_type_intrinsic) {
					continue;
				}
				nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				if (in->intrinsic != nir_intrinsic_store_deref) {
					continue;
				}
				nir_deref_instr *d = nir_src_as_deref(in->src[0]);
				if (d == NULL || !nir_deref_mode_is(d, nir_var_shader_out)) {
					continue;
				}
				nir_variable *var = nir_deref_instr_get_variable(d);
				if (var != NULL && _mesa_set_search(removed, var) != NULL) {
					psiz_stores++;
				} else if (var == NULL || _mesa_set_search(declared, var) == NULL) {
					dangling++;
				} else {
					continue;
				}
				nir_instr_remove(instr);
			}
		}
		nir_metadata_preserve(impl, nir_metadata_control_flow);
	}
	unsigned extra = removed->entries;
	_mesa_set_destroy(declared, NULL);
	_mesa_set_destroy(removed, NULL);
	if (dangling != 0 || extra != 0) {
		nir_opt_dce(nir);
		b2l_drm_detail("mtl M2: %s: %u stores to undeclared outputs dropped, %u point-size outputs removed "
		    "(%u stores)%s", name, dangling, extra, psiz_stores, no_psiz ? ", no-psiz" : "");
	}
}

/*
 * S10 port, M2c (boot 79): with the scratch forwarded, Core Animation's
 * fragment shader is three stores: color0 = color_lin, and NaN to color1 and
 * color2 -- and the red layer still came out 00000000, NaN as unorm8. The
 * pipeline has one colour attachment. Bifrost writes each colour output with
 * a BLEND instruction that reads the blend descriptor of its render target
 * (FAU BLEND_0 + rt), and Panfrost lays out descriptors for the bound
 * targets only, so a store to colour 1 or 2 does not land nowhere. In Metal
 * a colour output with no attachment is simply not written: here such
 * outputs and their stores go before Panfrost sees the shader. The tests'
 * label "b2l:all-targets" skips this (their control). Returns the mask of
 * the colour outputs removed.
 */
static uint32_t
drop_missing_targets(nir_shader *fs, const struct b2l_mtl_render_pipeline_desc *desc)
{
	struct set *gone = _mesa_pointer_set_create(NULL);
	uint32_t mask = 0;
	nir_foreach_shader_out_variable_safe(var, fs) {
		const int rt = var->data.location - FRAG_RESULT_DATA0;
		if (rt < 0 || rt >= B2L_MTL_MAX_COLORS || desc->color[rt].pixel_format != 0) {
			continue;
		}
		exec_node_remove(&var->node);
		_mesa_set_add(gone, var);
		mask |= 1u << rt;
	}
	if (mask != 0) {
		nir_foreach_function_impl(impl, fs) {
			nir_foreach_block(block, impl) {
				nir_foreach_instr_safe(instr, block) {
					if (instr->type != nir_instr_type_intrinsic ||
					    nir_instr_as_intrinsic(instr)->intrinsic != nir_intrinsic_store_deref) {
						continue;
					}
					nir_deref_instr *d = nir_src_as_deref(nir_instr_as_intrinsic(instr)->src[0]);
					nir_variable *var = d != NULL ? nir_deref_instr_get_variable(d) : NULL;
					if (var != NULL && _mesa_set_search(gone, var) != NULL) {
						nir_instr_remove(instr);
					}
				}
			}
			nir_metadata_preserve(impl, nir_metadata_control_flow);
		}
		nir_opt_dce(fs);
	}
	_mesa_set_destroy(gone, NULL);
	return mask;
}

/*
 * S10 port, M2c (boot 78): with its output fixes Core Animation's vertex
 * shader draws, and its fragment shader writes zero. In NIR that shader is a
 * single block: air.static_init stores the function constants, as constants,
 * into a struct in scratch, and four byte loads of that struct choose the
 * colour (color_lin when byte 0x48 is 1, which the stores before it set) --
 * and the frame is what the choice gives when those loads read 0. No pass
 * forwards a scratch store to a later load (the frontend's field folding only
 * sees values that are already constant while it translates). Here: in the
 * entry block, in order, a load_scratch whose bytes the stores before it set
 * to constants becomes those constants; in a later block, the same for bytes
 * no store outside the entry block touches (the entry block runs once, before
 * every other). Then the usual folding; with no scratch load left, or none
 * from the start, the stores go and the shader needs no scratch; a fragment
 * shader with no framebuffer fetch left no longer asks for one
 * (drop_unused_fetch). The tests' pipeline label
 * "b2l:raw-scratch" skips this (their control).
 */
struct scratch_fold {
	unsigned loads, forwarded, stores_dropped, bytes_before, bytes_after;
	unsigned in_registers;          /* round 137: the loads left whose memory became values */
	bool fbfetch_before, fbfetch_after;
};

static bool
scratch_offset(nir_src src, unsigned size, unsigned bytes, unsigned *off)
{
	if (!nir_src_is_const(src) || src.ssa->num_components != 1) {
		return false;
	}
	uint64_t o = nir_src_as_uint(src);
	if (o > size || bytes > size - o) {
		return false;
	}
	*off = (unsigned)o;
	return true;
}

static unsigned
count_intrinsics(nir_shader *nir, nir_intrinsic_op op)
{
	unsigned n = 0;
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				n += instr->type == nir_instr_type_intrinsic && nir_instr_as_intrinsic(instr)->intrinsic == op;
			}
		}
	}
	return n;
}

/*
 * Round 136 (boot 139): where a scratch load is left after the forwarding,
 * every store stayed. Core Animation's variants that blend in the shader keep
 * one load of two and with it all 124 stores of constants ("1 of 2 loads
 * forwarded, 0 stores dropped, 152 -> 152 bytes"): 124 writes to memory for
 * each pixel of a layer. Scratch is a shader's own memory and only its loads
 * read it, so a store none of whose bytes any load reads does nothing: with
 * every load left at a constant offset, those stores go. A load at an offset
 * that is not a constant could read anything, and then all stay. Returns how
 * many were dropped.
 */
static unsigned
drop_unread_scratch_stores(nir_shader *nir, unsigned size)
{
	uint8_t *read = calloc(size, 1);
	if (read == NULL) {
		return 0;
	}
	bool wild = false;
	nir_foreach_function_impl(impl, nir) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				if (instr->type != nir_instr_type_intrinsic ||
				    nir_instr_as_intrinsic(instr)->intrinsic != nir_intrinsic_load_scratch) {
					continue;
				}
				nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
				const unsigned bytes = in->def.bit_size / 8 * in->def.num_components;
				unsigned off;
				if (in->def.bit_size < 8 || !scratch_offset(in->src[0], size, bytes, &off)) {
					wild = true;
				} else {
					memset(read + off, 1, bytes);
				}
			}
		}
	}
	unsigned dropped = 0;
	if (!wild) {
		nir_foreach_function_impl(impl, nir) {
			nir_foreach_block(block, impl) {
				nir_foreach_instr_safe(instr, block) {
					if (instr->type != nir_instr_type_intrinsic ||
					    nir_instr_as_intrinsic(instr)->intrinsic != nir_intrinsic_store_scratch) {
						continue;
					}
					nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
					const nir_def *v = in->src[0].ssa;
					const unsigned bytes = v->bit_size / 8 * v->num_components;
					unsigned off;
					if (v->bit_size < 8 || !scratch_offset(in->src[1], size, bytes, &off)) {
						continue;
					}
					bool used = false;
					for (unsigned k = 0; !used && k < bytes; k++) {
						used = read[off + k] != 0;
					}
					if (!used) {
						nir_instr_remove(instr);
						dropped++;
					}
				}
			}
			nir_metadata_preserve(impl, nir_metadata_control_flow);
		}
	}
	free(read);
	return dropped;
}

/*
 * Round 137: what a small shader still keeps in scratch, as values in
 * registers (Mesa's nir_lower_scratch_to_var and nir_lower_vars_to_ssa):
 * RenderBox's primitives and strokes kept one to seven loads each, and with
 * them a store or more to memory for every pixel. Only when every access left
 * is at a constant offset: a single one that is not would leave an array
 * Panfrost has to put back into scratch. Only for halves and whole words,
 * whose packing its compiler has (bytes would come apart by an operation it
 * may not have). And only in a small shader: its
 * register allocator starts again for each value it has to spill, up to a
 * thousand times, and what it does after that is a crash; Core Animation's
 * generic shader (28,500 instructions, 34 s to compile as it is) and the uber
 * shader stay as they were. Half of the 64 registers at most (128 bytes).
 * Round 138: b2l_pass_check.c runs all of this in Mesa itself and Panfrost's
 * compiler, on the build machine. Returns how many loads went.
 */
#define SCRATCH_VALUES_INSTRS   4000
#define SCRATCH_VALUES_BYTES    128

static unsigned
scratch_to_values(nir_shader *nir)
{
	const unsigned size = nir->scratch_size;
	unsigned instrs = 0, loads = 0;
	if (size == 0 || size > SCRATCH_VALUES_BYTES) {
		return 0;
	}
	for (unsigned pass = 0; pass < 2; pass++) {
		nir_foreach_function_impl(impl, nir) {
			nir_foreach_block(block, impl) {
				nir_foreach_instr(instr, block) {
					instrs += pass == 0;
					if (instr->type != nir_instr_type_intrinsic) {
						continue;
					}
					nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
					const bool load = in->intrinsic == nir_intrinsic_load_scratch;
					if (!load && in->intrinsic != nir_intrinsic_store_scratch) {
						continue;
					}
					const nir_def *v = load ? &in->def : in->src[0].ssa;
					unsigned off;
					if ((v->bit_size != 16 && v->bit_size != 32) ||
					    !scratch_offset(in->src[load ? 0 : 1], size, v->bit_size / 8 * v->num_components, &off) ||
					    off % (v->bit_size / 8) != 0) {
						return 0;       /* the first pass: nothing is changed yet */
					}
					if (pass == 0) {
						loads += load;
					} else {
						/* scratch starts at 0: where a constant offset lies in a word is known */
						nir_intrinsic_set_align(in, 16, off % 16);
					}
				}
			}
		}
		if (loads == 0 || instrs > SCRATCH_VALUES_INSTRS) {
			return 0;
		}
	}
	if (!nir_lower_scratch_to_var(nir)) {
		return 0;
	}
	nir_remove_dead_variables(nir, nir_var_function_temp, NULL);
	return loads;
}

static void
forward_scratch(nir_shader *nir, struct scratch_fold *r)
{
	memset(r, 0, sizeof(*r));
	r->bytes_before = r->bytes_after = nir->scratch_size;
	nir_function_impl *impl = nir_shader_get_entrypoint(nir);
	const unsigned size = nir->scratch_size;
	if (impl == NULL || size == 0) {
		return;
	}
	uint8_t *value = calloc(size, 1), *known = calloc(size, 1), *later = calloc(size, 1);
	if (value == NULL || known == NULL || later == NULL) {
		free(value);
		free(known);
		free(later);
		return;
	}
	nir_block *entry = nir_start_block(impl);
	bool wild = false;      /* a store outside the entry block at an offset that is not a constant */
	nir_foreach_block(block, impl) {
		if (block == entry) {
			continue;
		}
		nir_foreach_instr(instr, block) {
			if (instr->type != nir_instr_type_intrinsic ||
			    nir_instr_as_intrinsic(instr)->intrinsic != nir_intrinsic_store_scratch) {
				continue;
			}
			nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
			const nir_def *v = in->src[0].ssa;
			unsigned off;
			if (v->bit_size < 8 || !scratch_offset(in->src[1], size, v->bit_size / 8 * v->num_components, &off)) {
				wild = true;
			} else {
				memset(later + off, 1, v->bit_size / 8 * v->num_components);
			}
		}
	}
	nir_builder b = nir_builder_at(nir_before_impl(impl));
	nir_foreach_block(block, impl) {
		const bool in_entry = block == entry;
		nir_foreach_instr_safe(instr, block) {
			if (instr->type != nir_instr_type_intrinsic) {
				continue;
			}
			nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
			if (in->intrinsic == nir_intrinsic_store_scratch && in_entry) {
				const nir_def *v = in->src[0].ssa;
				const unsigned per = v->bit_size / 8;
				unsigned off;
				if (v->bit_size < 8 || !scratch_offset(in->src[1], size, per * v->num_components, &off)) {
					memset(known, 0, size);
					continue;
				}
				const nir_const_value *cv = nir_src_is_const(in->src[0]) ? nir_src_as_const_value(in->src[0]) : NULL;
				const unsigned mask = nir_intrinsic_write_mask(in);
				for (unsigned c = 0; c < v->num_components; c++) {
					if ((mask & (1u << c)) == 0) {
						continue;
					}
					const uint64_t u = cv != NULL ? nir_const_value_as_uint(cv[c], v->bit_size) : 0;
					for (unsigned k = 0; k < per; k++) {
						value[off + c * per + k] = (uint8_t)(u >> (8 * k));      /* little-endian */
						known[off + c * per + k] = cv != NULL;
					}
				}
			} else if (in->intrinsic == nir_intrinsic_load_scratch) {
				r->loads++;
				nir_def *d = &in->def;
				const unsigned per = d->bit_size / 8;
				unsigned off;
				if (d->bit_size < 8 || (wild && !in_entry) ||
				    !scratch_offset(in->src[0], size, per * d->num_components, &off)) {
					continue;
				}
				bool all = true;
				for (unsigned k = 0; all && k < per * d->num_components; k++) {
					all = known[off + k] && (in_entry || !later[off + k]);
				}
				if (!all) {
					continue;
				}
				nir_const_value cv[NIR_MAX_VEC_COMPONENTS];
				for (unsigned c = 0; c < d->num_components; c++) {
					uint64_t u = 0;
					for (unsigned k = 0; k < per; k++) {
						u |= (uint64_t)value[off + c * per + k] << (8 * k);
					}
					cv[c] = nir_const_value_for_raw_uint(u, d->bit_size);
				}
				b.cursor = nir_before_instr(instr);
				nir_def *imm = nir_build_imm(&b, d->num_components, d->bit_size, cv);
				nir_def_rewrite_uses(d, imm);
				nir_instr_remove(instr);
				r->forwarded++;
			}
		}
	}
	nir_metadata_preserve(impl, nir_metadata_control_flow);
	free(value);
	free(known);
	free(later);
	bool progress = r->forwarded != 0;
	for (unsigned i = 0; progress && i < 16; i++) {
		progress = false;
		progress |= nir_copy_prop(nir);
		progress |= nir_opt_constant_folding(nir);
		progress |= nir_opt_algebraic(nir);
		progress |= nir_opt_dce(nir);
		progress |= nir_opt_dead_cf(nir);
		progress |= nir_opt_cse(nir);
	}
	if (count_intrinsics(nir, nir_intrinsic_load_scratch) != 0) {
		/* round 136: the stores no load left reads */
		r->stores_dropped = drop_unread_scratch_stores(nir, size);
		if (r->stores_dropped != 0) {
			nir_opt_dce(nir);
		}
	}
	/*
	 * Round 137 (boot 140): with no load at all, the function returned here
	 * and every store stayed: Core Animation's plain copy (fixed_frag_lph_cph)
	 * has none, and its 123 stores, 123 writes to memory for each pixel that
	 * nothing reads, were most of the 20 ms the GPU took for one layer of the
	 * whole panel.
	 */
	if (count_intrinsics(nir, nir_intrinsic_load_scratch) == 0) {
		nir_foreach_function_impl(fi, nir) {
			nir_foreach_block(block, fi) {
				nir_foreach_instr_safe(instr, block) {
					if (instr->type == nir_instr_type_intrinsic &&
					    nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_store_scratch) {
						nir_instr_remove(instr);
						r->stores_dropped++;
					}
				}
			}
			nir_metadata_preserve(fi, nir_metadata_control_flow);
		}
		nir_opt_dce(nir);
		nir->scratch_size = 0;
	} else {
		r->in_registers = scratch_to_values(nir);
	}
	r->bytes_after = nir->scratch_size;
}

/*
 * A fragment shader that asks for a framebuffer fetch and makes none. Metal's
 * frontend turns every fetch into a load_output, and folding the function's
 * constants often removes the last one, but the shader stayed marked: for
 * Panfrost it reads the target, so no pixel of it may be skipped under an
 * opaque one drawn later, nor may it hide those before it. Until round 137
 * the mark went only where a scratch load had been forwarded, which left it on
 * Core Animation's plain copy ("0 framebuffer fetches (fbfetch on)").
 */
static void
drop_unused_fetch(nir_shader *nir, struct scratch_fold *r)
{
	const bool fs = nir->info.stage == MESA_SHADER_FRAGMENT;
	r->fbfetch_before = fs && nir->info.fs.uses_fbfetch_output;
	if (r->fbfetch_before && count_intrinsics(nir, nir_intrinsic_load_output) == 0) {
		nir->info.fs.uses_fbfetch_output = false;
		nir->info.fs.fbfetch_coherent = false;
		nir->info.outputs_read = 0;
	}
	r->fbfetch_after = fs && nir->info.fs.uses_fbfetch_output;
}

/*
 * S10 port, M2c (boot 78): with the scratch choice settled, Core Animation's
 * 2D colour is color_lin, a 16-bit (f16vec4) noperspective varying, and it
 * drew wrong until it was made 32-bit in both stages: the vertex shader
 * converts before its store, the fragment shader converts back after its
 * load. That was put down to Panfrost's noperspective code (written for GL,
 * where such a varying is 32-bit) and done for noperspective varyings only.
 *
 * Round 132 (boot 132): the rule is wider, and it is Panfrost's own. On
 * Bifrost (the S10's Mali-G76) its compiler writes a vertex stage's varying
 * from 32-bit registers whatever the value is (bi_emit_store_vary: "we
 * require 32-bit", an assert a release build does not have, as is the one in
 * bi_emit_load_vary for a flat varying read); GL never asks for anything
 * else there, since it narrows only a fragment stage's inputs. Metal's half
 * varyings came through as 16-bit stores: four halves in two registers read
 * as four floats, so the first two components were each a pair of halves
 * taken as one float (close to zero for any colour) and the other two were
 * whatever the next registers held. Maps' labels pass the text's and the
 * halo's colour so (the halo, a light grey, drew pure blue), its ground the
 * light of each vertex (land and sea drew black), and RenderBox's and
 * SwiftUI's shaders are full of them. Every varying narrower than 32 bits,
 * float or integer, whatever its interpolation, is now 32-bit in both
 * stages; a vertex function with no fragment function too. The tests' label
 * "b2l:narrow" skips this (their control).
 */
static bool
is_narrow_value(const struct glsl_type *t)
{
	if (!glsl_type_is_vector_or_scalar(t)) {
		return false;
	}
	switch (glsl_get_base_type(t)) {
	case GLSL_TYPE_FLOAT16:
	case GLSL_TYPE_INT16:
	case GLSL_TYPE_UINT16:
	case GLSL_TYPE_INT8:
	case GLSL_TYPE_UINT8:
		return true;
	default:
		return false;
	}
}

static const struct glsl_type *
wide_type(const struct glsl_type *t)
{
	const enum glsl_base_type base = glsl_get_base_type(t);
	return glsl_vector_type(base == GLSL_TYPE_FLOAT16 ? GLSL_TYPE_FLOAT :
	    base == GLSL_TYPE_UINT16 || base == GLSL_TYPE_UINT8 ? GLSL_TYPE_UINT : GLSL_TYPE_INT, glsl_get_components(t));
}

/* The loads and stores of the variables in the set, which are 32-bit now: a
 * load gives 32 bits and is narrowed to what the function reads, a store's
 * value is widened first. */
static void
widen_derefs(nir_shader *nir, struct set *vars)
{
	nir_function_impl *impl = nir_shader_get_entrypoint(nir);
	nir_builder b = nir_builder_at(nir_before_impl(impl));
	nir_foreach_block(block, impl) {
		nir_foreach_instr_safe(instr, block) {
			if (instr->type == nir_instr_type_deref) {
				nir_deref_instr *d = nir_instr_as_deref(instr);
				if (d->deref_type == nir_deref_type_var && _mesa_set_search(vars, d->var) != NULL) {
					d->type = d->var->type;
				}
				continue;
			}
			if (instr->type != nir_instr_type_intrinsic) {
				continue;
			}
			nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
			const bool load = in->intrinsic == nir_intrinsic_load_deref ||
			    in->intrinsic == nir_intrinsic_interp_deref_at_centroid ||
			    in->intrinsic == nir_intrinsic_interp_deref_at_sample ||
			    in->intrinsic == nir_intrinsic_interp_deref_at_offset ||
			    in->intrinsic == nir_intrinsic_interp_deref_at_vertex;
			if (!load && in->intrinsic != nir_intrinsic_store_deref) {
				continue;
			}
			nir_variable *var = nir_deref_instr_get_variable(nir_src_as_deref(in->src[0]));
			if (var == NULL || _mesa_set_search(vars, var) == NULL) {
				continue;
			}
			const enum glsl_base_type base = glsl_get_base_type(var->type);
			if (load && in->def.bit_size < 32) {
				const unsigned bits = in->def.bit_size;
				in->def.bit_size = 32;
				b.cursor = nir_after_instr(instr);
				nir_def *narrow = base == GLSL_TYPE_FLOAT ? nir_f2fN(&b, &in->def, bits) : nir_u2uN(&b, &in->def, bits);
				nir_def_rewrite_uses_after(&in->def, narrow, narrow->parent_instr);
			} else if (!load && in->src[1].ssa->bit_size < 32) {
				b.cursor = nir_before_instr(instr);
				nir_def *value = in->src[1].ssa;
				nir_src_rewrite(&in->src[1], base == GLSL_TYPE_FLOAT ? nir_f2f32(&b, value) :
				    base == GLSL_TYPE_UINT ? nir_u2u32(&b, value) : nir_i2i32(&b, value));
			}
		}
	}
	nir_metadata_preserve(impl, nir_metadata_control_flow);
}

/* One stage's varyings (a vertex function's outputs, a fragment function's
 * inputs) made 32-bit. Returns how many were narrower. */
static unsigned
widen_stage_varyings(nir_shader *nir, nir_variable_mode mode)
{
	struct set *vars = _mesa_pointer_set_create(NULL);
	nir_foreach_variable_with_modes(var, nir, mode) {
		if (is_narrow_value(var->type)) {
			var->type = wide_type(var->type);
			_mesa_set_add(vars, var);
		}
	}
	const unsigned n = vars->entries;
	if (n != 0) {
		widen_derefs(nir, vars);
	}
	_mesa_set_destroy(vars, NULL);
	return n;
}

static unsigned
widen_varyings(nir_shader *vs, nir_shader *fs)
{
	const unsigned out = widen_stage_varyings(vs, nir_var_shader_out);
	return out + (fs != NULL ? widen_stage_varyings(fs, nir_var_shader_in) : 0);
}

/*
 * Round 176, after Scion's b9c6a9e99 (MIT-0): how fast a half changes from one
 * pixel to the next is asked of the number it was made from. Of two halves the
 * difference has few bits left, and the soft edges of Core Animation, one over
 * that slope, came in steps (up to 9 of 255 from Apple's own). After
 * widen_varyings, which leaves the 32-bit input behind a conversion.
 */
static bool
slope_of_the_float(nir_builder *b, nir_intrinsic_instr *in, void *count)
{
	const bool x = in->intrinsic == nir_intrinsic_ddx, y = in->intrinsic == nir_intrinsic_ddy;
	if ((!x && !y) || in->def.bit_size != 16) {
		return false;
	}
	b->cursor = nir_before_instr(&in->instr);
	nir_def *part[NIR_MAX_VEC_COMPONENTS];
	const unsigned n = in->def.num_components;
	for (unsigned i = 0; i < n; i++) {
		nir_scalar s = nir_scalar_resolved(in->src[0].ssa, i);
		if (nir_scalar_is_alu(s)) {
			const nir_op op = nir_scalar_alu_op(s);
			if (op == nir_op_f2f16 || op == nir_op_f2fmp || op == nir_op_f2f16_rtne) {
				s = nir_scalar_chase_alu_src(s, 0);
			}
		}
		nir_def *v = nir_channel(b, s.def, s.comp);
		part[i] = s.def->bit_size == 32 ? v : nir_f2f32(b, v);
	}
	nir_def *wide = nir_vec(b, part, n);
	nir_def_replace(&in->def, nir_f2f16(b, x ? nir_ddx(b, wide) : nir_ddy(b, wide)));
	++*(unsigned *)count;
	return true;
}

/* forward_scratch and drop_unused_fetch, and one line about them (the first 60 of a process). */
static void
fold_scratch(nir_shader *nir, const char *name, const char *label)
{
	static unsigned noted;
	if (label != NULL && strstr(label, "b2l:raw-scratch") != NULL) {
		b2l_drm_note("mtl M2: %s: scratch left as it is (%u bytes), b2l:raw-scratch", name, nir->scratch_size);
		return;
	}
	struct scratch_fold r;
	forward_scratch(nir, &r);
	drop_unused_fetch(nir, &r);
	if ((r.loads != 0 || r.stores_dropped != 0 || r.fbfetch_before != r.fbfetch_after) && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 60) {
		b2l_drm_detail("mtl M2: %s: scratch %u of %u loads forwarded, %u kept in registers, %u stores dropped, %u -> %u bytes%s",
		    name, r.forwarded, r.loads, r.in_registers, r.stores_dropped, r.bytes_before, r.bytes_after,
		    r.fbfetch_before && !r.fbfetch_after ? ", framebuffer fetch no longer needed" : "");
	}
}

/*
 * M4 (boot 84): backboardd made more than 150 pipelines of the same few
 * functions, each one cloning, fixing, serializing and hashing their NIR
 * again (the uber shader's 26,000 instructions take a while). A pipeline is
 * kept by its functions' keys and its whole descriptor (formats, blending,
 * vertex layout, label); the same request gets the same pipeline. Pipelines
 * are immutable once made.
 */
static bool
pipeline_key(const struct b2l_mtl_render_pipeline_desc *desc, unsigned char sha1[20])
{
	if (!desc->vertex->keyed || (desc->fragment != NULL && !desc->fragment->keyed)) {
		return false;
	}
	struct b2l_mtl_render_pipeline_desc d = *desc;
	d.vertex = d.fragment = NULL;
	if (strstr(d.label, "b2l:") == NULL) {
		memset(d.label, 0, sizeof(d.label));    /* a name only, unless a test's control */
	}
	struct mesa_sha1 ctx;
	_mesa_sha1_init(&ctx);
	_mesa_sha1_update(&ctx, desc->vertex->key, 20);
	if (desc->fragment != NULL) {
		_mesa_sha1_update(&ctx, desc->fragment->key, 20);
	}
	_mesa_sha1_update(&ctx, &d, sizeof(d));
	_mesa_sha1_final(&ctx, sha1);
	return true;
}

/*
 * M4 (boot 85): Panfrost's disk cache keys a shader by the SHA-1 of its NIR,
 * and the next boot compiled Core Animation's generic shader again although
 * the cache held what the first one stored. A stage made for a keyed pipeline
 * is named "b2l:" and the SHA-1 of the pipeline's key and the stage, what it
 * was made from; patch_pan_disk_cache.py keys such a shader by its name. Done
 * after shader_key(), so that sharing within the process still goes by NIR.
 *
 * Round 144: what a pipeline becomes also depends on this layer, so its name
 * holds B2L_LAYER_ID; and that alone made every new build compile everything
 * again (boot 150: 38.7 and 25.1 s before the first picture, for a NIR three
 * earlier builds had compiled). A second name follows, the NIR's own SHA-1
 * (shader_key): the shader is found by it when only this layer has changed.
 */
static void
name_for_disk(nir_shader *nir, const unsigned char pkey[20], char stage, const unsigned char *nir_sha1)
{
	unsigned char sha1[20];
	struct mesa_sha1 ctx;
	_mesa_sha1_init(&ctx);
	_mesa_sha1_update(&ctx, pkey, 20);
	_mesa_sha1_update(&ctx, &stage, 1);
	_mesa_sha1_update(&ctx, B2L_LAYER_ID, sizeof(B2L_LAYER_ID));
	_mesa_sha1_final(&ctx, sha1);
	char hex[41], own[41] = "";
	_mesa_sha1_format(hex, sha1);
	if (nir_sha1 != NULL) {
		_mesa_sha1_format(own, nir_sha1);
	}
	nir->info.name = ralloc_asprintf(nir, "b2l:%s%s%s", hex, nir_sha1 != NULL ? ":" : "", own);
}

static struct b2l_mtl_render_pipeline *
pipeline_kept(struct b2l_mtl_device *dev, const unsigned char sha1[20], unsigned *hits)
{
	struct b2l_mtl_render_pipeline *p = NULL;
	pthread_mutex_lock(&dev->functions_lock);
	for (unsigned i = 0; i < ARRAY_SIZE(dev->pipelines); i++) {
		if (dev->pipelines[i].pipeline != NULL && memcmp(dev->pipelines[i].sha1, sha1, 20) == 0) {
			p = obj_ref(dev->pipelines[i].pipeline);
			*hits = ++dev->pipeline_hits;
			break;
		}
	}
	pthread_mutex_unlock(&dev->functions_lock);
	return p;
}

static void
pipeline_keep(struct b2l_mtl_device *dev, const unsigned char sha1[20], struct b2l_mtl_render_pipeline *p)
{
	pthread_mutex_lock(&dev->functions_lock);
	struct kept_pipeline *slot = &dev->pipelines[dev->pipeline_next++ % ARRAY_SIZE(dev->pipelines)];
	struct b2l_mtl_render_pipeline *old = slot->pipeline;
	memcpy(slot->sha1, sha1, 20);
	slot->pipeline = obj_ref(p);
	pthread_mutex_unlock(&dev->functions_lock);
	obj_unref(old);         /* a pipeline takes the device lock to go: outside functions_lock */
}

static bool switched_off(const char *what);

/*
 * Round 179: may this pipeline's descriptors be chosen by the instance (air_pick.c)? The fragment function knows its instance from
 * an input, which has to be the vertex function's [[instance_id]] and nothing that was made of it. `b2l_bindless=0' among the boot
 * arguments refuses them all, as before.
 */
static bool
picks_known(const struct b2l_mtl_render_pipeline_desc *desc, char *why, size_t why_size)
{
	struct b2l_mtl_function *const f[] = { desc->vertex, desc->fragment };
	unsigned picks = 0;
	for (unsigned s = 0; s < ARRAY_SIZE(f); s++) {
		for (unsigned i = 0; f[s] != NULL && i < f[s]->info.num_resources; i++) {
			const struct air_argbuf_pick *pick = &f[s]->info.resources[i].pick;
			picks += pick->by != AIR_PICK_NONE;
			bool known = pick->by != AIR_PICK_INPUT;
			for (unsigned k = 0; !known && k < desc->vertex->info.num_varyings; k++) {
				const struct air_varying *v = &desc->vertex->info.varyings[k];
				known = v->instance && v->link != NULL && strcmp(v->link, pick->link) == 0;
			}
			if (!known) {
				say(why, why_size, "%s chooses a descriptor by its input %s, which %s does not give the instance's "
				    "number", function_name(f[s]), pick->link, function_name(desc->vertex));
				return false;
			}
		}
	}
	if (picks == 0) {
		return true;
	}
	static int off = -1;
	if (off < 0) {
		off = switched_off("b2l_bindless=0");
	}
	if (off) {
		say(why, why_size, "%s chooses descriptors by the instance (b2l_bindless=0)", function_name(desc->vertex));
		return false;
	}
	for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
		if (desc->layout[i].step_function == 2 && desc->layout[i].step_rate > 1) {
			say(why, why_size, "%s chooses descriptors by the instance, and has attributes that go on every %u of them",
			    function_name(desc->vertex), desc->layout[i].step_rate);
			return false;
		}
	}
	return true;
}

static struct b2l_mtl_render_pipeline *
render_pipeline_new(struct b2l_mtl_device *dev, const struct b2l_mtl_render_pipeline_desc *desc,
    struct b2l_mtl_pipeline_report *report, char *why, size_t why_size)
{
	struct b2l_mtl_pipeline_report scratch;
	if (report == NULL) {
		report = &scratch;
	}
	memset(report, 0, sizeof(*report));
	if (desc->vertex == NULL) {
		say(why, why_size, "no vertex function");
		return NULL;
	}
	if (desc->vertex->stage != MESA_SHADER_VERTEX ||
	    (desc->fragment != NULL && desc->fragment->stage != MESA_SHADER_FRAGMENT)) {
		say(why, why_size, "stages %d and %d are not a vertex and a fragment function", desc->vertex->stage,
		    desc->fragment != NULL ? desc->fragment->stage : -1);
		return NULL;
	}
	uint64_t t0 = now_us();
	const uint64_t p_start = t0;
	bool translated = function_translate(dev, desc->vertex) &&
	    (desc->fragment == NULL || function_translate(dev, desc->fragment));
	report->translate_ms = (uint32_t)((now_us() - t0) / 1000);
	if (!translated) {
		say(why, why_size, "%s", desc->vertex->failed ? desc->vertex->error : desc->fragment->error);
		return NULL;
	}
	if (!picks_known(desc, why, why_size)) {
		return NULL;
	}
	report->vs_instructions = desc->vertex->instructions;
	report->fs_instructions = desc->fragment != NULL ? desc->fragment->instructions : 0;
	unsigned char pkey[20];
	const bool pkeyed = strstr(desc->label, "b2l:no-share") == NULL && pipeline_key(desc, pkey);
	if (pkeyed) {
		unsigned hits = 0;
		struct b2l_mtl_render_pipeline *kept = pipeline_kept(dev, pkey, &hits);
		if (kept != NULL) {
			if (hits <= 24 || hits % 200 == 0) {
				b2l_drm_detail("mtl M4: pipeline %s + %s: the same as one made before, given again (%u so far)",
				    function_name(desc->vertex), desc->fragment != NULL ? function_name(desc->fragment) : "-", hits);
			}
			return kept;
		}
	}

	struct b2l_mtl_render_pipeline *p = calloc(1, sizeof(*p));
	if (p == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&p->base, render_pipeline_destroy);
	p->dev = dev;
	p->vertex = obj_ref(desc->vertex);
	p->fragment = obj_ref(desc->fragment);
	p->desc = *desc;
	p->desc.vertex = p->desc.fragment = NULL;

	nir_shader *vs = nir_shader_clone(NULL, desc->vertex->nir);
	nir_shader *fs = desc->fragment != NULL ? nir_shader_clone(NULL, desc->fragment->nir) : NULL;
	if (fs != NULL && (varyings_share(&desc->vertex->info) || varyings_share(&desc->fragment->info))) {
		if (!share_varyings(vs, fs, &desc->vertex->info, &desc->fragment->info, report)) {
			say(why, why_size, "%s and %s: more values between them than %u slots of four numbers hold",
			    function_name(desc->vertex), function_name(desc->fragment), AIR_VARYING_SLOTS);
			ralloc_free(vs);
			ralloc_free(fs);
			obj_unref(p);
			return NULL;
		}
	} else if (fs != NULL) {
		link_varyings(fs, &desc->vertex->info, &desc->fragment->info, report);
	}
	if (strstr(desc->label, "b2l:keep") == NULL) {
		fix_outputs(vs, strstr(desc->label, "b2l:no-psiz") != NULL, function_name(desc->vertex));
		if (fs != NULL) {
			fix_outputs(fs, false, function_name(desc->fragment));
		}
	}
	if (fs != NULL && strstr(desc->label, "b2l:all-targets") == NULL) {
		static unsigned noted;
		const uint32_t dropped = drop_missing_targets(fs, desc);
		if (dropped != 0 && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 40) {
			b2l_drm_detail("mtl M2: %s: colour outputs 0x%x have no attachment; their stores dropped",
			    function_name(desc->fragment), dropped);
		}
	}
	if (strstr(desc->label, "b2l:narrow") == NULL) {
		static unsigned noted;
		const unsigned widened = widen_varyings(vs, fs);
		if (widened != 0 && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 40) {
			b2l_drm_detail("mtl M2: %s + %s: %u varyings narrower than 32 bits made 32-bit in both stages",
			    function_name(desc->vertex), desc->fragment != NULL ? function_name(desc->fragment) : "no fragment function",
			    widened);
		}
	}
	if (fs != NULL) {
		static unsigned noted;
		unsigned slopes = 0;
		nir_shader_intrinsics_pass(fs, slope_of_the_float, nir_metadata_control_flow, &slopes);
		if (slopes != 0 && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 24) {
			b2l_drm_detail("mtl M2: %s: %u slopes of halves taken of 32-bit numbers", function_name(desc->fragment), slopes);
		}
	}
	fold_scratch(vs, function_name(desc->vertex), desc->label);
	if (fs != NULL) {
		fold_scratch(fs, function_name(desc->fragment), desc->label);
	}
	/*
	 * S10 port, M2c (boot 80): every variant of Core Animation's red layer
	 * still came out zero with its fragment shader down to color0 = the
	 * vertex colour, while its positions were right. Panfrost counts a vertex
	 * shader's attributes as the inputs it reads (pan_shader.c:
	 * attribute_count = bitcount(inputs_read)) and indexes them by driver
	 * location, as Gallium's frontends number only the inputs a shader reads.
	 * fixed_vert_lph_spc declares five (position, two texture coordinates,
	 * colour, point size) and reads two, so its colour sat at location 3 of 2
	 * attribute descriptors. The inputs it does not read go before the
	 * locations are given; the elements below follow them. The tests' label
	 * "b2l:all-inputs" skips this (their control).
	 */
	if (strstr(desc->label, "b2l:all-inputs") == NULL) {
		static unsigned noted;
		unsigned before = 0, after = 0;
		nir_opt_dce(vs);
		nir_foreach_shader_in_variable(var, vs) {
			(void)var;
			before++;
		}
		nir_remove_dead_variables(vs, nir_var_shader_in, NULL);
		nir_foreach_shader_in_variable(var, vs) {
			(void)var;
			after++;
		}
		if (after != before && __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 40) {
			b2l_drm_detail("mtl M2: %s: %u of %u vertex inputs not read, removed; the other %u numbered from 0",
			    function_name(desc->vertex), before - after, before, after);
		}
	}
	prepare_for_gallium(vs);
	if (fs != NULL) {
		prepare_for_gallium(fs);
		(void)note_fragment(desc->fragment, fs);       /* M4: the M2c NIR dump is gone */
		(void)dump_nir;
	}

	/* Vertex elements in driver-location order, from the descriptor.
	 *
	 * S10 port, M2c (boot 78): an attribute the descriptor does not describe
	 * (fixed_vert_lph_spc's point_size) read buffer 0 with stride 0, and with
	 * the vertices in buffer 0 too nothing was drawn: Panfrost keeps one
	 * stride per vertex buffer, so the last element's 0 made every vertex the
	 * first. Those attributes now read a slot of their own, one no described
	 * attribute uses, where bind_vertex always puts the zero buffer. */
	struct pipe_vertex_element elements[PIPE_MAX_ATTRIBS];
	memset(elements, 0, sizeof(elements));
	unsigned num_elements = 0;
	uint32_t described = 0;
	nir_foreach_shader_in_variable(var, vs) {
		int index = var->data.location - VERT_ATTRIB_GENERIC0;
		if (index >= 0 && index < B2L_MTL_MAX_ATTRIBUTES &&
		    vertex_format(desc->attribute[index].format) != PIPE_FORMAT_NONE &&
		    desc->attribute[index].buffer < B2L_MTL_MAX_BUFFERS) {
			described |= 1u << desc->attribute[index].buffer;
		}
	}
	const unsigned zero_slot = described == 0xffffffffu ? 32u : (unsigned)__builtin_ctz(~described);
	p->zero_slot = -1;
	nir_foreach_shader_in_variable(var, vs) {
		unsigned slot = var->data.driver_location;
		int index = var->data.location - VERT_ATTRIB_GENERIC0;
		if (slot >= PIPE_MAX_ATTRIBS) {
			continue;
		}
		struct pipe_vertex_element *e = &elements[slot];
		enum pipe_format format = index >= 0 && index < B2L_MTL_MAX_ATTRIBUTES ?
		    vertex_format(desc->attribute[index].format) : PIPE_FORMAT_NONE;
		if (format == PIPE_FORMAT_NONE) {
			/* not described: a zero read from the zero slot */
			e->src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
			if (zero_slot < B2L_MTL_MAX_BUFFERS) {
				e->vertex_buffer_index = zero_slot;
				p->zero_slot = (int)zero_slot;
			}
		} else {
			uint32_t buffer = desc->attribute[index].buffer;
			e->src_format = format;
			e->src_offset = (uint16_t)desc->attribute[index].offset;
			e->vertex_buffer_index = buffer < B2L_MTL_MAX_BUFFERS ? buffer : 0;
			if (buffer < B2L_MTL_MAX_BUFFERS) {
				uint32_t step = desc->layout[buffer].step_function;
				e->src_stride = step == 0 ? 0 : (uint16_t)desc->layout[buffer].stride;
				e->instance_divisor = step == 2 ? MAX2(desc->layout[buffer].step_rate, 1) : 0;
			}
		}
		num_elements = MAX2(num_elements, slot + 1);
	}
	report->attributes = num_elements;
	for (unsigned i = 0; i < num_elements; i++) {
		p->vb_mask |= 1u << elements[i].vertex_buffer_index;
		p->vb_count = MAX2(p->vb_count, elements[i].vertex_buffer_index + 1u);
	}
	p->point_size = (vs->info.outputs_written & VARYING_BIT_PSIZ) != 0;
	if (vs->info.outputs_written & (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1)) {
		p->clip_planes = MIN2(vs->info.clip_distance_array_size, 8);
	}
	stage_bindings_of(&desc->vertex->info, vs, function_name(desc->vertex), &p->bind[B2L_MTL_VERTEX]);
	if (fs != NULL) {
		stage_bindings_of(&desc->fragment->info, fs, function_name(desc->fragment), &p->bind[B2L_MTL_FRAGMENT]);
	}

	struct pipe_blend_state blend;
	memset(&blend, 0, sizeof(blend));
	blend.independent_blend_enable = 1;
	blend.alpha_to_coverage = desc->alpha_to_coverage;
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		const struct b2l_mtl_color_desc *c = &desc->color[i];
		if (c->pixel_format != 0) {
			blend.max_rt = i;
		}
		blend.rt[i].colormask = write_mask(c->write_mask);
		if (c->blend) {
			blend.rt[i].blend_enable = 1;
			blend.rt[i].rgb_func = blend_op(c->rgb_op);
			blend.rt[i].alpha_func = blend_op(c->alpha_op);
			blend.rt[i].rgb_src_factor = blend_factor(c->src_rgb);
			blend.rt[i].rgb_dst_factor = blend_factor(c->dst_rgb);
			blend.rt[i].alpha_src_factor = blend_factor(c->src_alpha);
			blend.rt[i].alpha_dst_factor = blend_factor(c->dst_alpha);
		}
	}

	struct pipe_context *pipe = dev->pipe;
	/*
	 * Round 129 (boot 129): every shader is a "separate" one. Gallium binds a
	 * vertex and a fragment shader on their own, and Panfrost joins the two
	 * (which varying the fragment shader reads from where: pan_linkage) once
	 * for a vertex shader, the first time it draws, unless either says it may
	 * meet other partners -- nir's separate_shader, which OpenGL sets for
	 * separable programs only, since a linked program has shaders of its own.
	 * Here one vertex shader serves many pipelines (shader_get: the same NIR is
	 * made once): QuartzCore's plane__vertex went with six fragment shaders
	 * in boot 129, VectorKit's glyph vertex shader with more than one variant
	 * of its fragment function. The second partner read its varyings by the
	 * first one's table; when the first read none there was no table, and the
	 * GPU reads address 0 then (the likeliest cause of Maps's 29 lost fragment
	 * jobs, each leaving the rest of the map as it was). The bit is in the
	 * NIR's identity below, so it is set before the keys.
	 */
	vs->info.separate_shader = true;
	if (fs != NULL) {
		fs->info.separate_shader = true;
	}
	p->wide[B2L_MTL_VERTEX] = wide_keep(vs, p->bind[B2L_MTL_VERTEX].wide_able);
	p->wide[B2L_MTL_FRAGMENT] = fs != NULL ? wide_keep(fs, p->bind[B2L_MTL_FRAGMENT].wide_able) : NULL;
	/* M4: the final NIR's identity, outside the lock (a large shader takes
	 * some milliseconds to serialize). */
	unsigned char vs_key[20], fs_key[20];
	const bool vs_keyed = strstr(desc->label, "b2l:no-share") == NULL && shader_key(vs, vs_key);
	const bool fs_keyed = fs != NULL && strstr(desc->label, "b2l:no-share") == NULL && shader_key(fs, fs_key);
	if (pkeyed) {
		name_for_disk(vs, pkey, 'v', vs_keyed ? vs_key : NULL);
		if (fs != NULL) {
			name_for_disk(fs, pkey, 'f', fs_keyed ? fs_key : NULL);
		}
	}
	const uint64_t p_passes = now_us();     /* boot 91: the end of this layer's own passes */
	pthread_mutex_lock(&dev->lock);
	uint64_t t1 = now_us();
	stall_add(STALL_PIPELINE_LOCK, t1 - p_passes);
	bool vs_hit = false, fs_hit = false;
	uint32_t vs_ms = 0, fs_ms = 0;
	/* the driver owns the NIR now (or it was freed for a shader made before) */
	p->vs = shader_get(dev, vs, vs_keyed ? vs_key : NULL, &p->vs_shared, &vs_hit, &vs_ms);
	if (fs != NULL) {
		p->fs = shader_get(dev, fs, fs_keyed ? fs_key : NULL, &p->fs_shared, &fs_hit, &fs_ms);
	}
	report->compile_ms = (uint32_t)((now_us() - t1) / 1000);
	const unsigned shader_hits = dev->shader_hits, shader_saved = dev->shader_saved_ms;
	p->blend = pipe->create_blend_state(pipe, &blend);
	if (num_elements != 0) {
		p->velems = pipe->create_vertex_elements_state(pipe, num_elements, elements);
	}
	p->num_elements = num_elements;
	unsigned inline_count = 0;
	for (unsigned s = 0; s < 2; s++) {
		const struct air_shader_info *info = s == B2L_MTL_VERTEX ? &desc->vertex->info :
		    desc->fragment != NULL ? &desc->fragment->info : NULL;
		for (unsigned i = 0; info != NULL && i < info->num_resources; i++) {
			const struct air_resource *r = &info->resources[i];
			if (r->kind == AIR_RESOURCE_SAMPLER && r->inline_sampler && r->index < B2L_MTL_MAX_SAMPLERS &&
			    p->bind[s].inline_samplers[r->index] == NULL) {
				p->bind[s].inline_samplers[r->index] = inline_sampler(dev, &r->sampler);
				p->bind[s].sampler_mask |= 1u << r->index;
				inline_count++;
			}
		}
	}
	pthread_mutex_unlock(&dev->lock);
	if (p->vs == NULL || (fs != NULL && p->fs == NULL) || p->blend == NULL ||
	    (num_elements != 0 && p->velems == NULL)) {
		say(why, why_size, "Panfrost refused the %s", p->vs == NULL ? "vertex shader" :
		    fs != NULL && p->fs == NULL ? "fragment shader" : p->blend == NULL ? "blend state" :
		    "vertex elements");
		obj_unref(p);
		return NULL;
	}
	static unsigned pipelines_noted;
	const unsigned pipeline_n = __atomic_add_fetch(&pipelines_noted, 1, __ATOMIC_RELAXED);
	const bool note_pipeline = pipeline_n <= 40 || pipeline_n % 100 == 0 || report->translate_ms >= 500 ||
	    report->compile_ms >= 500;
	if (note_pipeline)
	b2l_drm_detail("mtl M2: pipeline %s + %s: AIR %u ms, Panfrost %u ms; %u + %u NIR instructions, "
	    "varyings %u linked %u unmatched, %u vertex elements",
	    function_name(desc->vertex), desc->fragment != NULL ? function_name(desc->fragment) : "-",
	    report->translate_ms, report->compile_ms, report->vs_instructions, report->fs_instructions,
	    report->varyings_linked, report->varyings_unmatched, report->attributes);
	if ((vs_hit || fs_hit) && (shader_hits <= 40 || shader_hits % 100 == 0)) {
		b2l_drm_detail("mtl M4: pipeline %s + %s: %s%s%s made before for the same NIR, shared (%u shared, %u ms "
		    "saved in all)", function_name(desc->vertex), desc->fragment != NULL ? function_name(desc->fragment) : "-",
		    vs_hit ? "vertex shader" : "", vs_hit && fs_hit ? " and " : "", fs_hit ? "fragment shader" : "",
		    shader_hits, shader_saved);
	} else if (fs_ms >= 1000 || vs_ms >= 1000) {
		b2l_drm_note("mtl M4: pipeline %s + %s: Panfrost made the vertex shader in %u ms, the fragment shader in %u "
		    "ms (fragment NIR %02x%02x%02x%02x, named for the disk cache: %s); kept for the pipelines that need the "
		    "same", function_name(desc->vertex), desc->fragment != NULL ? function_name(desc->fragment) : "-", vs_ms,
		    fs_ms, fs_keyed ? fs_key[0] : 0, fs_keyed ? fs_key[1] : 0, fs_keyed ? fs_key[2] : 0,
		    fs_keyed ? fs_key[3] : 0, pkeyed ? "yes" : "no");
	}
	/* Round 148: and where the time went (patch_bi_steps.py); nothing is said of a shader the disk cache had. */
	if (fs_ms >= 300 || vs_ms >= 300) {
		char steps[256];
		const unsigned compiled = b2l_compile_steps(steps, sizeof(steps));
		if (compiled != 0) {
			b2l_drm_note("mtl M4: pipeline %s + %s: %u compiled: %s", function_name(desc->vertex),
			    desc->fragment != NULL ? function_name(desc->fragment) : "-", compiled, steps);
		}
	}
	const struct stage_bindings *bv = &p->bind[B2L_MTL_VERTEX], *bf = &p->bind[B2L_MTL_FRAGMENT];
	char text[64];
	if (note_pipeline)
	b2l_drm_detail("mtl M2: pipeline %s binds: UBOs %u + %u, SSBOs 0x%x + 0x%x, textures 0x%x + 0x%x (null 0x%x), "
	    "images 0x%x + 0x%x, samplers 0x%x + 0x%x (%u inline), vertex buffers 0x%x (zero slot %d)%s",
	    function_name(desc->vertex), bv->ubos, bf->ubos, bv->ssbo_mask, bf->ssbo_mask, bv->texture_mask,
	    bf->texture_mask, bv->null_texture_mask | bf->null_texture_mask, bv->image_mask, bf->image_mask,
	    bv->sampler_mask, bf->sampler_mask, inline_count, p->vb_mask, p->zero_slot,
	    arguments_text(bv, bf, text, sizeof(text)));
	if (pkeyed) {
		pipeline_keep(dev, pkey, p);
	}
	/* Boot 91: a pipeline of 100 ms or more, whole: the translation, this
	 * layer's passes (linking, outputs, scratch, inputs, Gallium's lowering
	 * and the NIR's hash), the wait for the device lock (a command buffer
	 * of the other thread holds it), Panfrost's state and the rest. */
	const uint64_t p_total = now_us() - p_start;
	stall_add(STALL_PIPELINE, p_total);
	static unsigned slow_noted;
	if (p_total >= 100000 && __atomic_add_fetch(&slow_noted, 1, __ATOMIC_RELAXED) <= 200) {
		b2l_drm_note("mtl M4: [%d %s] pipeline %s + %s made in %llu ms: translation %u, own passes %llu, waiting for the "
		    "device %llu, Panfrost %u ms", (int)getpid(), getprogname(), function_name(desc->vertex),
		    desc->fragment != NULL ? function_name(desc->fragment) : "-", (unsigned long long)(p_total / 1000),
		    report->translate_ms, (unsigned long long)((p_passes - p_start) / 1000 - report->translate_ms),
		    (unsigned long long)((t1 - p_passes) / 1000), report->compile_ms);
	}
	return p;
}

static void
render_pipeline_release(struct b2l_mtl_render_pipeline *p)
{
	obj_unref(p);
}

/* ---- compute pipelines (M2b) ---- */

struct b2l_mtl_compute_pipeline {
	struct obj base;
	struct b2l_mtl_device *dev;
	struct b2l_mtl_function *function;      /* held */
	void *cso;
	struct stage_bindings bind;
	struct wide_code *wide;                      /* round 172 */
	unsigned threadgroup_bytes, max_threads;
};

static void
compute_pipeline_destroy(void *self)
{
	struct b2l_mtl_compute_pipeline *p = self;
	struct pipe_context *pipe = p->dev->pipe;
	pthread_mutex_lock(&p->dev->lock);
	for (unsigned i = 0; i < B2L_MTL_MAX_SAMPLERS; i++) {
		if (p->bind.inline_samplers[i] != NULL) {
			pipe->delete_sampler_state(pipe, p->bind.inline_samplers[i]);
		}
	}
	wide_drop(p->dev, p->wide, MESA_SHADER_COMPUTE);
	if (p->cso != NULL) {
		pipe->delete_compute_state(pipe, p->cso);
	}
	pthread_mutex_unlock(&p->dev->lock);
	obj_unref(p->function);
	free(p);
}

static struct b2l_mtl_compute_pipeline *
compute_pipeline_new(struct b2l_mtl_device *dev, struct b2l_mtl_function *function,
    struct b2l_mtl_compute_report *report, char *why, size_t why_size)
{
	struct b2l_mtl_compute_report scratch;
	if (report == NULL) {
		report = &scratch;
	}
	memset(report, 0, sizeof(*report));
	if (function == NULL || function->stage != MESA_SHADER_COMPUTE) {
		say(why, why_size, "stage %d is not a kernel", function != NULL ? function->stage : -1);
		return NULL;
	}
	uint64_t t0 = now_us();
	bool translated = function_translate(dev, function);
	report->translate_ms = (uint32_t)((now_us() - t0) / 1000);
	if (!translated) {
		say(why, why_size, "%s", function->error);
		return NULL;
	}
	report->instructions = function->instructions;
	struct b2l_mtl_compute_pipeline *p = calloc(1, sizeof(*p));
	if (p == NULL) {
		say(why, why_size, "out of memory");
		return NULL;
	}
	obj_init(&p->base, compute_pipeline_destroy);
	p->dev = dev;
	p->function = obj_ref(function);
	nir_shader *nir = nir_shader_clone(NULL, function->nir);
	fold_scratch(nir, function_name(function), NULL);
	prepare_for_gallium(nir);
	stage_bindings_of(&function->info, nir, function_name(function), &p->bind);
	p->wide = wide_keep(nir, p->bind.wide_able);
	p->threadgroup_bytes = nir->info.shared_size;
	report->threadgroup_bytes = p->threadgroup_bytes;
	struct pipe_context *pipe = dev->pipe;
	pthread_mutex_lock(&dev->lock);
	for (unsigned i = 0; i < function->info.num_resources; i++) {
		const struct air_resource *r = &function->info.resources[i];
		if (r->kind == AIR_RESOURCE_SAMPLER && r->inline_sampler && r->index < B2L_MTL_MAX_SAMPLERS &&
		    p->bind.inline_samplers[r->index] == NULL) {
			p->bind.inline_samplers[r->index] = inline_sampler(dev, &r->sampler);
			p->bind.sampler_mask |= 1u << r->index;
		}
	}
	uint64_t t1 = now_us();
	struct pipe_compute_state cs;
	memset(&cs, 0, sizeof(cs));
	cs.ir_type = PIPE_SHADER_IR_NIR;
	cs.prog = nir;                          /* Panfrost compiles and frees it */
	cs.static_shared_mem = p->threadgroup_bytes;
	p->cso = pipe->create_compute_state(pipe, &cs);
	report->compile_ms = (uint32_t)((now_us() - t1) / 1000);
	if (p->cso != NULL && pipe->get_compute_state_info != NULL) {
		struct pipe_compute_state_object_info info;
		memset(&info, 0, sizeof(info));
		pipe->get_compute_state_info(pipe, p->cso, &info);
		report->max_threads = info.max_threads;
		report->simd_width = info.preferred_simd_size;
	}
	pthread_mutex_unlock(&dev->lock);
	if (p->cso == NULL) {
		say(why, why_size, "Panfrost refused the kernel");
		obj_unref(p);
		return NULL;
	}
	if (report->max_threads == 0) {
		report->max_threads = 256;
	}
	p->max_threads = report->max_threads;
	char text[64];
	b2l_drm_detail("mtl M2: compute %s: AIR %u ms, Panfrost %u ms; %u NIR instructions, %u threads at most, "
	    "SIMD %u, %u threadgroup bytes; UBOs %u, SSBOs 0x%x, textures 0x%x, images 0x%x, samplers 0x%x%s",
	    function_name(function), report->translate_ms, report->compile_ms, report->instructions,
	    report->max_threads, report->simd_width, report->threadgroup_bytes, p->bind.ubos, p->bind.ssbo_mask,
	    p->bind.texture_mask, p->bind.image_mask, p->bind.sampler_mask,
	    arguments_text(&p->bind, NULL, text, sizeof(text)));
	return p;
}

static void
compute_pipeline_release(struct b2l_mtl_compute_pipeline *p)
{
	obj_unref(p);
}

/* ---- command buffers ---- */

enum op_kind {
	OP_PASS_BEGIN,
	OP_PASS_END,
	OP_COPY_BUFFER,
	OP_FILL_BUFFER,
	OP_COPY_TEXTURE,
	OP_BUFFER_TO_TEXTURE,
	OP_TEXTURE_TO_BUFFER,
	OP_UNSUPPORTED,
	/* M2b: the render encoder */
	OP_SET_PIPELINE,
	OP_SET_BUFFER,
	OP_SET_BUFFER_OFFSET,
	OP_SET_BYTES,
	OP_SET_TEXTURE,
	OP_SET_SAMPLER,
	OP_SET_VIEWPORT,
	OP_SET_SCISSOR,
	OP_SET_RASTER,
	OP_SET_DEPTH_STENCIL,
	OP_SET_STENCIL_REF,
	OP_SET_BLEND_COLOR,
	OP_SET_VISIBILITY,              /* round 178 */
	OP_INDIRECT,                    /* round 179: how much the OP_DRAW or OP_DISPATCH after it draws */
	OP_DRAW,
	/* compute */
	OP_COMPUTE_BEGIN,
	OP_COMPUTE_END,
	OP_SET_COMPUTE_PIPELINE,
	OP_SET_THREADGROUP_MEMORY,
	OP_DISPATCH,
	/* blit, M4 */
	OP_GENERATE_MIPMAPS,
};

/* 80 bytes: every command of a picture is written here and gone through five times. What is large is kept beside it. */
struct op {
	enum op_kind kind;
	union {
		struct b2l_mtl_pass_desc *pass;         /* 968 bytes of its own, freed with the op */
		struct {
			struct b2l_mtl_buffer *from, *to;
			uint64_t from_offset, to_offset, size;
		} copy_buffer;
		struct {
			struct b2l_mtl_buffer *buffer;
			uint64_t offset, length;
			uint8_t value;
		} fill;
		struct {
			struct b2l_mtl_texture *from, *to;
			uint32_t from_slice, from_level, to_slice, to_level, to_x, to_y, to_z;
			struct b2l_mtl_region region;
		} copy_texture;
		struct {
			struct b2l_mtl_buffer *buffer;
			struct b2l_mtl_texture *texture;
			uint64_t offset, bytes_per_row, bytes_per_image;
			struct b2l_mtl_region region;
			uint32_t slice, level;
		} buffer_texture;
		const char *what;
		struct b2l_mtl_render_pipeline *pipeline;
		struct {
			uint32_t stage, index;
			struct b2l_mtl_buffer *buffer;
			uint64_t offset;
			uint8_t *bytes;                 /* OP_SET_BYTES: a copy, freed with the op */
			uint32_t length;
		} bind;
		struct {
			uint32_t stage, index;
			struct b2l_mtl_texture *texture;
			struct b2l_mtl_sampler *sampler;
		} resource;
		struct b2l_mtl_viewport viewport;
		struct {
			uint32_t x, y, width, height;
		} scissor;
		struct {
			uint32_t which, value;
		} raster;
		struct b2l_mtl_depth_stencil *dsa;
		struct {
			uint32_t front, back;
		} stencil_ref;
		float blend_color[4];
		struct {
			struct b2l_mtl_buffer *buffer;
			uint64_t offset;
			uint32_t mode;
		} visibility;
		struct b2l_mtl_draw draw;
		struct {
			struct b2l_mtl_buffer *buffer;
			uint64_t offset;
		} indirect;
		struct b2l_mtl_compute_pipeline *compute;
		struct {
			uint32_t index, length;
		} threadgroup;
		struct {
			uint32_t groups[3], threads[3];
		} dispatch;
	} u;
};

struct b2l_mtl_cmdbuf {
	struct obj base;
	struct b2l_mtl_device *dev;
	struct util_dynarray ops;
	struct util_dynarray surfaces;  /* pipe_surface *, while executing */
	int once;                       /* round 144, surfaces_once: 0 not asked yet, 1 yes, -1 no */
	size_t fresh;                   /* round 179, pass_fresh: bytes of new memory its textures were given */
	bool executed;
};

static void
op_unref(struct op *op)
{
	switch (op->kind) {
	case OP_PASS_BEGIN:
		for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
			obj_unref(op->u.pass->color[i].texture);
			obj_unref(op->u.pass->color[i].resolve);
		}
		obj_unref(op->u.pass->depth.texture);
		obj_unref(op->u.pass->depth.resolve);
		obj_unref(op->u.pass->stencil.texture);
		obj_unref(op->u.pass->stencil.resolve);
		free(op->u.pass);
		break;
	case OP_COPY_BUFFER:
		obj_unref(op->u.copy_buffer.from);
		obj_unref(op->u.copy_buffer.to);
		break;
	case OP_FILL_BUFFER:
		obj_unref(op->u.fill.buffer);
		break;
	case OP_COPY_TEXTURE:
		obj_unref(op->u.copy_texture.from);
		obj_unref(op->u.copy_texture.to);
		break;
	case OP_BUFFER_TO_TEXTURE:
	case OP_TEXTURE_TO_BUFFER:
		obj_unref(op->u.buffer_texture.buffer);
		obj_unref(op->u.buffer_texture.texture);
		break;
	case OP_SET_PIPELINE:
		obj_unref(op->u.pipeline);
		break;
	case OP_SET_BUFFER:
		obj_unref(op->u.bind.buffer);
		break;
	case OP_SET_BYTES:
		free(op->u.bind.bytes);
		break;
	case OP_SET_TEXTURE:
	case OP_GENERATE_MIPMAPS:
		obj_unref(op->u.resource.texture);
		break;
	case OP_SET_SAMPLER:
		obj_unref(op->u.resource.sampler);
		break;
	case OP_SET_DEPTH_STENCIL:
		obj_unref(op->u.dsa);
		break;
	case OP_DRAW:
		obj_unref(op->u.draw.index_buffer);
		break;
	case OP_SET_VISIBILITY:
		obj_unref(op->u.visibility.buffer);
		break;
	case OP_INDIRECT:
		obj_unref(op->u.indirect.buffer);
		break;
	case OP_SET_COMPUTE_PIPELINE:
		obj_unref(op->u.compute);
		break;
	default:
		break;
	}
}

static void
cmdbuf_destroy(void *self)
{
	struct b2l_mtl_cmdbuf *cb = self;
	util_dynarray_foreach(&cb->ops, struct op, op) {
		op_unref(op);
	}
	util_dynarray_fini(&cb->ops);
	util_dynarray_fini(&cb->surfaces);
	free(cb);
}

static struct b2l_mtl_cmdbuf *
cmdbuf_new(struct b2l_mtl_device *dev)
{
	struct b2l_mtl_cmdbuf *cb = calloc(1, sizeof(*cb));
	if (cb == NULL) {
		return NULL;
	}
	obj_init(&cb->base, cmdbuf_destroy);
	cb->dev = dev;
	util_dynarray_init(&cb->ops, NULL);
	util_dynarray_init(&cb->surfaces, NULL);
	return cb;
}

static struct op *
cmdbuf_push(struct b2l_mtl_cmdbuf *cb, enum op_kind kind)
{
	if (cb == NULL || cb->executed) {
		return NULL;
	}
	struct op *op = util_dynarray_grow(&cb->ops, struct op, 1);
	if (op != NULL) {
		memset(op, 0, sizeof(*op));
		op->kind = kind;
	}
	return op;
}

static void
cmdbuf_pass_begin(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_pass_desc *desc)
{
	struct b2l_mtl_pass_desc *pass = malloc(sizeof(*pass));
	struct op *op = pass != NULL ? cmdbuf_push(cb, OP_PASS_BEGIN) : NULL;
	if (op == NULL) {
		free(pass);             /* its draws say that they are outside a pass */
		return;
	}
	*pass = *desc;
	op->u.pass = pass;
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		obj_ref(pass->color[i].texture);
		obj_ref(pass->color[i].resolve);
	}
	obj_ref(pass->depth.texture);
	obj_ref(pass->depth.resolve);
	obj_ref(pass->stencil.texture);
	obj_ref(pass->stencil.resolve);
}

static void
cmdbuf_pass_end(struct b2l_mtl_cmdbuf *cb)
{
	cmdbuf_push(cb, OP_PASS_END);
}

static void
cmdbuf_copy_buffer(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_buffer *from, uint64_t from_offset,
    struct b2l_mtl_buffer *to, uint64_t to_offset, uint64_t size)
{
	struct op *op = cmdbuf_push(cb, OP_COPY_BUFFER);
	if (op == NULL) {
		return;
	}
	op->u.copy_buffer.from = obj_ref(from);
	op->u.copy_buffer.to = obj_ref(to);
	op->u.copy_buffer.from_offset = from_offset;
	op->u.copy_buffer.to_offset = to_offset;
	op->u.copy_buffer.size = size;
}

static void
cmdbuf_fill_buffer(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_buffer *buffer, uint64_t offset, uint64_t length,
    uint8_t value)
{
	struct op *op = cmdbuf_push(cb, OP_FILL_BUFFER);
	if (op == NULL) {
		return;
	}
	op->u.fill.buffer = obj_ref(buffer);
	op->u.fill.offset = offset;
	op->u.fill.length = length;
	op->u.fill.value = value;
}

static void
cmdbuf_copy_texture(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_texture *from, uint32_t from_slice,
    uint32_t from_level, const struct b2l_mtl_region *from_region, struct b2l_mtl_texture *to, uint32_t to_slice,
    uint32_t to_level, uint32_t to_x, uint32_t to_y, uint32_t to_z)
{
	struct op *op = cmdbuf_push(cb, OP_COPY_TEXTURE);
	if (op == NULL) {
		return;
	}
	op->u.copy_texture.from = obj_ref(from);
	op->u.copy_texture.to = obj_ref(to);
	op->u.copy_texture.from_slice = from_slice;
	op->u.copy_texture.from_level = from_level;
	op->u.copy_texture.region = *from_region;
	op->u.copy_texture.to_slice = to_slice;
	op->u.copy_texture.to_level = to_level;
	op->u.copy_texture.to_x = to_x;
	op->u.copy_texture.to_y = to_y;
	op->u.copy_texture.to_z = to_z;
}

static void
cmdbuf_buffer_texture(struct b2l_mtl_cmdbuf *cb, enum op_kind kind, struct b2l_mtl_buffer *buffer,
    uint64_t offset, uint64_t bytes_per_row, uint64_t bytes_per_image, const struct b2l_mtl_region *region,
    struct b2l_mtl_texture *texture, uint32_t slice, uint32_t level)
{
	struct op *op = cmdbuf_push(cb, kind);
	if (op == NULL) {
		return;
	}
	op->u.buffer_texture.buffer = obj_ref(buffer);
	op->u.buffer_texture.texture = obj_ref(texture);
	op->u.buffer_texture.offset = offset;
	op->u.buffer_texture.bytes_per_row = bytes_per_row;
	op->u.buffer_texture.bytes_per_image = bytes_per_image;
	op->u.buffer_texture.region = *region;
	op->u.buffer_texture.slice = slice;
	op->u.buffer_texture.level = level;
}

static void
cmdbuf_copy_buffer_to_texture(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_buffer *from, uint64_t offset,
    uint64_t bytes_per_row, uint64_t bytes_per_image, const struct b2l_mtl_region *region,
    struct b2l_mtl_texture *to, uint32_t slice, uint32_t level)
{
	cmdbuf_buffer_texture(cb, OP_BUFFER_TO_TEXTURE, from, offset, bytes_per_row, bytes_per_image, region, to, slice,
	    level);
}

static void
cmdbuf_copy_texture_to_buffer(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_texture *from, uint32_t slice,
    uint32_t level, const struct b2l_mtl_region *region, struct b2l_mtl_buffer *to, uint64_t offset,
    uint64_t bytes_per_row, uint64_t bytes_per_image)
{
	cmdbuf_buffer_texture(cb, OP_TEXTURE_TO_BUFFER, to, offset, bytes_per_row, bytes_per_image, region, from, slice,
	    level);
}

/* M4 (boot 82): Core Animation's one command buffer error was
 * generateMipmapsForTexture:. */
static void
cmdbuf_generate_mipmaps(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_texture *texture)
{
	struct op *op = cmdbuf_push(cb, OP_GENERATE_MIPMAPS);
	if (op != NULL) {
		op->u.resource.texture = obj_ref(texture);
	}
}

static void
cmdbuf_unsupported(struct b2l_mtl_cmdbuf *cb, const char *what)
{
	struct op *op = cmdbuf_push(cb, OP_UNSUPPORTED);
	if (op != NULL) {
		op->u.what = what;
	}
}

/* ---- the render encoder's commands (M2b) ---- */

static void
cmdbuf_set_pipeline(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_render_pipeline *pipeline)
{
	struct op *op = cmdbuf_push(cb, OP_SET_PIPELINE);
	if (op != NULL) {
		op->u.pipeline = obj_ref(pipeline);
	}
}

static void
cmdbuf_set_buffer(struct b2l_mtl_cmdbuf *cb, uint32_t stage, uint32_t index, struct b2l_mtl_buffer *buffer,
    uint64_t offset)
{
	struct op *op = cmdbuf_push(cb, OP_SET_BUFFER);
	if (op != NULL) {
		op->u.bind.stage = stage;
		op->u.bind.index = index;
		op->u.bind.buffer = obj_ref(buffer);
		op->u.bind.offset = offset;
	}
}

static void
cmdbuf_set_buffer_offset(struct b2l_mtl_cmdbuf *cb, uint32_t stage, uint32_t index, uint64_t offset)
{
	struct op *op = cmdbuf_push(cb, OP_SET_BUFFER_OFFSET);
	if (op != NULL) {
		op->u.bind.stage = stage;
		op->u.bind.index = index;
		op->u.bind.offset = offset;
	}
}

/* setVertexBytes / setFragmentBytes: copied now (Metal allows 4 KB). */
static void
cmdbuf_set_bytes(struct b2l_mtl_cmdbuf *cb, uint32_t stage, uint32_t index, const void *bytes, uint64_t length)
{
	if (bytes == NULL || length == 0 || length > 65536) {
		cmdbuf_unsupported(cb, "setBytes: no bytes, or more than 64 KB");
		return;
	}
	uint8_t *copy = malloc((size_t)length);
	if (copy == NULL) {
		cmdbuf_unsupported(cb, "setBytes: out of memory");
		return;
	}
	memcpy(copy, bytes, (size_t)length);
	struct op *op = cmdbuf_push(cb, OP_SET_BYTES);
	if (op == NULL) {
		free(copy);
		return;
	}
	op->u.bind.stage = stage;
	op->u.bind.index = index;
	op->u.bind.bytes = copy;
	op->u.bind.length = (uint32_t)length;
}

static void
cmdbuf_set_texture(struct b2l_mtl_cmdbuf *cb, uint32_t stage, uint32_t index, struct b2l_mtl_texture *texture)
{
	struct op *op = cmdbuf_push(cb, OP_SET_TEXTURE);
	if (op != NULL) {
		op->u.resource.stage = stage;
		op->u.resource.index = index;
		op->u.resource.texture = obj_ref(texture);
	}
}

static void
cmdbuf_set_sampler(struct b2l_mtl_cmdbuf *cb, uint32_t stage, uint32_t index, struct b2l_mtl_sampler *sampler)
{
	struct op *op = cmdbuf_push(cb, OP_SET_SAMPLER);
	if (op != NULL) {
		op->u.resource.stage = stage;
		op->u.resource.index = index;
		op->u.resource.sampler = obj_ref(sampler);
	}
}

static void
cmdbuf_set_viewport(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_viewport *viewport)
{
	struct op *op = cmdbuf_push(cb, OP_SET_VIEWPORT);
	if (op != NULL) {
		op->u.viewport = *viewport;
	}
}

static void
cmdbuf_set_scissor(struct b2l_mtl_cmdbuf *cb, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
	struct op *op = cmdbuf_push(cb, OP_SET_SCISSOR);
	if (op != NULL) {
		op->u.scissor.x = x;
		op->u.scissor.y = y;
		op->u.scissor.width = width;
		op->u.scissor.height = height;
	}
}

static void
cmdbuf_set_raster(struct b2l_mtl_cmdbuf *cb, uint32_t which, uint32_t value)
{
	struct op *op = cmdbuf_push(cb, OP_SET_RASTER);
	if (op != NULL) {
		op->u.raster.which = which;
		op->u.raster.value = value;
	}
}

static void
cmdbuf_set_depth_stencil(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_depth_stencil *state)
{
	struct op *op = cmdbuf_push(cb, OP_SET_DEPTH_STENCIL);
	if (op != NULL) {
		op->u.dsa = obj_ref(state);
	}
}

static void
cmdbuf_set_stencil_ref(struct b2l_mtl_cmdbuf *cb, uint32_t front, uint32_t back)
{
	struct op *op = cmdbuf_push(cb, OP_SET_STENCIL_REF);
	if (op != NULL) {
		op->u.stencil_ref.front = front;
		op->u.stencil_ref.back = back;
	}
}

static void
cmdbuf_set_blend_color(struct b2l_mtl_cmdbuf *cb, const float rgba[4])
{
	struct op *op = cmdbuf_push(cb, OP_SET_BLEND_COLOR);
	if (op != NULL) {
		memcpy(op->u.blend_color, rgba, sizeof(op->u.blend_color));
	}
}

/* b2l_mtl.h, version 17 */
static void
cmdbuf_set_visibility(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_buffer *buffer, uint32_t mode, uint64_t offset)
{
	struct op *op = cmdbuf_push(cb, OP_SET_VISIBILITY);
	if (op != NULL) {
		op->u.visibility.buffer = obj_ref(buffer);
		op->u.visibility.mode = mode;
		op->u.visibility.offset = offset;
	}
}

static void
cmdbuf_draw(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_draw *draw)
{
	struct op *op = cmdbuf_push(cb, OP_DRAW);
	if (op != NULL) {
		op->u.draw = *draw;
		obj_ref(draw->index_buffer);
	}
}

static void
cmdbuf_indirect(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_buffer *buffer, uint64_t offset)
{
	struct op *op = cmdbuf_push(cb, OP_INDIRECT);
	if (op != NULL) {
		op->u.indirect.buffer = obj_ref(buffer);
		op->u.indirect.offset = offset;
	}
}

static void
cmdbuf_compute_begin(struct b2l_mtl_cmdbuf *cb)
{
	cmdbuf_push(cb, OP_COMPUTE_BEGIN);
}

static void
cmdbuf_compute_end(struct b2l_mtl_cmdbuf *cb)
{
	cmdbuf_push(cb, OP_COMPUTE_END);
}

static void
cmdbuf_set_compute_pipeline(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_compute_pipeline *pipeline)
{
	struct op *op = cmdbuf_push(cb, OP_SET_COMPUTE_PIPELINE);
	if (op != NULL) {
		op->u.compute = obj_ref(pipeline);
	}
}

static void
cmdbuf_set_threadgroup_memory(struct b2l_mtl_cmdbuf *cb, uint32_t index, uint32_t length)
{
	struct op *op = cmdbuf_push(cb, OP_SET_THREADGROUP_MEMORY);
	if (op != NULL) {
		op->u.threadgroup.index = index;
		op->u.threadgroup.length = length;
	}
}

static void
cmdbuf_dispatch(struct b2l_mtl_cmdbuf *cb, const uint32_t threadgroups[3], const uint32_t threads_per_threadgroup[3])
{
	struct op *op = cmdbuf_push(cb, OP_DISPATCH);
	if (op != NULL) {
		memcpy(op->u.dispatch.groups, threadgroups, sizeof(op->u.dispatch.groups));
		memcpy(op->u.dispatch.threads, threads_per_threadgroup, sizeof(op->u.dispatch.threads));
	}
}

/* ---- executing an encoder ---- */

struct bound {
	struct b2l_mtl_buffer *buffer;          /* or ... */
	uint64_t offset;
	const uint8_t *bytes;                   /* ... setBytes's copy */
	uint32_t length;
};

/* The encoder's state while a command buffer runs; afresh at each pass.
 * Pointers only: the ops hold the references. */
struct encoder_state {
	bool in_pass;
	unsigned width, height, samples;
	struct b2l_mtl_render_pipeline *pipeline;
	struct bound buffers[B2L_MTL_STAGES][B2L_MTL_MAX_BUFFERS];
	struct b2l_mtl_texture *textures[B2L_MTL_STAGES][B2L_MTL_MAX_TEXTURES];
	struct b2l_mtl_sampler *samplers[B2L_MTL_STAGES][B2L_MTL_MAX_SAMPLERS];
	bool in_compute;
	struct b2l_mtl_compute_pipeline *compute;
	uint32_t threadgroup[B2L_MTL_MAX_BUFFERS];      /* setThreadgroupMemoryLength */
	struct b2l_mtl_viewport viewport;
	struct pipe_scissor_state scissor;
	uint32_t cull, winding, fill, depth_clip;
	float depth_bias[3];                            /* units, slope scale, clamp */
	struct b2l_mtl_depth_stencil *dsa;
	struct pipe_stencil_ref stencil_ref;
	struct pipe_blend_color blend_color;
	unsigned draws;
	uint32_t instance;                              /* round 179: the draw's first, which bind_arguments() chooses by */
};

/* Metal's defaults for a new render encoder. */
static void
encoder_reset(struct encoder_state *st, unsigned width, unsigned height, unsigned samples)
{
	unsigned draws = st->draws;
	memset(st, 0, sizeof(*st));
	st->draws = draws;
	st->in_pass = true;
	st->width = width;
	st->height = height;
	st->samples = samples;
	st->viewport.width = width;
	st->viewport.height = height;
	st->viewport.zfar = 1.0;
	st->scissor.maxx = width;
	st->scissor.maxy = height;
}

/* Round 130: the texture's swizzle (b2l_mtl.h) over what the format itself gives for each channel. */
static void
swizzle_apply(struct pipe_sampler_view *templ, uint32_t swizzle)
{
	swizzle = b2l_mtl_swizzle_over(0, swizzle);
	if (swizzle == B2L_MTL_SWIZZLE_IDENTITY) {
		return;
	}
	const unsigned char from[4] = { templ->swizzle_r, templ->swizzle_g, templ->swizzle_b, templ->swizzle_a };
	unsigned char to[4];
	for (unsigned c = 0; c < 4; c++) {
		unsigned v = swizzle >> (8 * c) & 0xff;
		to[c] = v == 0 ? PIPE_SWIZZLE_0 : v == 1 ? PIPE_SWIZZLE_1 : from[v - 2];
	}
	templ->swizzle_r = to[0];
	templ->swizzle_g = to[1];
	templ->swizzle_b = to[2];
	templ->swizzle_a = to[3];
}

static struct pipe_sampler_view *
texture_view(struct b2l_mtl_device *dev, struct b2l_mtl_texture *t)
{
	if (t->view == NULL) {
		struct pipe_sampler_view templ;
		/* a shader reads the stencil itself (texture2d<uint>), not the depth it is kept with */
		u_sampler_view_default_template(&templ, t->res, t->stencil8 ? PIPE_FORMAT_X24S8_UINT : t->format);
		swizzle_apply(&templ, t->desc.swizzle);
		templ.target = t->target;
		templ.u.tex.first_level = t->first_level;
		templ.u.tex.last_level = t->first_level + t->levels - 1;
		if (t->res->target != PIPE_TEXTURE_3D) {
			templ.u.tex.first_layer = t->first_layer;
			templ.u.tex.last_layer = t->first_layer + t->layers - 1;
		}
		t->view = dev->pipe->create_sampler_view(dev->pipe, t->res, &templ);
	}
	return t->view;
}

static void *
rasterizer(struct b2l_mtl_device *dev, const struct encoder_state *st, const struct b2l_mtl_render_pipeline *p)
{
	unsigned key = (st->cull & 3) | (st->winding & 1) << 2 | (st->fill & 1) << 3 | (st->depth_clip & 1) << 4 |
	    (st->samples > 1 ? 1u : 0u) << 5 | (p->point_size ? 1u : 0u) << 6 | (p->desc.rasterization ? 0u : 1u) << 7 |
	    p->clip_planes << 8;
	/* Round 122: the map draws its roads just above the ground with a depth
	 * bias. Few values in all, and any of them gets a state of its own. */
	const bool bias = st->depth_bias[0] != 0.0f || st->depth_bias[1] != 0.0f;
	struct biased_rasterizer *slot = NULL;
	if (!bias && dev->rasterizers[key] != NULL) {
		return dev->rasterizers[key];
	}
	for (unsigned i = 0; bias && i < ARRAY_SIZE(dev->biased); i++) {
		if (dev->biased[i].cso != NULL && dev->biased[i].key == key &&
		    memcmp(dev->biased[i].bias, st->depth_bias, sizeof(st->depth_bias)) == 0) {
			return dev->biased[i].cso;
		}
	}
	struct pipe_rasterizer_state r;
	memset(&r, 0, sizeof(r));
	r.cull_face = (st->cull & 3) == 1 ? PIPE_FACE_FRONT : (st->cull & 3) == 2 ? PIPE_FACE_BACK : PIPE_FACE_NONE;
	/* MTLWindingClockwise is 0. Boot 70 measured it: with front_ccw set for
	 * clockwise, culling back faces dropped a clockwise triangle and culling
	 * front faces kept it, so with this negative-y viewport Panfrost sees
	 * Metal's clockwise as Gallium's clockwise. */
	r.front_ccw = (st->winding & 1) != 0;
	r.fill_front = r.fill_back = (st->fill & 1) ? PIPE_POLYGON_MODE_LINE : PIPE_POLYGON_MODE_FILL;
	r.scissor = 1;                          /* Metal's scissor is always on */
	r.half_pixel_center = 1;
	r.bottom_edge_rule = 0;                 /* top-left rule, y down */
	r.flatshade_first = 1;                  /* Metal's provoking vertex is the first */
	r.clip_halfz = 1;                       /* NDC depth 0 to 1 */
	r.depth_clip_near = r.depth_clip_far = (st->depth_clip & 1) == 0;
	r.depth_clamp = (st->depth_clip & 1) != 0;
	r.multisample = st->samples > 1;
	r.point_quad_rasterization = 1;
	r.sprite_coord_mode = PIPE_SPRITE_COORD_UPPER_LEFT;
	r.point_size_per_vertex = p->point_size;
	r.point_size = 1.0f;
	r.line_width = 1.0f;
	r.rasterizer_discard = !p->desc.rasterization;
	r.clip_plane_enable = BITFIELD_MASK(p->clip_planes);
	if (!bias) {
		dev->rasterizers[key] = dev->pipe->create_rasterizer_state(dev->pipe, &r);
		return dev->rasterizers[key];
	}
	r.offset_tri = r.offset_line = r.offset_point = 1;
	r.offset_units = st->depth_bias[0];
	r.offset_scale = st->depth_bias[1];
	r.offset_clamp = st->depth_bias[2];
	void *cso = dev->pipe->create_rasterizer_state(dev->pipe, &r);
	slot = &dev->biased[dev->biased_next++ % ARRAY_SIZE(dev->biased)];
	if (slot->cso != NULL) {
		/* the context may still have it (unbind_all only forgets): another first */
		dev->pipe->bind_rasterizer_state(dev->pipe, cso);
		dev->bound.rast = cso;
		dev->pipe->delete_rasterizer_state(dev->pipe, slot->cso);
	}
	slot->key = key;
	memcpy(slot->bias, st->depth_bias, sizeof(slot->bias));
	slot->cso = cso;
	return cso;
}

/* MTLViewport to Gallium's: NDC +y is up in Metal and row 0 is the top, so
 * the y scale is negative; depth 0 to 1 goes to znear..zfar. */
static void
viewport_state(const struct b2l_mtl_viewport *v, struct pipe_viewport_state *out)
{
	memset(out, 0, sizeof(*out));
	out->scale[0] = (float)(v->width * 0.5);
	out->scale[1] = (float)(-v->height * 0.5);
	out->scale[2] = (float)(v->zfar - v->znear);
	out->translate[0] = (float)(v->x + v->width * 0.5);
	out->translate[1] = (float)(v->y + v->height * 0.5);
	out->translate[2] = (float)v->znear;
	out->swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
	out->swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
	out->swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
	out->swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
}

/* The vertex buffers the pipeline's elements read, at Metal's indices. */
static void
bind_vertex(struct b2l_mtl_device *dev, const struct encoder_state *st, const struct b2l_mtl_render_pipeline *p)
{
	struct pipe_context *pipe = dev->pipe;
	struct bound_cache *bc = &dev->bound;
	void *velems = p->velems != NULL ? p->velems : dev->default_velems;
	if (bc->velems != velems) {
		pipe->bind_vertex_elements_state(pipe, velems);
		bc->velems = velems;
		dev->state_set++;
	} else {
		dev->state_skipped++;
	}
	uint32_t mask = p->velems != NULL ? p->vb_mask : 1u;
	unsigned count = MIN2(p->velems != NULL ? p->vb_count : 1, B2L_MTL_MAX_BUFFERS);
	/* M4: what each slot would read; nothing is set when it is what the
	 * context already reads (the same buffer and offset, or the same bytes). */
	struct bound_cbuf want[B2L_MTL_MAX_BUFFERS];
	memset(want, 0, sizeof(want));
	for (unsigned i = 0; i < count; i++) {
		if ((mask & (1u << i)) == 0) {
			continue;
		}
		const struct bound *b = &st->buffers[B2L_MTL_VERTEX][i];
		want[i].set = true;
		if (p->velems != NULL && p->zero_slot == (int)i) {
			want[i].res = dev->zero_buffer;
		} else if (b->bytes != NULL) {
			want[i].bytes = b->bytes;
			want[i].length = b->length;
		} else if (b->buffer != NULL && b->offset < b->buffer->length && b->buffer->res != NULL) {
			want[i].res = b->buffer->res;
			want[i].offset = (unsigned)b->offset;
		} else {
			want[i].res = dev->zero_buffer;
		}
	}
	bool same = bc->have_vb && bc->vb_count == count;
	for (unsigned i = 0; same && i < count; i++) {
		const struct bound_cbuf *k = &bc->vb[i], *w = &want[i];
		same = k->set == w->set && k->res == w->res && k->offset == w->offset && k->length == w->length &&
		    (k->bytes == NULL) == (w->bytes == NULL) &&
		    (w->bytes == NULL || k->bytes == w->bytes || memcmp(k->bytes, w->bytes, w->length) == 0);
	}
	if (same) {
		dev->state_skipped++;
		return;
	}
	memcpy(bc->vb, want, sizeof(want));
	bc->vb_count = count;
	bc->have_vb = true;
	dev->state_set++;
	struct pipe_vertex_buffer vb[B2L_MTL_MAX_BUFFERS];
	memset(vb, 0, sizeof(vb));
	for (unsigned i = 0; i < count && i < B2L_MTL_MAX_BUFFERS; i++) {
		if ((mask & (1u << i)) == 0) {
			continue;
		}
		const struct bound *b = &st->buffers[B2L_MTL_VERTEX][i];
		if (p->velems != NULL && p->zero_slot == (int)i) {
			/* the attributes the descriptor does not describe read zero,
			 * whatever the encoder bound at this index for the shader */
			pipe_resource_reference(&vb[i].buffer.resource, dev->zero_buffer);
		} else if (b->bytes != NULL) {
			u_upload_data(pipe->stream_uploader, 0, b->length, 16, b->bytes, &vb[i].buffer_offset,
			    &vb[i].buffer.resource);
		} else if (b->buffer != NULL && b->offset < b->buffer->length && b->buffer->res != NULL) {
			pipe_resource_reference(&vb[i].buffer.resource, b->buffer->res);
			vb[i].buffer_offset = (unsigned)b->offset;
		} else {
			pipe_resource_reference(&vb[i].buffer.resource, dev->zero_buffer);
		}
	}
	/* the driver takes these references (p_context.h, set_vertex_buffers) */
	pipe->set_vertex_buffers(pipe, count, vb);
}

/*
 * Round 122 (boot 121): why every widget was black.
 *
 * Metal on Apple's GPUs lets a constant buffer begin at any multiple of 4. The
 * Mali-G76's descriptor has no room for the low 4 bits of the address, and
 * Panfrost drops them: at byte 1836 the shader read from byte 1824 on. The
 * values Panfrost itself pushes (fixed offsets, the first few) came from the
 * right place, so a shader saw part of its data right. Core Animation packs its
 * data by 16 and never met it. RenderBox, which draws the widgets, packs by 4.
 *
 * Such a binding gets a copy that begins at a multiple of 16: of just the bytes
 * the shader reads where they are fixed, else of a window of 128 KB shared by
 * the command buffer's other bindings with the same low bits.
 */
#define UNALIGNED_WINDOW (128u << 10)
#define UNALIGNED_FIXED 4096u

static void
unaligned_forget(struct b2l_mtl_device *dev)
{
	for (unsigned i = 0; i < dev->unaligned_count; i++) {
		pipe_resource_reference(&dev->unaligned[i].res, NULL);
	}
	memset(dev->unaligned, 0, sizeof(dev->unaligned));
	dev->unaligned_count = 0;
}

/* After a command that writes a buffer on the GPU: the copies may be old. */
static void
gpu_wrote_buffer(struct b2l_mtl_device *dev)
{
	dev->gpu_wrote = dev->gpu_wrote_since = true;
	unaligned_forget(dev);
	for (unsigned s = 0; s < B2L_MTL_STAGES; s++) {
		for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
			dev->bound.cbuf[s][i].set = false;
		}
	}
}

/* Round 179: and which, for what cannot wait at every draw for any of them (an index buffer, which exec_draw reads). */
static void
gpu_wrote_these(struct b2l_mtl_device *dev, const struct bound *buffers, uint32_t which)
{
	u_foreach_bit(i, which) {
		if (buffers[i].buffer != NULL) {
			buffers[i].buffer->gpu_wrote = dev->settled + 1;
		}
	}
}

/* `c`, set for `b` at an offset that is not a multiple of 16, on a copy; the
 * caller gives back c->buffer's reference. False: no memory, c is as it was. */
static bool
constant_unaligned(struct b2l_mtl_device *dev, const struct b2l_mtl_buffer *b, uint64_t offset, uint32_t fixed,
    struct pipe_constant_buffer *c)
{
	struct u_upload_mgr *upload = dev->pipe->stream_uploader;
	if (dev->gpu_wrote_since) {
		settle(dev);
	}
	const uint8_t *from = dev->gpu_wrote && b->map != NULL ? b->map : buffer_cpu(b);
	if (from == NULL) {
		return false;
	}
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 2) {
		b2l_drm_detail("mtl: a constant buffer begins at byte %llu, not a multiple of 16: copied (%u bytes read)",
		    (unsigned long long)offset, fixed);
	}
	struct pipe_resource *res = NULL;
	unsigned at = 0;
	if (fixed != 0 && fixed <= UNALIGNED_FIXED) {
		const unsigned size = (unsigned)MIN2(b->length - offset, fixed);
		u_upload_data(upload, 0, size, 16, from + offset, &at, &res);
		if (res == NULL) {
			return false;
		}
		c->buffer = res;
		c->buffer_offset = at;
		c->buffer_size = size;
		return true;
	}
	const uint64_t low = offset & 15, window = (offset - low) / 65536 * 65536, start = window + low;
	struct unaligned_copy *u = NULL;
	for (unsigned i = 0; i < dev->unaligned_count && u == NULL; i++) {
		if (dev->unaligned[i].buffer == b && dev->unaligned[i].start == start) {
			u = &dev->unaligned[i];
		}
	}
	if (u == NULL) {
		u_upload_data(upload, 0, (unsigned)MIN2(b->length - start, UNALIGNED_WINDOW), 16, from + start, &at, &res);
		if (res == NULL) {
			return false;
		}
		if (dev->unaligned_count == ARRAY_SIZE(dev->unaligned)) {
			unaligned_forget(dev);
		}
		u = &dev->unaligned[dev->unaligned_count++];
		u->buffer = b;
		u->start = start;
		u->res = res;           /* the upload's reference */
		u->at = at;
	}
	c->buffer = NULL;
	pipe_resource_reference(&c->buffer, u->res);
	c->buffer_offset = u->at + (unsigned)(offset - start);
	c->buffer_size = (unsigned)MIN2(b->length - offset, 65536);
	return true;
}

/*
 * Round 128: `c` has fewer bytes than the `fixed` ones the shader reads of it
 * at fixed places. On Apple's GPUs such a read gets whatever follows. This
 * GPU is told each constant buffer's size, and a read past it may be what
 * ends a fragment job with 0x5a, "address out of range" (the widgets'
 * RenderBox shader in boot 128; not proven, hence the log line). The shader
 * gets a copy with zeros after the bytes there are. The caller gives back
 * c->buffer's reference. False: no memory, c is as it was.
 */
static bool
constant_short(struct b2l_mtl_device *dev, const struct bound *bb, uint32_t fixed, struct pipe_constant_buffer *c,
    unsigned stage, unsigned slot)
{
	const unsigned have = c->buffer_size;
	const uint8_t *from = NULL;
	if (c->user_buffer != NULL) {
		from = c->user_buffer;
	} else if (c->buffer != dev->zero_buffer) {
		if (dev->gpu_wrote_since) {
			settle(dev);
		}
		const uint8_t *base = dev->gpu_wrote && bb->buffer->map != NULL ? bb->buffer->map : buffer_cpu(bb->buffer);
		if (base == NULL) {
			return false;
		}
		from = base + bb->offset;
	}
	struct pipe_resource *res = NULL;
	unsigned at = 0;
	void *to = NULL;
	u_upload_alloc(dev->pipe->stream_uploader, 0, fixed, 16, &at, &res, &to);
	if (res == NULL || to == NULL) {
		pipe_resource_reference(&res, NULL);
		return false;
	}
	const unsigned kept = from != NULL ? have : 0;
	if (kept != 0) {
		memcpy(to, from, kept);
	}
	memset((uint8_t *)to + kept, 0, fixed - kept);
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 12) {
		b2l_drm_note("mtl: constant buffer %u of stage %u has %u bytes and the shader reads %u: zeros after them", slot,
		    stage, have, fixed);
	}
	c->user_buffer = NULL;
	c->buffer = res;
	c->buffer_offset = at;
	c->buffer_size = fixed;
	return true;
}

/* One stage's buffers, textures and samplers; a zero stand-in for what the
 * shader reads and the encoder did not bind. */
static void
bind_stage_as_is(struct b2l_mtl_device *dev, const struct encoder_state *st, enum pipe_shader_type shader, unsigned s,
    const struct stage_bindings *b)
{
	struct pipe_context *pipe = dev->pipe;
	for (unsigned i = 0; i < b->ubos; i++) {
		const struct bound *bb = &st->buffers[s][b->ubo_slot[i]];      /* round 128: compact_ubos */
		struct pipe_constant_buffer c;
		memset(&c, 0, sizeof(c));
		if (bb->bytes != NULL) {
			c.user_buffer = bb->bytes;
			c.buffer_size = bb->length;
		} else if (bb->buffer != NULL && bb->offset < bb->buffer->length && bb->buffer->res != NULL) {
			c.buffer = bb->buffer->res;
			c.buffer_offset = (unsigned)bb->offset;
			c.buffer_size = (unsigned)MIN2(bb->buffer->length - bb->offset, 65536);
		} else {
			c.buffer = dev->zero_buffer;
			c.buffer_size = ZERO_BYTES;
		}
		/* M4: within one command buffer the same buffer and offset hold the
		 * same data (the CPU wrote it before the commit), and bytes are
		 * compared */
		struct bound_cbuf *k = &dev->bound.cbuf[s][i];
		const uint32_t fixed = b->ubo_bytes[i];
		/* (round 128: a binding bound whole does for a shader that reads no
		 * further than it goes; one that does gets its zeros, constant_short) */
		if (k->set && (k->copied == 0 ? fixed <= c.buffer_size : fixed != 0 && fixed <= k->copied) &&
		    (c.user_buffer != NULL ?
		    k->bytes != NULL && k->length == c.buffer_size &&
		    (k->bytes == c.user_buffer || memcmp(k->bytes, c.user_buffer, c.buffer_size) == 0) :
		    k->bytes == NULL && k->res == c.buffer && k->offset == c.buffer_offset && k->size == c.buffer_size)) {
			dev->state_skipped++;
			continue;
		}
		k->set = true;
		k->bytes = c.user_buffer;
		k->length = c.user_buffer != NULL ? c.buffer_size : 0;
		k->res = c.buffer;
		k->offset = c.buffer_offset;
		k->size = c.buffer_size;
		k->copied = 0;
		dev->state_set++;
		const bool padded = fixed > c.buffer_size && constant_short(dev, bb, fixed, &c, s, b->ubo_slot[i]);
		const bool copied = !padded && c.user_buffer == NULL && (c.buffer_offset & 15) != 0 &&
		    constant_unaligned(dev, bb->buffer, bb->offset, fixed, &c);
		if (padded || (copied && fixed != 0 && fixed <= UNALIGNED_FIXED)) {
			k->copied = fixed;
		}
		pipe->set_constant_buffer(pipe, shader, i, false, &c);
		if (copied || padded) {
			pipe_resource_reference(&c.buffer, NULL);       /* the context has its own */
		}
	}
	unsigned n = util_last_bit(b->ssbo_mask);
	if (n != 0) {
		struct pipe_shader_buffer sb[B2L_MTL_MAX_BUFFERS];
		memset(sb, 0, sizeof(sb));
		for (unsigned i = 0; i < n; i++) {
			const struct bound *bb = &st->buffers[s][i];
			if (bb->buffer != NULL && bb->offset < bb->buffer->length && bb->buffer->res != NULL) {
				sb[i].buffer = bb->buffer->res;
				sb[i].buffer_offset = (unsigned)bb->offset;
				sb[i].buffer_size = (unsigned)(bb->buffer->length - bb->offset);
				if (sb[i].buffer_size == AIR_NO_BUFFER_BYTES) {
					sb[i].buffer_size--;    /* that size says "none bound"; nothing else reads it */
				}
				if ((b->ssbo_written & (1u << i)) != 0) {
					buffer_wrote(bb->buffer, bb->offset, bb->buffer->length);       /* where in it, nobody says */
				}
			} else {
				sb[i].buffer = dev->zero_buffer;
				sb[i].buffer_size = AIR_NO_BUFFER_BYTES;        /* a shader may ask (translate_pointer_cmp) */
			}
		}
		pipe->set_shader_buffers(pipe, shader, 0, n, sb, b->ssbo_written);
	}
	n = util_last_bit(b->texture_mask);
	if (n != 0) {
		struct pipe_sampler_view *views[B2L_MTL_MAX_TEXTURES];
		for (unsigned i = 0; i < n; i++) {
			struct b2l_mtl_texture *t = st->textures[s][i];
			views[i] = (b->null_texture_mask & (1u << i)) != 0 || t == NULL ? dev->zero_view : texture_view(dev, t);
			if (views[i] == NULL) {
				views[i] = dev->zero_view;
			}
		}
		if (dev->bound.nviews[s] == n && memcmp(dev->bound.views[s], views, n * sizeof(views[0])) == 0) {
			dev->state_skipped++;
		} else {
			memcpy(dev->bound.views[s], views, n * sizeof(views[0]));
			dev->bound.nviews[s] = n;
			dev->state_set++;
			pipe->set_sampler_views(pipe, shader, 0, n, 0, false, views);
		}
	}
	n = util_last_bit(b->image_mask);
	/*
	 * Round 125 (boot 124): the units the pipeline before this one used are set
	 * again, empty. Panfrost keeps one mask of image units for a stage, whatever
	 * the shader, and walks all of it at every draw or dispatch (emit_image_bufs):
	 * a unit left from an earlier pipeline whose texture has gone since was a
	 * NULL resource read there. The Astronomy wallpaper's extension died of it
	 * at every start, in VideoToolbox's compute kernels (VTMTSComputeFunction).
	 */
	const unsigned had = dev->bound.nimages[s];
	if (n != 0 || had != 0) {
		struct pipe_image_view images[B2L_MTL_MAX_TEXTURES];
		memset(images, 0, sizeof(images));
		for (unsigned i = 0; i < n; i++) {
			const unsigned level = b->level_of[i] != 0 ? b->level[i] : 0;
			struct b2l_mtl_texture *t = st->textures[s][b->level_of[i] != 0 ? b->level_of[i] - 1u : i];
			if ((b->image_mask & (1u << i)) == 0 || t == NULL || level >= MAX2(t->levels, 1) ||
			    t->first_level + level > t->res->last_level) {
				continue;                       /* unbound, or no such level: Panfrost writes nowhere */
			}
			struct pipe_image_view *v = &images[i];
			v->resource = t->res;
			v->format = t->format;
			v->access = v->shader_access = (b->image_written & (1u << i)) != 0 ?
			    PIPE_IMAGE_ACCESS_READ_WRITE : PIPE_IMAGE_ACCESS_READ;
			v->u.tex.level = t->first_level + level;
			if (t->res->target != PIPE_TEXTURE_3D) {
				v->u.tex.first_layer = t->first_layer;
				v->u.tex.last_layer = t->first_layer + t->layers - 1;
			} else {
				v->u.tex.last_layer = u_minify(t->res->depth0, t->first_level + level) - 1;
			}
		}
		pipe->set_shader_images(pipe, shader, 0, n > had ? n : had, 0, images);
		dev->bound.nimages[s] = n;
	}
	n = util_last_bit(b->sampler_mask);
	if (n != 0) {
		void *states[B2L_MTL_MAX_SAMPLERS];
		for (unsigned i = 0; i < n; i++) {
			struct b2l_mtl_sampler *bound_sampler = st->samplers[s][i];
			states[i] = b->inline_samplers[i] != NULL ? b->inline_samplers[i] :
			    bound_sampler != NULL ? bound_sampler->cso : dev->default_sampler;
		}
		if (dev->bound.nsamplers[s] == n && memcmp(dev->bound.samplers[s], states, n * sizeof(states[0])) == 0) {
			dev->state_skipped++;
		} else {
			memcpy(dev->bound.samplers[s], states, n * sizeof(states[0]));
			dev->bound.nsamplers[s] = n;
			dev->state_set++;
			pipe->bind_sampler_states(pipe, shader, 0, n, states);
		}
	}
}

/* Round 143: a buffer that only an argument buffer names, before the GPU or the CPU reads it: its copy, and the
 * caller's memory in it, once in a command buffer. Not over what the GPU wrote there in this one (round 144: in
 * this buffer; once in any, the others kept old bytes). */
static bool
argument_buffer_ready(struct b2l_mtl_device *dev, struct b2l_mtl_buffer *b)
{
	if (b->in_step != dev->serial) {
		b->in_step = dev->serial;
		if (b->wrote_to == 0) {
			buffer_refresh(b);
		}
	}
	return b->res != NULL;
}

/* b2l_arg_bytes */
static bool
argument_bytes(void *who, void *buffer, uint64_t offset, const uint8_t **bytes, uint64_t *left)
{
	struct b2l_mtl_device *dev = who;
	const struct b2l_mtl_buffer *b = buffer;
	if (offset >= b->length) {
		return false;
	}
	if (dev->gpu_wrote_since) {
		settle(dev);
	}
	const uint8_t *base = dev->gpu_wrote && b->map != NULL ? b->map : buffer_cpu(b);
	*bytes = base != NULL ? base + offset : NULL;
	*left = b->length - offset;
	return base != NULL;
}

/*
 * What the stage reads through argument buffers put where its shader reads it,
 * for one draw: the application may write the buffer again before the next.
 */
static const uint8_t *
bound_bytes(struct b2l_mtl_device *dev, const struct bound *b, uint64_t *left)
{
	const uint8_t *bytes = b->bytes;
	*left = b->length;
	if (bytes == NULL && (b->buffer == NULL || !argument_bytes(dev, b->buffer, b->offset, &bytes, left))) {
		return NULL;
	}
	return bytes;
}

static void
bind_arguments(struct b2l_mtl_device *dev, struct encoder_state *st, unsigned s, const struct stage_bindings *b)
{
	/* (a member may get the number of a buffer the program bound and this shader does not read; the sets are not among those) */
	for (unsigned i = 0; i < b->nargs; i++) {
		const struct b2l_arg *a = &b->args[i];
		uint64_t left;
		struct b2l_arg one;
		const uint8_t *bytes;
		if (b->pick_of[i] != 0) {               /* round 179: one of an array, by the instance */
			const struct b2l_pick *p = &b->picks[b->pick_of[i] - 1];
			bytes = bound_bytes(dev, &st->buffers[s][p->root], &left);
			one = *a;
			if (!b2l_arg_pick(a, p, &handles, bytes, left, st->instance, argument_bytes, dev, &one)) {
				one.steps = 0;          /* none of it: nothing is bound there, as for an empty member */
			}
			a = &one;
		}
		bytes = bound_bytes(dev, &st->buffers[s][a->root], &left);
		const uint64_t address = a->steps != 0 ? b2l_arg_address(a, &handles, bytes, left, argument_bytes, dev) : 0;
		void *object = address != 0 ? b2l_handle_find(&handles, a->kind, address) : NULL;
		if (object == NULL) {
			/* (often right: an application leaves empty what its shader reads behind a switch) */
			static unsigned noted;
			if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 16) {
				b2l_drm_note("mtl: stage %u reads a %s at byte %u of argument buffer %u (%u deep): %s", s,
				    a->kind == B2L_HANDLE_BUFFER ? "buffer" : a->kind == B2L_HANDLE_TEXTURE ? "texture" : "sampler",
				    a->path[a->steps != 0 ? a->steps - 1 : 0], a->root, a->steps, bytes == NULL ? "no such buffer is bound" :
				    address == 0 ? "empty" : "it names nothing that is alive");
			}
		}
		switch (a->kind) {
		case B2L_HANDLE_BUFFER: {
			struct bound *to = &st->buffers[s][a->index];
			memset(to, 0, sizeof(*to));
			if (object != NULL && argument_buffer_ready(dev, object)) {
				to->buffer = object;
				to->offset = (uint32_t)address;
			}
			break;
		}
		case B2L_HANDLE_TEXTURE: {
			struct b2l_mtl_texture *t = object;
			if (t != NULL && t->linear_buffer != NULL && t->in_step != dev->serial) {
				t->in_step = dev->serial;
				linear_sync(t, false);
			}
			st->textures[s][a->index] = t;
			break;
		}
		default:
			st->samplers[s][a->index] = object;
			break;
		}
	}
}

static void
bind_stage(struct b2l_mtl_device *dev, struct encoder_state *st, enum pipe_shader_type shader, unsigned s,
    const struct stage_bindings *b)
{
	if (b->nargs == 0) {
		bind_stage_as_is(dev, st, shader, s, b);
		return;
	}
	/* The numbers the members got are free in this shader, not in the encoder: another pipeline may read there
	 * what the application bound. */
	struct {
		struct bound buffers[B2L_MTL_MAX_BUFFERS];
		struct b2l_mtl_texture *textures[B2L_MTL_MAX_TEXTURES];
		struct b2l_mtl_sampler *samplers[B2L_MTL_MAX_SAMPLERS];
	} kept;
	memcpy(kept.buffers, st->buffers[s], sizeof(kept.buffers));
	memcpy(kept.textures, st->textures[s], sizeof(kept.textures));
	memcpy(kept.samplers, st->samplers[s], sizeof(kept.samplers));
	bind_arguments(dev, st, s, b);
	bind_stage_as_is(dev, st, shader, s, b);
	memcpy(st->buffers[s], kept.buffers, sizeof(kept.buffers));
	memcpy(st->textures[s], kept.textures, sizeof(kept.textures));
	memcpy(st->samplers[s], kept.samplers, sizeof(kept.samplers));
}

/* Round 172: the arrays of a stage that show more than a UBO of what is bound. */
static uint32_t
wide_need(const struct stage_bindings *b, const struct bound *buffers)
{
	uint32_t need = 0;
	for (uint32_t left = b->wide_able; left != 0; left &= left - 1) {
		const unsigned i = (unsigned)__builtin_ctz(left);
		const struct bound *bb = &buffers[i];
		if (bb->bytes == NULL && bb->buffer != NULL && bb->offset < bb->buffer->length &&
		    bb->buffer->length - bb->offset > UBO_MOST) {
			need |= 1u << i;
		}
	}
	return need;
}

/* The stage's shader for this draw and, in *with, its bindings. `own' and the pipeline's bindings when no array is that long. */
static void *
wide_stage(struct b2l_mtl_device *dev, struct wide_code *w, const struct stage_bindings **b, const struct bound *buffers, void *own,
    struct stage_bindings *with, gl_shader_stage stage, unsigned shared_bytes, struct b2l_mtl_function *function)
{
	const uint32_t need = w != NULL ? wide_need(*b, buffers) : 0;
	void *cso = need != 0 ? wide_get(dev, w, *b, need, stage, shared_bytes, function_name(function)) : NULL;
	if (cso == NULL) {
		return own;
	}
	*with = **b;
	with->ssbo_mask |= need;
	*b = with;
	return cso;
}

/* The lowest and highest index a draw reads, from the buffer's mapping (the
 * CPU wrote it), so that Panfrost needs no index cache of its own. */
static bool
index_bounds(struct b2l_mtl_device *dev, const struct b2l_mtl_draw *d, unsigned size, bool restart, unsigned *min, unsigned *max)
{
	const struct b2l_mtl_buffer *b = d->index_buffer;
	if (d->index_offset % size != 0 || d->index_offset > b->length || d->count > (b->length - d->index_offset) / size) {
		return false;
	}
	if (b->gpu_wrote == dev->settled + 1) {
		settle(dev);            /* round 179: a kernel made the indices, and may not be done */
	}
	const uint8_t *p = (dev->gpu_wrote && b->map != NULL ? b->map : buffer_cpu(b)) + d->index_offset;
	uint32_t lo = UINT32_MAX, hi = 0, restart_index = size == 2 ? 0xffffu : UINT32_MAX;
	for (uint32_t i = 0; i < d->count; i++) {
		uint32_t v = size == 2 ? ((const uint16_t *)p)[i] : ((const uint32_t *)p)[i];
		if (restart && v == restart_index) {
			continue;
		}
		lo = MIN2(lo, v);
		hi = MAX2(hi, v);
	}
	if (lo > hi) {
		lo = hi = 0;
	}
	*min = lo;
	*max = hi;
	return true;
}

static void
exec_draw(struct b2l_mtl_device *dev, struct encoder_state *st, const struct b2l_mtl_draw *d, char *first,
    size_t first_size)
{
	struct pipe_context *pipe = dev->pipe;
	const struct b2l_mtl_render_pipeline *p = st->pipeline;
	const char *problem = !st->in_pass ? "a draw outside a render pass" :
	    p == NULL ? "a draw with no render pipeline state" : NULL;
	enum mesa_prim mode = MESA_PRIM_TRIANGLES;
	switch (d->primitive) {
	case 0: mode = MESA_PRIM_POINTS; break;
	case 1: mode = MESA_PRIM_LINES; break;
	case 2: mode = MESA_PRIM_LINE_STRIP; break;
	case 3: mode = MESA_PRIM_TRIANGLES; break;
	case 4: mode = MESA_PRIM_TRIANGLE_STRIP; break;
	default:
		problem = "a primitive type Metal does not have";
		break;
	}
	if (problem != NULL) {
		if (first != NULL && first[0] == 0) {
			say(first, first_size, "%s", problem);
		}
		return;
	}
	if (d->count == 0 || d->instances == 0) {
		return;
	}
	struct pipe_draw_info info;
	memset(&info, 0, sizeof(info));
	info.mode = mode;
	info.instance_count = d->instances;
	info.start_instance = d->base_instance;
	struct pipe_draw_start_count_bias draw = { d->start, d->count, 0 };
	if (d->index_buffer != NULL) {
		unsigned size = d->index_type == 1 ? 4 : 2;
		bool strip = mode == MESA_PRIM_LINE_STRIP || mode == MESA_PRIM_TRIANGLE_STRIP;
		unsigned lo = 0, hi = 0;
		if (!index_bounds(dev, d, size, strip, &lo, &hi)) {
			if (first != NULL && first[0] == 0) {
				say(first, first_size, "drawIndexedPrimitives: indices outside the index buffer");
			}
			return;
		}
		info.index_size = (uint16_t)size;
		if (d->index_buffer->res != NULL) {
			info.index.resource = d->index_buffer->res;
		} else {
			/* round 116: a shared buffer with no GPU copy: Panfrost uploads the indices */
			info.has_user_indices = true;
			info.index.user = buffer_cpu(d->index_buffer);
		}
		info.index_bounds_valid = true;
		info.min_index = lo;
		info.max_index = hi;
		/* Metal restarts indexed strips at the all-ones index, always */
		info.primitive_restart = strip;
		info.restart_index = size == 2 ? 0xffffu : UINT32_MAX;
		draw.start = (unsigned)(d->index_offset / size);
		draw.index_bias = d->base_vertex;
	}
	/* M4: only what differs from what the context holds (dev->bound) */
	struct bound_cache *bc = &dev->bound;
	unsigned set = 0, skipped = 0;
	const struct stage_bindings *bv = &p->bind[B2L_MTL_VERTEX], *bf = &p->bind[B2L_MTL_FRAGMENT];
	struct stage_bindings with[2];
	void *const vs = wide_stage(dev, p->wide[B2L_MTL_VERTEX], &bv, st->buffers[B2L_MTL_VERTEX], p->vs, &with[0],
	    MESA_SHADER_VERTEX, 0, p->vertex);
	if (bc->vs != vs) {
		pipe->bind_vs_state(pipe, vs);
		bc->vs = vs;
		set++;
	} else {
		skipped++;
	}
	/* round 128: a pipeline with no fragment function (no_fragment) */
	void *const fs = p->fs != NULL ? wide_stage(dev, p->wide[B2L_MTL_FRAGMENT], &bf, st->buffers[B2L_MTL_FRAGMENT], p->fs,
	    &with[1], MESA_SHADER_FRAGMENT, 0, p->fragment) : no_fragment(dev);
	void *const blend = p->fs != NULL ? p->blend : dev->no_blend;
	if (fs == NULL || blend == NULL) {
		return;
	}
	if (bc->fs != fs) {
		pipe->bind_fs_state(pipe, fs);
		bc->fs = fs;
		set++;
	} else {
		skipped++;
	}
	if (bc->blend != blend) {
		pipe->bind_blend_state(pipe, blend);
		bc->blend = blend;
		set++;
	} else {
		skipped++;
	}
	void *dsa = st->dsa != NULL ? st->dsa->cso : dev->default_dsa;
	if (bc->dsa != dsa) {
		pipe->bind_depth_stencil_alpha_state(pipe, dsa);
		bc->dsa = dsa;
		set++;
	} else {
		skipped++;
	}
	void *rast = rasterizer(dev, st, p);
	if (bc->rast != rast) {
		pipe->bind_rasterizer_state(pipe, rast);
		bc->rast = rast;
		set++;
	} else {
		skipped++;
	}
	if (!bc->have_stencil || memcmp(&bc->stencil, &st->stencil_ref, sizeof(bc->stencil)) != 0) {
		bc->stencil = st->stencil_ref;
		bc->have_stencil = true;
		pipe->set_stencil_ref(pipe, st->stencil_ref);
		set++;
	} else {
		skipped++;
	}
	if (!bc->have_blend_color || memcmp(&bc->blend_color, &st->blend_color, sizeof(bc->blend_color)) != 0) {
		bc->blend_color = st->blend_color;
		bc->have_blend_color = true;
		pipe->set_blend_color(pipe, &st->blend_color);
		set++;
	} else {
		skipped++;
	}
	struct pipe_viewport_state viewport;
	memset(&viewport, 0, sizeof(viewport));
	viewport_state(&st->viewport, &viewport);
	if (!bc->have_viewport || memcmp(&bc->viewport, &viewport, sizeof(viewport)) != 0) {
		bc->viewport = viewport;
		bc->have_viewport = true;
		pipe->set_viewport_states(pipe, 0, 1, &viewport);
		set++;
	} else {
		skipped++;
	}
	if (!bc->have_scissor || memcmp(&bc->scissor, &st->scissor, sizeof(bc->scissor)) != 0) {
		bc->scissor = st->scissor;
		bc->have_scissor = true;
		pipe->set_scissor_states(pipe, 0, 1, &st->scissor);
		set++;
	} else {
		skipped++;
	}
	dev->state_set += set;
	dev->state_skipped += skipped;
	bind_vertex(dev, st, p);
	bind_stage(dev, st, PIPE_SHADER_VERTEX, B2L_MTL_VERTEX, bv);
	if (p->fs != NULL) {
		bind_stage(dev, st, PIPE_SHADER_FRAGMENT, B2L_MTL_FRAGMENT, bf);
	}
	u_upload_unmap(pipe->stream_uploader);
	const uint64_t v0 = now_us();
	pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
	dev->draw_vbo_us += now_us() - v0;
	st->draws++;
	dev->pending = true;
}

/*
 * Round 179: a draw as the program asked for it. When its shaders choose their descriptors by the instance (air_pick.c), each
 * instance is a draw of its own, in their order and with its own number: to Metal that is the same picture.
 */
static void
exec_draws(struct b2l_mtl_device *dev, struct encoder_state *st, const struct b2l_mtl_draw *d, char *first,
    size_t first_size)
{
	const struct b2l_mtl_render_pipeline *p = st->pipeline;
	st->instance = d->base_instance;
	if (p == NULL || d->instances <= 1 || p->bind[B2L_MTL_VERTEX].npicks + p->bind[B2L_MTL_FRAGMENT].npicks == 0) {
		exec_draw(dev, st, d, first, first_size);
		return;
	}
	static unsigned said;
	if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 4) {
		b2l_drm_note("mtl: %s: a draw of %u instances that choose their own buffers and textures: one after the other",
		    function_name(p->vertex), d->instances);
	}
	struct b2l_mtl_draw one = *d;
	one.instances = 1;
	for (uint32_t i = 0; i < d->instances; i++) {
		one.base_instance = st->instance = d->base_instance + i;
		exec_draw(dev, st, &one, first, first_size);
	}
}

/*
 * Round 179: how much the draw or the dispatch after it draws, from the buffer where the program or one of its kernels put it. The
 * GPU could read it there by itself; the indices a draw reads and its instances are gone through here first, as in every other
 * draw, so the kernel is waited for. Nothing is drawn when the numbers are not in the buffer.
 */
static void
exec_indirect(struct b2l_mtl_device *dev, const struct op *op, struct op *next, char *first, size_t first_size)
{
	const bool dispatch = next->kind == OP_DISPATCH;
	struct b2l_mtl_draw *d = &next->u.draw;
	const unsigned words = dispatch ? 3 : d->index_buffer != NULL ? 5 : 4;
	uint32_t n[5] = { 0 };
	const uint8_t *bytes;
	uint64_t left;
	if (argument_bytes(dev, op->u.indirect.buffer, op->u.indirect.offset, &bytes, &left) && left >= words * sizeof(n[0])) {
		memcpy(n, bytes, words * sizeof(n[0]));
	} else if (first[0] == 0) {
		say(first, first_size, "indirectBuffer: %u numbers at byte %llu, outside the buffer", words,
		    (unsigned long long)op->u.indirect.offset);
	}
	if (dispatch) {
		memcpy(next->u.dispatch.groups, n, sizeof(next->u.dispatch.groups));
		return;
	}
	d->count = n[0];
	d->instances = n[1];
	if (d->index_buffer != NULL) {
		d->index_offset += (uint64_t)n[2] * (d->index_type == 1 ? 4 : 2);
		d->base_vertex = (int32_t)n[3];
		d->base_instance = n[4];
	} else {
		d->start = n[2];
		d->base_instance = n[3];
	}
}

/* After a command buffer: nothing of its stays bound in the context, so a
 * state it held may be deleted (Panfrost links the bound vertex and
 * fragment shaders whenever either is bound again). */
static void
unbind_all(struct b2l_mtl_device *dev)
{
	struct pipe_context *pipe = dev->pipe;
	static const enum pipe_shader_type stages[B2L_MTL_STAGES] = { PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT,
	    PIPE_SHADER_COMPUTE };
	void *no_samplers[B2L_MTL_MAX_SAMPLERS];
	memset(no_samplers, 0, sizeof(no_samplers));
	pipe->bind_fs_state(pipe, NULL);
	pipe->bind_vs_state(pipe, NULL);
	pipe->bind_compute_state(pipe, NULL);
	pipe->bind_blend_state(pipe, dev->default_blend);
	pipe->bind_depth_stencil_alpha_state(pipe, dev->default_dsa);
	pipe->bind_vertex_elements_state(pipe, dev->default_velems);
	pipe->set_vertex_buffers(pipe, 0, NULL);
	for (unsigned s = 0; s < B2L_MTL_STAGES; s++) {
		for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
			pipe->set_constant_buffer(pipe, stages[s], i, false, NULL);
		}
		/* Round 125: as a count, not as trailing units: Panfrost clears its
		 * mask of image units only for the count, and a unit still in the
		 * mask with its texture released is the NULL read of bind_stage. */
		pipe->set_shader_images(pipe, stages[s], 0, B2L_MTL_MAX_TEXTURES, 0, NULL);
		dev->bound.nimages[s] = 0;
		pipe->set_shader_buffers(pipe, stages[s], 0, B2L_MTL_MAX_BUFFERS, NULL, 0);
		pipe->set_sampler_views(pipe, stages[s], 0, 0, B2L_MTL_MAX_TEXTURES, false, NULL);
		pipe->bind_sampler_states(pipe, stages[s], 0, B2L_MTL_MAX_SAMPLERS, no_samplers);
	}
	memset(&dev->bound, 0, sizeof(dev->bound));     /* M4: nothing of ours is bound now */
}

/* An encoder state command into `st` (the stage and index checked). */
static void
exec_state(struct encoder_state *st, const struct op *op)
{
	switch (op->kind) {
	case OP_SET_PIPELINE:
		st->pipeline = op->u.pipeline;
		break;
	case OP_SET_BUFFER:
	case OP_SET_BUFFER_OFFSET:
	case OP_SET_BYTES:
		if (op->u.bind.stage < B2L_MTL_STAGES && op->u.bind.index < B2L_MTL_MAX_BUFFERS) {
			struct bound *b = &st->buffers[op->u.bind.stage][op->u.bind.index];
			if (op->kind == OP_SET_BUFFER_OFFSET) {
				b->offset = op->u.bind.offset;
			} else {
				b->buffer = op->u.bind.buffer;
				b->offset = op->u.bind.offset;
				b->bytes = op->u.bind.bytes;
				b->length = op->u.bind.length;
			}
		}
		break;
	case OP_SET_TEXTURE:
		if (op->u.resource.stage < B2L_MTL_STAGES && op->u.resource.index < B2L_MTL_MAX_TEXTURES) {
			st->textures[op->u.resource.stage][op->u.resource.index] = op->u.resource.texture;
		}
		break;
	case OP_SET_SAMPLER:
		if (op->u.resource.stage < B2L_MTL_STAGES && op->u.resource.index < B2L_MTL_MAX_SAMPLERS) {
			st->samplers[op->u.resource.stage][op->u.resource.index] = op->u.resource.sampler;
		}
		break;
	case OP_SET_VIEWPORT:
		st->viewport = op->u.viewport;
		break;
	case OP_SET_SCISSOR: {
		uint32_t x = MIN2(op->u.scissor.x, st->width), y = MIN2(op->u.scissor.y, st->height);
		st->scissor.minx = x;
		st->scissor.miny = y;
		st->scissor.maxx = (unsigned)MIN2((uint64_t)op->u.scissor.x + op->u.scissor.width, st->width);
		st->scissor.maxy = (unsigned)MIN2((uint64_t)op->u.scissor.y + op->u.scissor.height, st->height);
		break;
	}
	case OP_SET_RASTER:
		switch (op->u.raster.which) {
		case B2L_MTL_CULL: st->cull = op->u.raster.value; break;
		case B2L_MTL_WINDING: st->winding = op->u.raster.value; break;
		case B2L_MTL_FILL: st->fill = op->u.raster.value; break;
		case B2L_MTL_DEPTH_CLIP: st->depth_clip = op->u.raster.value; break;
		case B2L_MTL_DEPTH_BIAS:
		case B2L_MTL_DEPTH_BIAS + 1:
		case B2L_MTL_DEPTH_BIAS + 2:
			memcpy(&st->depth_bias[op->u.raster.which - B2L_MTL_DEPTH_BIAS], &op->u.raster.value,
			    sizeof(float));
			break;
		default: break;
		}
		break;
	case OP_SET_DEPTH_STENCIL:
		st->dsa = op->u.dsa;
		break;
	case OP_SET_STENCIL_REF:
		st->stencil_ref.ref_value[0] = (uint8_t)op->u.stencil_ref.front;
		st->stencil_ref.ref_value[1] = (uint8_t)op->u.stencil_ref.back;
		break;
	case OP_SET_BLEND_COLOR:
		memcpy(st->blend_color.color, op->u.blend_color, sizeof(st->blend_color.color));
		break;
	case OP_COMPUTE_BEGIN:
		/* a compute encoder's own state starts afresh */
		memset(st->buffers[B2L_MTL_COMPUTE], 0, sizeof(st->buffers[B2L_MTL_COMPUTE]));
		memset(st->textures[B2L_MTL_COMPUTE], 0, sizeof(st->textures[B2L_MTL_COMPUTE]));
		memset(st->samplers[B2L_MTL_COMPUTE], 0, sizeof(st->samplers[B2L_MTL_COMPUTE]));
		memset(st->threadgroup, 0, sizeof(st->threadgroup));
		st->compute = NULL;
		st->in_compute = true;
		break;
	case OP_COMPUTE_END:
		st->in_compute = false;
		break;
	case OP_SET_COMPUTE_PIPELINE:
		st->compute = op->u.compute;
		break;
	case OP_SET_THREADGROUP_MEMORY:
		if (op->u.threadgroup.index < B2L_MTL_MAX_BUFFERS) {
			st->threadgroup[op->u.threadgroup.index] = op->u.threadgroup.length;
		}
		break;
	default:
		break;
	}
}

/* dispatchThreadgroups:threadsPerThreadgroup: one grid, then a barrier:
 * Metal's dispatches in one encoder see each other's writes (serial
 * dispatch, tracked resources). */
static void
exec_dispatch(struct b2l_mtl_device *dev, struct encoder_state *st, const struct op *op, char *first,
    size_t first_size)
{
	struct pipe_context *pipe = dev->pipe;
	const struct b2l_mtl_compute_pipeline *p = st->compute;
	const uint32_t *threads = op->u.dispatch.threads, *groups = op->u.dispatch.groups;
	uint64_t per_group = (uint64_t)threads[0] * threads[1] * threads[2];
	const char *problem = !st->in_compute ? "a dispatch outside a compute encoder" :
	    p == NULL ? "a dispatch with no compute pipeline state" :
	    per_group == 0 || per_group > p->max_threads ? "a threadgroup larger than the kernel allows" : NULL;
	if (problem != NULL) {
		if (first[0] == 0) {
			say(first, first_size, "%s (%u x %u x %u threads)", problem, threads[0], threads[1], threads[2]);
		}
		return;
	}
	if ((uint64_t)groups[0] * groups[1] * groups[2] == 0) {
		return;
	}
	const struct stage_bindings *bk = &p->bind;
	struct stage_bindings with;
	pipe->bind_compute_state(pipe, wide_stage(dev, p->wide, &bk, st->buffers[B2L_MTL_COMPUTE], p->cso, &with, MESA_SHADER_COMPUTE,
	    p->threadgroup_bytes, p->function));
	/* Round 179: of several threadgroup buffers, where each begins, in a constant buffer of our own (threadgroup_places). Bytes at one
	 * address count as unchanged (bind_stage_as_is), and these do change: what is bound there is forgotten before and after. */
	const struct air_shader_info *info = &p->function->info;
	unsigned shared = 0;
	for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
		dev->threadgroup_places[i] = info->threadgroup_arg_base + shared;
		shared += align(st->threadgroup[i], 16);
	}
	if (info->threadgroup_places != 0) {
		struct bound *own = &st->buffers[B2L_MTL_COMPUTE][info->threadgroup_places - 1];
		const struct bound kept = *own;
		*own = (struct bound){ .bytes = (const uint8_t *)dev->threadgroup_places, .length = sizeof(dev->threadgroup_places) };
		for (unsigned i = 0; i < bk->ubos; i++) {
			dev->bound.cbuf[B2L_MTL_COMPUTE][i].set &= bk->ubo_slot[i] != info->threadgroup_places - 1;
		}
		bind_stage(dev, st, PIPE_SHADER_COMPUTE, B2L_MTL_COMPUTE, bk);
		for (unsigned i = 0; i < bk->ubos; i++) {
			dev->bound.cbuf[B2L_MTL_COMPUTE][i].set &= bk->ubo_slot[i] != info->threadgroup_places - 1;
		}
		*own = kept;
	} else {
		bind_stage(dev, st, PIPE_SHADER_COMPUTE, B2L_MTL_COMPUTE, bk);
	}
	struct pipe_grid_info grid;
	memset(&grid, 0, sizeof(grid));
	grid.work_dim = 3;
	grid.variable_shared_mem = shared;
	for (unsigned i = 0; i < 3; i++) {
		grid.block[i] = threads[i];
		grid.grid[i] = groups[i];
	}
	/*
	 * Round 125 (boot 124): said for the first large ones. Panfrost made the
	 * workgroups' memory for every workgroup of the grid at once, times the
	 * 23 core numbers: 1472 MiB in one object for the Kaleidoscope wallpaper.
	 * patch_pan_wls.py bounds it; this says which dispatches those are.
	 */
	const uint64_t all_groups = (uint64_t)groups[0] * groups[1] * groups[2];
	if (shared + p->threadgroup_bytes != 0 && all_groups > 128) {
		static unsigned said;
		if (__atomic_add_fetch(&said, 1, __ATOMIC_RELAXED) <= 8) {
			b2l_drm_note("mtl: a dispatch of %u x %u x %u workgroups (%u x %u x %u threads) with %u + %u bytes "
			    "of workgroup memory: for 128 of them at a time, not for all", groups[0], groups[1], groups[2],
			    threads[0], threads[1], threads[2], p->threadgroup_bytes, shared);
		}
	}
	u_upload_unmap(pipe->stream_uploader);
	pipe->launch_grid(pipe, &grid);
	pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
	/* round 149: a texture that a kernel writes was drawn into, as much as a pass's */
	u_foreach_bit(i, p->bind.image_written) {
		/* (not a level's unit: the image it is of is among them) */
		if (st->textures[B2L_MTL_COMPUTE][i] != NULL && p->bind.level_of[i] == 0) {
			shadow_drawn(dev, st->textures[B2L_MTL_COMPUTE][i]->res);
			plane_drawn(dev, st->textures[B2L_MTL_COMPUTE][i]);
		}
	}
	st->draws++;
	dev->pending = true;
}

/*
 * Round 144: a pass taken up again. Core Animation draws into the panel's
 * texture, leaves it for a layer of its own (a group with an opacity, a mask,
 * a shadow) and comes back to it with a load. For Metal that is a new pass,
 * and it was one for the GPU too: two more jobs, and everything drawn so far
 * read back into the tiles first. Panfrost itself goes on with a batch that is
 * still open when the same framebuffer is set again, which is how OpenGL
 * programs that switch back and forth run on it; it knows the framebuffer by
 * its surfaces, and each pass here made new ones. So a pass that loads all it
 * draws on gets the surfaces of the last pass on the same targets.
 *
 * Whether the batch is still open is Panfrost's to say: whoever reads what it
 * draws, or writes what it reads, submits it first, and the pass is a new one
 * as before. It knows textures by their resources, so a command buffer that draws
 * into a surface it has as two of them is left alone. So is a pass that reads
 * the texture it draws into: by itself it finds there what the passes before it
 * left, going on with their batch it would find what was there before them.
 * Not for the first command buffers of a process:
 * iOS starts as it did, and the first two summaries have the figures without
 * this. (Round 151: unless the kernel lets this process go on while the GPU
 * draws. It says so from the first pictures on when this very build has got
 * through all its trials before, b2l_early.h.)
 * b2l_gpu_again=0 turns it off.
 *
 * Round 179. It hardly ever happened where it was for: with the Control Center
 * moving, 319 of 23 276 passes, of which about a quarter load the panel (boot
 * 178). Two causes, read from the code here and in QuartzCore, both gone:
 * - a command buffer was left as it was when it had more than 48 surfaces (each
 *   icon and each label is one), a surface as two textures that it only reads
 *   (the two planes of a widget's picture), or one pass that reads its target.
 *   Now there is no such number, a surface counts when it is drawn into, and a
 *   pass that reads its target is apart by itself (b2l_gpu_again=1: as before);
 * - Core Animation gives the next layer of its own the texture of the last one,
 *   which the panel's pass has read and not drawn yet: pass_fresh.
 */
#define PASS_AGAIN_AFTER        1200u   /* command buffers: two of execute_summary's periods */
static unsigned passes_run, passes_again;       /* since the last summary; under dev->lock */
/* (and round 179: those that load, those of them that went on in the open batch; why the others are apart; pass_fresh's) */
static struct {
	unsigned load, on, twice, itself, arguments, fresh;
	uint64_t fresh_bytes;
} passes_kept;

extern int sysctlbyname(const char *name, void *old, size_t *old_size, void *new_value, size_t new_size);

/* `what` ("name=0"), a word of the boot arguments. */
static bool
switched_off(const char *what)
{
	char args[2048];
	size_t size = sizeof(args) - 1;
	const size_t length = strlen(what);
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return false;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	for (const char *p = strstr(args, what); p != NULL; p = strstr(p + 1, what)) {
		if ((p == args || p[-1] == ' ') && (p[length] == ' ' || p[length] == 0)) {
			return true;
		}
	}
	return false;
}

/* Is it one of the textures the pass draws into? */
static bool
pass_draws_into(const struct b2l_mtl_pass_desc *pass, const struct b2l_mtl_texture *t)
{
	if (pass == NULL || t == NULL) {
		return false;
	}
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		if (pass->color[i].texture != NULL && pass->color[i].texture->res == t->res) {
			return true;
		}
	}
	return (pass->depth.texture != NULL && pass->depth.texture->res == t->res) ||
	    (pass->stencil.texture != NULL && pass->stencil.texture->res == t->res);
}

/* A word of the boot arguments, asked for once: 0 as it was before round 144, 1 as in round 144, 2 as it is now. */
static int
passes_how(void)
{
	static int how = -1;
	if (how < 0) {
		how = switched_off("b2l_gpu_again=0") ? 0 : switched_off("b2l_gpu_again=1") ? 1 : 2;
	}
	return how;
}

/* The IOSurfaces of a command buffer: a table by their numbers, half empty at least. */
struct surface_use {
	const struct pipe_resource *res;        /* NULL: free */
	uint32_t id;
	bool twice, written;
};

/* false: no memory for the table */
static bool
surface_used(struct surface_use **table, unsigned *room, unsigned *count, const struct b2l_mtl_texture *t, bool written)
{
	if (2 * *count >= *room) {
		const unsigned more = *room != 0 ? 2 * *room : 256;
		struct surface_use *larger = calloc(more, sizeof(*larger));
		if (larger == NULL) {
			return false;
		}
		for (unsigned i = 0; i < *room; i++) {
			if ((*table)[i].res != NULL) {
				unsigned at = (*table)[i].id * 2654435761u & (more - 1);
				while (larger[at].res != NULL) {
					at = (at + 1) & (more - 1);
				}
				larger[at] = (*table)[i];
			}
		}
		free(*table);
		*table = larger;
		*room = more;
	}
	const uint32_t id = IOSurfaceGetID(t->surface);
	unsigned at = id * 2654435761u & (*room - 1);
	while ((*table)[at].res != NULL && (*table)[at].id != id) {
		at = (at + 1) & (*room - 1);
	}
	struct surface_use *u = &(*table)[at];
	if (u->res == NULL) {
		u->res = t->res;
		u->id = id;
		(*count)++;
	}
	u->twice |= u->res != t->res;
	u->written |= written;
	return true;
}

/* No IOSurface that the command buffer draws into is in it as two resources, and no pipeline of it finds textures where they
 * are not seen here. (Round 144's rule, passes_how() 1: no surface at all, 48 of them at most, no pass that reads its target.) */
static bool
surfaces_once(const struct b2l_mtl_cmdbuf *cb)
{
	const struct b2l_mtl_pass_desc *pass = NULL;    /* the one that is open */
	const bool narrow = passes_how() == 1;
	struct surface_use *table = NULL;
	unsigned room = 0, count = 0;
	bool once = true;
	util_dynarray_foreach(&cb->ops, struct op, op) {
		const struct b2l_mtl_texture *t[2 * B2L_MTL_MAX_COLORS] = { NULL };
		bool written = true;
		switch (op->kind) {
		case OP_SET_TEXTURE:
			t[0] = op->u.resource.texture;
			written = pass == NULL;         /* a compute kernel may write it */
			once = once && !(narrow && pass_draws_into(pass, t[0]));
			break;
		case OP_GENERATE_MIPMAPS: t[0] = op->u.resource.texture; break;
		case OP_COPY_TEXTURE: t[0] = op->u.copy_texture.from; t[1] = op->u.copy_texture.to; break;
		case OP_BUFFER_TO_TEXTURE: case OP_TEXTURE_TO_BUFFER: t[0] = op->u.buffer_texture.texture; break;
		case OP_PASS_BEGIN:
			pass = op->u.pass;
			for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
				t[2 * i] = pass->color[i].texture;
				t[2 * i + 1] = pass->color[i].resolve;
			}
			break;
		case OP_PASS_END: pass = NULL; break;
		case OP_SET_PIPELINE:                   /* textures it finds in argument buffers are not commands */
			if (op->u.pipeline != NULL && (op->u.pipeline->bind[B2L_MTL_VERTEX].nargs != 0 ||
			    op->u.pipeline->bind[B2L_MTL_FRAGMENT].nargs != 0)) {
				passes_kept.arguments++;
				free(table);
				return false;
			}
			break;
		default: continue;
		}
		for (unsigned i = 0; i < ARRAY_SIZE(t) && once; i++) {
			once = t[i] == NULL || t[i]->surface == NULL || surface_used(&table, &room, &count, t[i], written);
		}
	}
	for (unsigned i = 0; i < room && once; i++) {
		once = !(table[i].twice && (table[i].written || narrow));
	}
	free(table);
	once = once && !(narrow && count > 48);
	passes_kept.twice += !once;
	return once;
}

/* Does the pass that `begin` begins sample a texture it draws into? (By a command: surfaces_once sees to the others.) */
static bool
pass_reads_itself(const struct b2l_mtl_cmdbuf *cb, const struct op *begin)
{
	const struct op *end = util_dynarray_element(&cb->ops, struct op, 0);
	end += util_dynarray_num_elements(&cb->ops, struct op);
	for (const struct op *op = begin + 1; op < end && op->kind != OP_PASS_END; op++) {
		if (op->kind == OP_SET_TEXTURE && pass_draws_into(begin->u.pass, op->u.resource.texture)) {
			return true;
		}
	}
	return false;
}

/* Does the pass load all that it draws on, and may it go on with the last on the same targets? (MTLLoadActionLoad is 1; a clear
 * after draws would be one more draw.) begin: the pass's command, NULL for one of this layer's own. */
static bool
pass_keeps(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_pass_desc *pass, const struct op *begin)
{
	if (begin == NULL || passes_how() == 0 || (cb->dev->serial <= PASS_AGAIN_AFTER && !b2l_drm_ahead())) {
		return false;
	}
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		if (pass->color[i].texture != NULL && pass->color[i].load != 1) {
			return false;
		}
	}
	if ((pass->depth.texture != NULL && pass->depth.load != 1) || (pass->stencil.texture != NULL && pass->stencil.load != 1)) {
		return false;
	}
	passes_kept.load++;
	if (util_dynarray_num_elements(&cb->surfaces, struct pipe_surface *) == 0) {
		return false;
	}
	if (cb->once == 0) {
		cb->once = surfaces_once(cb) ? 1 : -1;  /* the commands do not change any more */
	}
	if (cb->once > 0 && pass_reads_itself(cb, begin)) {
		passes_kept.itself++;
		return false;
	}
	return cb->once > 0;
}

/*
 * Round 179: a texture that the pass clears all of (or whose contents it does not care for) is given new memory when an
 * unfinished pass still reads the old (patch_pan_fresh.py). Without it that one is drawn first: the panel's tiles out to memory
 * and back for every layer that has the texture of the one before. Not for what somebody else reads by its memory: a surface,
 * a buffer. The old memory is given back once the passes that read it are done, so there is an end to it: 4 MB a texture, 24 a
 * command buffer, and then Panfrost's order as before. b2l_gpu_fresh=0 turns it off.
 *
 * A pass may say that it is over a part of its textures, from their corner, and a clear is of that part. Core Animation says so
 * for nearly every layer of its own (QuartzCore of 24B156): the textures of its list come in steps of 64 pixels, and a layer has
 * one area from its first pass, which clears it, to its last. What is beside the area is what other layers left, and nobody's.
 * That is known of the process that shows the pictures alone (b2l_drm_ahead); anybody else may keep something there.
 */
#define PASS_FRESH_MOST         ((size_t)4 << 20)
#define PASS_FRESH_ALL          ((size_t)24 << 20)
static void
pass_fresh(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_pass_desc *pass, const struct op *begin)
{
	static int off = -1;
	if (off < 0) {
		off = switched_off("b2l_gpu_fresh=0");
	}
	if (off || begin == NULL || passes_how() != 2 || (cb->dev->serial <= PASS_AGAIN_AFTER && !b2l_drm_ahead())) {
		return;
	}
	const bool part_is_all = b2l_drm_ahead();
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		const struct b2l_mtl_attachment *a = &pass->color[i];
		const struct b2l_mtl_texture *t = a->texture;
		if (t == NULL || a->load == 1 || t->surface != NULL || t->linear_buffer != NULL || t->turn_into != NULL ||
		    t->turn_root != NULL || cb->fresh >= PASS_FRESH_ALL) {
			continue;
		}
		const bool part = (pass->width != 0 && pass->width < t->res->width0) || (pass->height != 0 && pass->height < t->res->height0);
		if (part && !part_is_all) {
			continue;
		}
		unsigned times = 0;                     /* two attachments of one pass: one may keep what the other clears */
		for (unsigned k = 0; k < B2L_MTL_MAX_COLORS; k++) {
			times += (pass->color[k].texture != NULL && pass->color[k].texture->res == t->res) +
			    (pass->color[k].resolve != NULL && pass->color[k].resolve->res == t->res);
		}
		if (times != 1 || pass_reads_itself(cb, begin)) {
			continue;
		}
		const size_t bytes = b2l_panfrost_fresh(cb->dev->pipe, t->res, PASS_FRESH_MOST);
		cb->fresh += bytes;
		passes_kept.fresh += bytes != 0;
		passes_kept.fresh_bytes += bytes;
	}
}

static struct pipe_surface *
pass_surface(struct b2l_mtl_cmdbuf *cb, const struct b2l_mtl_attachment *a, bool keeps)
{
	struct b2l_mtl_texture *t = a->texture;
	if (t == NULL || texture_level(t, a->level) > t->res->last_level) {
		return NULL;
	}
	struct pipe_surface templ;
	memset(&templ, 0, sizeof(templ));
	templ.format = t->format;
	templ.u.tex.level = texture_level(t, a->level);
	templ.u.tex.first_layer = templ.u.tex.last_layer = texture_layer(t, a->slice, a->depth_plane);
	for (unsigned i = keeps ? util_dynarray_num_elements(&cb->surfaces, struct pipe_surface *) : 0; i-- > 0;) {
		struct pipe_surface *last = *util_dynarray_element(&cb->surfaces, struct pipe_surface *, i);
		if (last->texture == t->res && last->format == templ.format && last->u.tex.level == templ.u.tex.level &&
		    last->u.tex.first_layer == templ.u.tex.first_layer && last->u.tex.last_layer == templ.u.tex.last_layer) {
			return last;
		}
	}
	struct pipe_surface *s = cb->dev->pipe->create_surface(cb->dev->pipe, t->res, &templ);
	if (s != NULL) {
		util_dynarray_append(&cb->surfaces, struct pipe_surface *, s);
	}
	return s;
}

static void
exec_pass_begin(struct b2l_mtl_cmdbuf *cb, struct encoder_state *st, const struct b2l_mtl_pass_desc *pass,
    const struct op *begin, char *why, size_t why_size)
{
	struct pipe_context *pipe = cb->dev->pipe;
	struct pipe_framebuffer_state fb;
	memset(&fb, 0, sizeof(fb));
	unsigned width = pass->width, height = pass->height, samples = 0;
	const bool keeps = pass_keeps(cb, pass, begin);
	pass_fresh(cb, pass, begin);
	const unsigned made = util_dynarray_num_elements(&cb->surfaces, struct pipe_surface *);
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		const struct b2l_mtl_attachment *a = &pass->color[i];
		if (a->texture == NULL) {
			continue;
		}
		fb.cbufs[i] = pass_surface(cb, a, keeps);
		if (fb.cbufs[i] == NULL) {
			say(why, why_size, "colour attachment %u: no surface", i);
			continue;
		}
		fb.nr_cbufs = i + 1;
		shadow_drawn(cb->dev, a->texture->res);
		plane_drawn(cb->dev, a->texture);
		unsigned l = texture_level(a->texture, a->level);
		unsigned w = u_minify(a->texture->res->width0, l), h = u_minify(a->texture->res->height0, l);
		width = width != 0 ? MIN2(width, w) : w;
		height = height != 0 ? MIN2(height, h) : h;
		samples = MAX2(samples, a->texture->res->nr_samples);
	}
	const struct b2l_mtl_attachment *zs = pass->depth.texture != NULL ? &pass->depth : &pass->stencil;
	if (zs->texture != NULL) {
		fb.zsbuf = pass_surface(cb, zs, keeps);
		unsigned l = texture_level(zs->texture, zs->level);
		unsigned w = u_minify(zs->texture->res->width0, l), h = u_minify(zs->texture->res->height0, l);
		width = width != 0 ? MIN2(width, w) : w;
		height = height != 0 ? MIN2(height, h) : h;
		samples = MAX2(samples, zs->texture->res->nr_samples);  /* round 124: a pass of stencil alone */
	}
	fb.width = (uint16_t)width;
	fb.height = (uint16_t)height;
	fb.layers = 1;
	fb.samples = (uint8_t)MAX2(samples, 1);
	passes_run++;
	passes_again += keeps && util_dynarray_num_elements(&cb->surfaces, struct pipe_surface *) == made;
	pipe->set_framebuffer_state(pipe, &fb);
	passes_kept.on += keeps && b2l_panfrost_goes_on(pipe);
	for (unsigned i = 0; i < fb.nr_cbufs; i++) {
		const struct b2l_mtl_attachment *a = &pass->color[i];
		/* M4 (boots 87-88): backboardd died twice in Panfrost's preload of a
		 * pass's attachments (pan_preload_fb_part). MTLLoadActionDontCare (0)
		 * leaves the contents undefined: a clear to zero, which needs no
		 * preload (and saves its full-screen pass), is as good. */
		const bool dont_care = a->load == 0;
		if (fb.cbufs[i] == NULL || (a->load != 2 && !dont_care)) {
			continue;
		}
		union pipe_color_union color;
		memset(&color, 0, sizeof(color));
		bool is_sint = util_format_is_pure_sint(a->texture->format);
		bool is_uint = util_format_is_pure_uint(a->texture->format);
		for (unsigned c = 0; c < 4 && !dont_care; c++) {
			if (is_sint) {
				color.i[c] = (int32_t)a->clear[c];
			} else if (is_uint) {
				color.ui[c] = (uint32_t)a->clear[c];
			} else {
				color.f[c] = (float)a->clear[c];
			}
		}
		/* one buffer at a time: Panfrost keeps a clear colour per target */
		pipe->clear(pipe, PIPE_CLEAR_COLOR0 << i, NULL, &color, 0.0, 0);
		cb->dev->pending = true;
	}
	if (fb.zsbuf != NULL) {
		unsigned buffers = 0;
		double depth = 1.0;
		unsigned stencil = 0;
		/* Round 124: DontCare (0) is a clear here too, as for the colours above:
		 * no pass to load what nobody asked for. */
		if (pass->depth.texture != NULL && pass->depth.load != 1) {
			buffers |= PIPE_CLEAR_DEPTH;
			depth = pass->depth.load == 2 ? pass->depth.clear[0] : 1.0;
		}
		if (pass->stencil.texture != NULL && pass->stencil.load != 1) {
			buffers |= PIPE_CLEAR_STENCIL;
			stencil = pass->stencil.load == 2 ? pass->stencil.clear_stencil & 0xff : 0;
			/* the depth a Stencil8 is kept with is nobody's: cleared with it, it is not loaded */
			buffers |= zs->texture->stencil8 ? PIPE_CLEAR_DEPTH : 0;
		}
		if (buffers != 0) {
			union pipe_color_union none;
			memset(&none, 0, sizeof(none));
			pipe->clear(pipe, buffers, NULL, &none, depth, stencil);
			cb->dev->pending = true;
		}
	}
	encoder_reset(st, width, height, MAX2(samples, 1));
}

/*
 * Round 122 (boot 121): the end of a pass that draws with several samples.
 * MTLStoreActionMultisampleResolve (2), and StoreAndMultisampleResolve (3),
 * leave their average in the attachment's resolveTexture: the drawable, in Maps
 * and in Weather, which draw everything with 4 samples. Nothing did it, and
 * the map was black whatever its shaders drew. Gallium's blit from 4 samples to
 * 1 averages them, in linear light for an sRGB format, as Metal does; for depth
 * and stencil it takes sample 0, Metal's default filter. Unknown (4) is an
 * action that comes later, and with a resolveTexture it is one of the two.
 */
static void
exec_resolve(struct b2l_mtl_device *dev, const struct b2l_mtl_attachment *a, unsigned mask)
{
	struct b2l_mtl_texture *from = a->texture, *to = a->resolve;
	if (from == NULL || to == NULL || a->store < 2 || from->res->nr_samples < 2 || to->res->nr_samples > 1 ||
	    texture_level(from, a->level) > from->res->last_level ||
	    texture_level(to, a->resolve_level) > to->res->last_level) {
		return;
	}
	struct pipe_blit_info blit;
	memset(&blit, 0, sizeof(blit));
	blit.src.resource = from->res;
	blit.src.level = texture_level(from, a->level);
	blit.src.format = from->format;
	blit.dst.resource = to->res;
	blit.dst.level = texture_level(to, a->resolve_level);
	blit.dst.format = to->format;
	const unsigned w = MIN2(u_minify(from->res->width0, blit.src.level), u_minify(to->res->width0, blit.dst.level));
	const unsigned h = MIN2(u_minify(from->res->height0, blit.src.level), u_minify(to->res->height0, blit.dst.level));
	u_box_3d(0, 0, (int)texture_layer(from, a->slice, a->depth_plane), (int)w, (int)h, 1, &blit.src.box);
	u_box_3d(0, 0, (int)texture_layer(to, a->resolve_slice, a->resolve_depth_plane), (int)w, (int)h, 1,
	    &blit.dst.box);
	blit.mask = mask;
	blit.filter = PIPE_TEX_FILTER_NEAREST;
	dev->pipe->blit(dev->pipe, &blit);
	shadow_drawn(dev, to->res);
	plane_drawn(dev, to);
	dev->pending = true;
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 4) {
		b2l_drm_detail("mtl: %s %ux%u, %u samples, resolved into %s", util_format_short_name(from->format), w, h,
		    from->res->nr_samples, util_format_short_name(to->format));
	}
}

static unsigned targets_dropped;        /* since the last summary, under dev->lock */
/*
 * Round 166. What a pass draws into and does not keep (MTLStoreActionDontCare, 0) is not written to memory. Until here it
 * was, every time: the depth of an app's pass, eight bytes a pixel of a memoryless texture, which on an iPhone has no
 * memory at all. Not for an IOSurface: another process may look at it. A resource that is attached twice goes only when
 * neither place keeps it. b2l_gpu_drop=0 keeps everything.
 */
static bool
pass_drops(const struct b2l_mtl_pass_desc *pass, const struct pipe_resource *res)
{
	const struct b2l_mtl_attachment *all[B2L_MTL_MAX_COLORS + 2] = { &pass->depth, &pass->stencil };
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		all[i + 2] = &pass->color[i];
	}
	for (unsigned i = 0; i < ARRAY_SIZE(all); i++) {
		if (all[i]->texture != NULL && all[i]->texture->res == res && (all[i]->store != 0 || all[i]->texture->surface != NULL ||
		    all[i]->texture->linear_buffer != NULL)) {
			return false;
		}
	}
	return true;
}

static void
exec_discard(struct b2l_mtl_device *dev, const struct b2l_mtl_pass_desc *pass)
{
	static int off = -1;
	if (off < 0) {
		off = switched_off("b2l_gpu_drop=0");
	}
	const struct b2l_mtl_texture *zs = pass->depth.texture != NULL ? pass->depth.texture : pass->stencil.texture;
	for (unsigned i = 0; i <= B2L_MTL_MAX_COLORS && !off; i++) {
		const struct b2l_mtl_texture *t = i < B2L_MTL_MAX_COLORS ? pass->color[i].texture : zs;
		if (t != NULL && pass_drops(pass, t->res)) {
			dev->pipe->invalidate_resource(dev->pipe, t->res);
			targets_dropped++;
		}
	}
}

static void
exec_pass_end(struct b2l_mtl_device *dev, const struct b2l_mtl_pass_desc *pass)
{
	exec_discard(dev, pass);        /* while the pass's framebuffer is still the current one */
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		exec_resolve(dev, &pass->color[i], PIPE_MASK_RGBA);
	}
	exec_resolve(dev, &pass->depth, PIPE_MASK_Z);
	exec_resolve(dev, &pass->stencil, PIPE_MASK_S);
}

static void
exec_buffer_texture(struct b2l_mtl_cmdbuf *cb, const struct op *op)
{
	struct b2l_mtl_texture *t = op->u.buffer_texture.texture;
	struct b2l_mtl_buffer *b = op->u.buffer_texture.buffer;
	if (t == NULL || b == NULL || texture_level(t, op->u.buffer_texture.level) > t->res->last_level) {
		return;
	}
	uint32_t level = texture_level(t, op->u.buffer_texture.level);
	struct pipe_box box;
	texture_box(t, &op->u.buffer_texture.region, op->u.buffer_texture.slice, &box);
	uint64_t row = op->u.buffer_texture.bytes_per_row;
	uint64_t image = op->u.buffer_texture.bytes_per_image != 0 ? op->u.buffer_texture.bytes_per_image :
	    row * util_format_get_nblocksy(t->format, box.height);
	/* Round 131: Metal's rule (b2l_written_source_bytes): the last row ends where its pixels do. A whole
	 * bytesPerRow was asked for it, and a copy from a buffer made just large enough was left out without a word:
	 * a part of a texture that stays as it was. */
	const uint64_t rows = util_format_get_nblocksy(t->format, box.height);
	const uint64_t used = (uint64_t)util_format_get_nblocksx(t->format, box.width) * util_format_get_blocksize(t->format);
	/* (no bytesPerRow at all: every row is read from the first one's place, as it was before this round) */
	const uint64_t taken = row != 0 ? b2l_written_source_bytes(rows, used, row, image, (uint64_t)box.depth) : used;
	if (taken == 0 || (row != 0 && row < used) || op->u.buffer_texture.offset + taken > b->length + 16) {
		static unsigned refused;
		if (__atomic_add_fetch(&refused, 1, __ATOMIC_RELAXED) <= 8) {
			b2l_drm_note("mtl M4: a copy between a buffer and a texture left out: %dx%dx%d of %s, %llu bytes a row, "
			    "%llu an image, from +%llu takes %llu of the buffer's %llu (%s)", box.width, box.height, box.depth,
			    util_format_short_name(t->format), (unsigned long long)row, (unsigned long long)image,
			    (unsigned long long)op->u.buffer_texture.offset, (unsigned long long)taken,
			    (unsigned long long)b->length, op->kind == OP_BUFFER_TO_TEXTURE ? "to the texture" : "to the buffer");
		}
		return;
	}
	/* the buffer is read or written by the CPU here, through its mapping */
	settle(cb->dev);
	buffers_give_back(cb->dev);
	uint8_t *bytes = buffer_cpu(b) + op->u.buffer_texture.offset;
	if (op->kind == OP_BUFFER_TO_TEXTURE && t->stencil8) {
		stencil8_rows(t, &box, level, NULL, bytes, row, image);
	} else if (op->kind == OP_BUFFER_TO_TEXTURE) {
		cb->dev->pipe->texture_subdata(cb->dev->pipe, t->res, level, PIPE_MAP_WRITE, &box, bytes, (unsigned)row,
		    (uintptr_t)image);
	} else {
		texture_read_locked(t, &box, level, bytes, row, image);
		if (b->source != NULL && b->map != NULL) {      /* round 144: and in the GPU's copy, for what comes next */
			const uint64_t from = MIN2(op->u.buffer_texture.offset, b->length);
			memcpy(b->map + from, buffer_cpu(b) + from, (size_t)MIN2(taken, b->length - from));
		}
	}
}

/* M4: the textures on buffers (texture_from_buffer) a command buffer uses, at
 * most LINEAR_MAX, and which of them it may write.
 *
 * Boot 96: the limit was 16, and the textures past it were silently not
 * filled. Core Animation draws text from a8 textures on buffers; a settings
 * page has more than 16 labels in one command buffer, and the labels past
 * the limit showed what the buffer held when their texture was made, other
 * glyphs, as noise ("Temperatura", "Formato numerico", a Control Center
 * icon). Now 1024, and any still past it are counted (linear_skipped). */
#define LINEAR_MAX 1024
static unsigned linear_skipped;
static unsigned
linear_collect(struct b2l_mtl_cmdbuf *cb, struct b2l_mtl_texture **list, bool *written)
{
	unsigned n = 0;
	util_dynarray_foreach(&cb->ops, struct op, op) {
		struct b2l_mtl_texture *used[2 * B2L_MTL_MAX_COLORS + 2];
		bool writes[2 * B2L_MTL_MAX_COLORS + 2];
		unsigned k = 0;
		switch (op->kind) {
		case OP_SET_TEXTURE:
			/* a compute kernel may write it as an image */
			used[k] = op->u.resource.texture;
			writes[k++] = op->u.resource.stage == B2L_MTL_COMPUTE;
			break;
		case OP_GENERATE_MIPMAPS:
			used[k] = op->u.resource.texture;
			writes[k++] = true;
			break;
		case OP_PASS_BEGIN:
			for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
				used[k] = op->u.pass->color[i].texture;
				writes[k++] = true;
				used[k] = op->u.pass->color[i].resolve;
				writes[k++] = true;
			}
			break;
		case OP_COPY_TEXTURE:
			used[k] = op->u.copy_texture.from;
			writes[k++] = false;
			used[k] = op->u.copy_texture.to;
			writes[k++] = true;
			break;
		case OP_BUFFER_TO_TEXTURE:
		case OP_TEXTURE_TO_BUFFER:
			used[k] = op->u.buffer_texture.texture;
			writes[k++] = op->kind == OP_BUFFER_TO_TEXTURE;
			break;
		default:
			break;
		}
		for (unsigned j = 0; j < k; j++) {
			if (used[j] == NULL || used[j]->linear_buffer == NULL) {
				continue;
			}
			unsigned at = 0;
			while (at < n && list[at] != used[j]) {
				at++;
			}
			if (at == n) {
				if (n == LINEAR_MAX) {
					__atomic_add_fetch(&linear_skipped, 1, __ATOMIC_RELAXED);
					continue;
				}
				list[n] = used[j];
				written[n++] = false;
			}
			written[at] |= writes[j];
		}
	}
	return n;
}

/* M4: a draw the CPU took long over, most likely Panfrost compiling a shader
 * variant at the draw (logged for the first 24). */
static void
slow_draw(const struct encoder_state *st, uint64_t us)
{
	static unsigned noted;
	if (us < 100000 || st->pipeline == NULL || __atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) >= 24) {
		return;
	}
	b2l_drm_note("mtl M4: a draw with %s + %s took %llu ms on the CPU (a shader variant made at the draw?)",
	    function_name(st->pipeline->vertex), st->pipeline->fragment != NULL ? function_name(st->pipeline->fragment) :
	    "-", (unsigned long long)(us / 1000));
}

/* M4: where a command buffer's time goes, encoding it (CPU) or waiting for
 * the GPU at its end; every 600 command buffers, under the device lock. */
/* Round 148: why a command buffer is waited for although the kernel allows to go on; and what those left to the GPU took
 * after their commit had returned (work_wait), since the last summary. */
enum { KEPT_BUFFER, KEPT_LINEAR, KEPT_TIMED, KEPT_ERROR };
static uint64_t left_us, left_most_us;

static void
execute_summary(struct b2l_mtl_device *dev, uint64_t encode_us, uint64_t wait_us, unsigned draws, unsigned ops)
{
	static uint64_t encode_total, wait_total, encode_max, wait_max;
	static unsigned count, draws_total, slow, ops_total;
	encode_total += encode_us;
	wait_total += wait_us;
	encode_max = MAX2(encode_max, encode_us);
	wait_max = MAX2(wait_max, wait_us);
	draws_total += draws;
	ops_total += ops;
	slow += encode_us + wait_us >= 50000;
	if (++count < 600) {
		return;
	}
	/* Boot 91: one line was cut at 255 characters, the textures on buffers
	 * lost; three lines now. */
	b2l_drm_note("mtl M4: 600 command buffers: encoding %llu ms (at most %llu), waiting for the GPU %llu ms (at most "
	    "%llu), %u draws, %u commands, %u of them 50 ms or more",
	    (unsigned long long)(encode_total / 1000), (unsigned long long)(encode_max / 1000),
	    (unsigned long long)(wait_total / 1000), (unsigned long long)(wait_max / 1000), draws_total, ops_total, slow);
	b2l_drm_note("mtl M4: ... state calls %lu made, %lu skipped; draws %llu ms, of which Panfrost's draw_vbo %llu ms; "
	    "textures on buffers %llu ms (%u copied in, %u unchanged, %u written back, %u past the limit, %u at most in "
	    "one command buffer)",
	    dev->state_set, dev->state_skipped, (unsigned long long)(dev->draw_us / 1000),
	    (unsigned long long)(dev->draw_vbo_us / 1000), (unsigned long long)(dev->linear_us / 1000), dev->linear_uploads,
	    dev->linear_unchanged, dev->linear_writebacks, __atomic_exchange_n(&linear_skipped, 0, __ATOMIC_RELAXED),
	    dev->linear_most);
	static uint64_t chains_said;
	const uint64_t chains = b2l_drm_chains();
	b2l_drm_note("mtl M4: ... %u passes, %u of them a target taken up again; %llu job chains", passes_run, passes_again,
	    (unsigned long long)(chains - chains_said));
	if (dev->left != 0) {
		b2l_drm_note("mtl M4: ... %u left to the GPU, which needed %llu ms more for them (at most %llu); waited for: %u that "
		    "write a buffer, %u a texture on one, %u timed, %u with an error",
		    dev->left, (unsigned long long)(__atomic_exchange_n(&left_us, 0, __ATOMIC_RELAXED) / 1000),
		    (unsigned long long)(__atomic_exchange_n(&left_most_us, 0, __ATOMIC_RELAXED) / 1000), dev->kept[KEPT_BUFFER],
		    dev->kept[KEPT_LINEAR], dev->kept[KEPT_TIMED], dev->kept[KEPT_ERROR]);
		dev->left = 0;
		memset(dev->kept, 0, sizeof(dev->kept));
	}
	chains_said = chains;
	if (passes_kept.load != 0) {
		b2l_drm_note("mtl M4: ... %u passes load their targets, %u of them went on in the open batch; apart: %u that read it, "
		    "%u buffers with a surface as two, %u with arguments; %u textures in new memory (%llu MB)",
		    passes_kept.load, passes_kept.on, passes_kept.itself, passes_kept.twice, passes_kept.arguments, passes_kept.fresh,
		    (unsigned long long)(passes_kept.fresh_bytes >> 20));
	}
	memset(&passes_kept, 0, sizeof(passes_kept));
	passes_run = passes_again = 0;
	if (targets_dropped != 0) {
		b2l_drm_note("mtl M4: ... %u targets not kept", targets_dropped);
	}
	targets_dropped = 0;
	char alive[160];
	alive_say(alive, sizeof(alive));
	b2l_drm_note("mtl M4: ... replaceRegion %llu times, %llu MB in %llu ms; alive: %s",
	    (unsigned long long)__atomic_exchange_n(&upload_count, 0, __ATOMIC_RELAXED),
	    (unsigned long long)(__atomic_exchange_n(&upload_bytes, 0, __ATOMIC_RELAXED) >> 20),
	    (unsigned long long)(__atomic_exchange_n(&upload_us, 0, __ATOMIC_RELAXED) / 1000), alive);
	dev->state_set = dev->state_skipped = 0;
	dev->draw_us = dev->draw_vbo_us = dev->linear_us = 0;
	dev->linear_uploads = dev->linear_unchanged = dev->linear_writebacks = dev->linear_most = 0;
	encode_total = wait_total = encode_max = wait_max = 0;
	count = draws_total = slow = ops_total = 0;
}

/* M4: every level after the texture's first from the one before, by
 * Gallium's blits (util_gen_mipmap), linear filtering as Metal does. */
static void
exec_mipmaps(struct b2l_mtl_device *dev, struct b2l_mtl_texture *t, char *first, size_t first_size)
{
	if (t == NULL || t->levels < 2) {
		return;         /* one level: nothing to make */
	}
	const unsigned base = t->first_level, last = t->first_level + t->levels - 1;
	if (last > t->res->last_level || util_format_is_compressed(t->format) ||
	    util_format_is_pure_integer(t->format)) {
		if (first[0] == 0) {
			say(first, first_size, "generateMipmapsForTexture: %s, levels %u-%u: not with this format",
			    util_format_short_name(t->format), base, last);
		}
		return;
	}
	const unsigned last_layer = t->first_layer + MAX2(t->layers, 1) - 1;
	/* Boot 87: backboardd died in Panfrost's flush (pan_preload_fb_part, a
	 * pass loading its attachment) after the first mipmaps of 1179 x 2556
	 * textures, when Files opened. Panfrost may lay a texture out anew to
	 * draw its levels while earlier work still names the old memory: what
	 * was recorded before is submitted and finished first, and the blits
	 * after. */
	settle(dev);
	const bool made = util_gen_mipmap(dev->pipe, t->res, t->format, base, last, t->first_layer, last_layer,
	    PIPE_TEX_FILTER_LINEAR);
	settle(dev);
	if (!made) {
		if (first[0] == 0) {
			say(first, first_size, "generateMipmapsForTexture: Gallium could not make levels %u-%u of %s %ux%u",
			    base + 1, last, util_format_short_name(t->format), t->res->width0, t->res->height0);
		}
		return;
	}
	shadow_drawn(dev, t->res);
	dev->pending = true;
	static unsigned noted;
	if (__atomic_fetch_add(&noted, 1, __ATOMIC_RELAXED) < 16) {
		b2l_drm_detail("mtl M4: generateMipmapsForTexture: %s %ux%u, levels %u-%u made", util_format_short_name(t->format),
		    t->res->width0, t->res->height0, base + 1, last);
	}
}

/*
 * Round 131 (boot 131): one command buffer in sixteen takes the GPU's time a
 * pass at a time (b2l_pass_clock.h says why and what the lines mean). The
 * clock is the process's, under the device lock like execute_summary's sums.
 */
static struct b2l_pass_clock pass_clock;

struct pass_timing {
	bool on, open;                  /* this command buffer is a timed one; a pass of it is being drawn */
	uint64_t waited_us;             /* the waits made here that the end of the command buffer would have made */
	struct b2l_pass_clock_pass pass;
};

static void
pass_timing_say(const char *line)
{
	b2l_drm_note("mtl M4: [%d %s] %s", (int)getpid(), getprogname(), line);
}

static uint64_t
pass_timing_wait(struct b2l_mtl_device *dev, struct pass_timing *t)
{
	const uint64_t t0 = now_us();
	settle(dev);
	const uint64_t took = now_us() - t0;
	t->waited_us += took;
	return took;
}

/* Before a pass of a timed command buffer: what is still on its way (copies, blits, compute) is not the pass's. */
static void
pass_timing_before(struct b2l_mtl_device *dev, struct pass_timing *t)
{
	if (t->on && dev->pending) {
		b2l_pass_clock_between(&pass_clock, pass_timing_wait(dev, t));
	}
}

static void
pass_timing_begin(struct pass_timing *t, const struct encoder_state *st, const struct b2l_mtl_pass_desc *pass)
{
	if (!t->on) {
		return;
	}
	unsigned colours = 0, loads = 0, bits = 0;
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		const struct b2l_mtl_attachment *a = &pass->color[i];
		if (a->texture != NULL) {
			colours++;
			loads += a->load == 1;          /* MTLLoadActionLoad */
			bits += util_format_get_blocksizebits(a->texture->format);
		}
	}
	b2l_pass_clock_open(&t->pass, st->width, st->height, st->samples, bits, colours, loads,
	    pass->depth.texture != NULL || pass->stencil.texture != NULL);
	t->open = true;
}

/* A draw of the timed pass: its fragment function, and the pixels its scissor and viewport leave it. */
static void
pass_timing_draw(struct pass_timing *t, const struct encoder_state *st)
{
	if (!t->open || st->pipeline == NULL) {
		return;
	}
	const double x0 = MAX2((double)st->scissor.minx, st->viewport.x), y0 = MAX2((double)st->scissor.miny, st->viewport.y);
	const double x1 = MIN2(MIN2((double)st->scissor.maxx, st->viewport.x + st->viewport.width), (double)st->width);
	const double y1 = MIN2(MIN2((double)st->scissor.maxy, st->viewport.y + st->viewport.height), (double)st->height);
	struct b2l_mtl_function *f = st->pipeline->fragment;
	b2l_pass_clock_draw(&t->pass, f, f != NULL ? function_name(f) : NULL, f != NULL ? f->instructions : 0,
	    x1 > x0 && y1 > y0 ? (uint64_t)((x1 - x0) * (y1 - y0)) : 0);
}

static void
pass_timing_end(struct b2l_mtl_device *dev, struct pass_timing *t)
{
	if (!t->open) {
		return;
	}
	t->open = false;
	char line[B2L_PASS_CLOCK_LINE];
	const uint64_t took = pass_timing_wait(dev, t);
	if (b2l_pass_clock_close(&pass_clock, &t->pass, took, now_us(), line, sizeof(line))) {
		pass_timing_say(line);
	}
}

/* The timed command buffer is done; the table, when it is time for one. */
static void
pass_timing_done(struct pass_timing *t, uint64_t encode_us)
{
	if (!t->on) {
		return;
	}
	b2l_pass_clock_buffer(&pass_clock, encode_us);
	if (!b2l_pass_clock_due(&pass_clock, now_us())) {
		return;
	}
	char line[B2L_PASS_CLOCK_LINE];
	for (unsigned row = 0; b2l_pass_clock_table(&pass_clock, row, line, sizeof(line)); row++) {
		pass_timing_say(line);
	}
	b2l_pass_clock_table_done(&pass_clock);
}

/*
 * A pass of this layer's own over a whole target (round 136: a turned
 * picture; round 139: a video frame's colours): one triangle over all of it
 * and the given fragment shader, which becomes the driver's. No object of
 * Metal's: never given out, kept. Under dev->lock; NULL: not made.
 */
static struct b2l_mtl_render_pipeline *
own_pipeline(struct b2l_mtl_device *dev, nir_shader *fragment)
{
	struct pipe_context *pipe = dev->pipe;
	struct pipe_shader_state state;
	if (dev->turn_vs == NULL) {
		nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, dev->nir_options, "b2l-turn-vertex");
		nir_def *id = nir_load_vertex_id(&b);
		/* (-1, 1) (3, 1) (-1, -3) */
		nir_def *x = nir_i2f32(&b, nir_iadd_imm(&b, nir_iand_imm(&b, nir_ishl_imm(&b, id, 2), 4), -1));
		nir_def *y = nir_i2f32(&b, nir_isub(&b, nir_imm_int(&b, 1), nir_iand_imm(&b, nir_ishl_imm(&b, id, 1), 4)));
		nir_variable *out = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "position");
		out->data.location = VARYING_SLOT_POS;
		nir_store_var(&b, out, nir_vec4(&b, x, y, nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)), 0xf);
		prepare_for_gallium(b.shader);
		b.shader->info.separate_shader = true;
		memset(&state, 0, sizeof(state));
		state.type = PIPE_SHADER_IR_NIR;
		state.ir.nir = b.shader;        /* the driver's from here */
		dev->turn_vs = pipe->create_vs_state(pipe, &state);
	}
	prepare_for_gallium(fragment);
	fragment->info.separate_shader = true;
	memset(&state, 0, sizeof(state));
	state.type = PIPE_SHADER_IR_NIR;
	state.ir.nir = fragment;
	void *fs = pipe->create_fs_state(pipe, &state);
	struct b2l_mtl_render_pipeline *p = calloc(1, sizeof(*p));
	if (p == NULL || fs == NULL || dev->turn_vs == NULL) {
		if (fs != NULL) {
			pipe->delete_fs_state(pipe, fs);
		}
		free(p);
		return NULL;
	}
	p->dev = dev;
	p->vs = dev->turn_vs;
	p->fs = fs;
	p->blend = dev->default_blend;
	p->zero_slot = -1;
	p->desc.rasterization = true;
	p->bind[B2L_MTL_FRAGMENT].texture_mask = p->bind[B2L_MTL_FRAGMENT].sampler_mask = 1;
	return p;
}

/*
 * Round 136 (b2l_turn.h): the pipeline that writes a picture, turned, over
 * across x down pixels of a surface: one triangle over all of it, whose
 * fragments read the picture's pixel for their place, no filter and no
 * coordinate between 0 and 1. The pixel's place is arithmetic on the numbers
 * of the shape, which are in the shader: another shape is another pipeline,
 * and there is one for a phone's screen. Under dev->lock; NULL: not made.
 */
static struct b2l_mtl_render_pipeline *
turn_pipeline(struct b2l_mtl_device *dev, uint32_t turn, uint32_t across, uint32_t down)
{
	for (unsigned i = 0; i < ARRAY_SIZE(dev->turn_pipelines); i++) {
		const struct turn_pipeline *have = &dev->turn_pipelines[i];
		if (have->pipeline != NULL && have->turn == turn && have->across == across && have->down == down) {
			return have->pipeline;
		}
	}
	struct b2l_turn_map map;
	if (!b2l_turn_map(turn, across, down, &map)) {
		return NULL;
	}
	struct pipe_context *pipe = dev->pipe;
	const uint64_t t0 = now_us();
	nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, dev->nir_options, "b2l-turn-%u-%ux%u", turn,
	    across, down);
	nir_def *at = nir_f2i32(&b, nir_load_frag_coord(&b));   /* the centre of a pixel: its number and a half */
	nir_def *sx = nir_channel(&b, at, 0), *sy = nir_channel(&b, at, 1);
	nir_def *from[2];
	for (unsigned c = 0; c < 2; c++) {
		const int32_t *m = c == 0 ? map.x : map.y;
		from[c] = nir_iadd_imm(&b, nir_iadd(&b, nir_imul_imm(&b, sx, m[0]), nir_imul_imm(&b, sy, m[1])), m[2]);
	}
	nir_tex_instr *fetch = nir_tex_instr_create(b.shader, 2);
	fetch->op = nir_texop_txf;
	fetch->sampler_dim = GLSL_SAMPLER_DIM_2D;
	fetch->dest_type = nir_type_float32;
	fetch->coord_components = 2;
	fetch->texture_index = fetch->sampler_index = 0;
	fetch->src[0] = (nir_tex_src){ .src_type = nir_tex_src_coord, .src = nir_src_for_ssa(nir_vec2(&b, from[0], from[1])) };
	fetch->src[1] = (nir_tex_src){ .src_type = nir_tex_src_lod, .src = nir_src_for_ssa(nir_imm_int(&b, 0)) };
	nir_def_init(&fetch->instr, &fetch->def, 4, 32);
	nir_builder_instr_insert(&b, &fetch->instr);
	nir_variable *out = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "color0");
	out->data.location = FRAG_RESULT_DATA0;
	nir_store_var(&b, out, &fetch->def, 0xf);
	b.shader->info.num_textures = 1;
	BITSET_SET(b.shader->info.textures_used, 0);
	BITSET_SET(b.shader->info.samplers_used, 0);
	struct b2l_mtl_render_pipeline *p = own_pipeline(dev, b.shader);
	b2l_drm_note("mtl: the pipeline that turns a picture (rotation %u over %ux%u): %s, %llu ms", turn, across, down,
	    p != NULL ? "made" : "NOT made, the surface stays as it is", (unsigned long long)((now_us() - t0) / 1000));
	if (p == NULL) {
		return NULL;
	}
	struct turn_pipeline *slot = &dev->turn_pipelines[dev->turn_pipeline_next++ % ARRAY_SIZE(dev->turn_pipelines)];
	if (slot->pipeline != NULL) {
		unbind_all(dev);
		pipe->delete_fs_state(pipe, slot->pipeline->fs);
		free(slot->pipeline);
	}
	*slot = (struct turn_pipeline){ turn, across, down, p };
	return p;
}

/* Round 136: the pictures this command buffer drew into, turned, into their surfaces. Before the wait for the GPU:
 * the display takes the surface once the command buffer is done. */
static void
turned_write(struct b2l_mtl_cmdbuf *cb, struct encoder_state *st, char *why, size_t why_size)
{
	struct b2l_mtl_device *dev = cb->dev;
	for (unsigned i = 0; dev->turned_count != 0 && i < ARRAY_SIZE(dev->turned); i++) {
		struct b2l_mtl_texture *picture = dev->turned[i].picture;
		if (picture == NULL || !dev->turned[i].drawn) {
			continue;
		}
		dev->turned[i].drawn = false;
		struct b2l_mtl_texture *into = picture->turn_into;
		struct b2l_mtl_render_pipeline *p = turn_pipeline(dev, picture->desc.rotation, into->res->width0,
		    into->res->height0);
		if (p == NULL) {
			say(why, why_size, "a turned texture without its pipeline");
			continue;
		}
		struct b2l_mtl_pass_desc pass;
		memset(&pass, 0, sizeof(pass));
		pass.color[0].texture = into;           /* load 0: every pixel is written */
		pass.color[0].store = 1;
		exec_pass_begin(cb, st, &pass, NULL, why, why_size);
		st->pipeline = p;
		st->textures[B2L_MTL_FRAGMENT][0] = picture;
		const struct b2l_mtl_draw draw = { .primitive = 3, .count = 3, .instances = 1 };
		exec_draw(dev, st, &draw, why, why_size);
		st->in_pass = false;
		if (dev->turned_written++ == 0) {
			b2l_drm_detail("mtl: the first turned picture is on its surface's way (%ux%u, rotation %u)",
			    picture->res->width0, picture->res->height0, picture->desc.rotation);
		}
	}
}

/* Round 139 (b2l_ycc_nir.h): the pipeline that gives a frame its colours, one for a layout of the planes. */
static struct b2l_mtl_render_pipeline *
ycc_pipeline(struct b2l_mtl_device *dev, const struct b2l_ycc *ycc)
{
	struct ycc_pipeline *slot = NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(dev->ycc_pipelines); i++) {
		slot = &dev->ycc_pipelines[i];
		if (slot->pipeline == NULL) {
			break;
		}
		if (slot->bits == ycc->bits && slot->sx == ycc->sx && slot->sy == ycc->sy) {
			return slot->pipeline;
		}
	}
	const uint64_t t0 = now_us();
	struct b2l_mtl_render_pipeline *p = slot->pipeline == NULL ?
	    own_pipeline(dev, b2l_ycc_shader(dev->nir_options, ycc)) : NULL;
	b2l_drm_note("mtl M4: pid %d the pipeline for a video's colours (%u bits, chroma 1/%u x 1/%u): %s, %llu ms", (int)getpid(),
	    ycc->bits, 1 + ycc->sx, 1 + ycc->sy, p != NULL ? "made" : "NOT made", (unsigned long long)((now_us() - t0) / 1000));
	if (p == NULL) {
		return NULL;
	}
	p->bind[B2L_MTL_FRAGMENT].texture_mask = 3;
	p->bind[B2L_MTL_FRAGMENT].ubos = 1;
	p->bind[B2L_MTL_FRAGMENT].ubo_bytes[0] = sizeof(struct b2l_ycc_uniform);
	*slot = (struct ycc_pipeline){ ycc->bits, ycc->sx, ycc->sy, p };
	return p;
}

/*
 * A process's first frames by the GPU are looked at: two rows in the middle
 * against b2l_ycc_convert's. As they should be: it is said once and never done
 * again. Three frames in a row that are not (one may have been written anew by
 * the decoder in between): from there on a core does it, as until now.
 */
static void
ycc_look(struct b2l_mtl_device *dev, struct surface_shadow *s)
{
	const uint32_t w = s->width, top = (s->height / 2 - 2) & ~1u, rows = 6;
	const size_t row = 4 * (size_t)w;
	uint8_t *got = malloc(2 * row), *want = malloc(rows * row);
	int32_t *blend = malloc(2 * sizeof(int32_t) * b2l_ycc_pairs(&s->ycc, w));
	int most = -1;
	uint32_t off = 0;
	struct pipe_box box;
	u_box_2d(0, (int)top + 2, (int)w, 2, &box);
	struct pipe_transfer *transfer = NULL;
	const uint8_t *map = got != NULL && want != NULL && blend != NULL ?
	    dev->pipe->texture_map(dev->pipe, s->res, 0, PIPE_MAP_READ, &box, &transfer) : NULL;
	if (map != NULL) {
		for (unsigned y = 0; y < 2; y++) {
			memcpy(got + y * row, map + y * (size_t)transfer->stride, row);
		}
		dev->pipe->texture_unmap(dev->pipe, transfer);
		if (IOSurfaceLock(s->surface, kIOSurfaceLockReadOnly, NULL) == 0) {
			/* six rows from an even one: the chroma rows the middle two lean on are among theirs */
			const uint8_t *base = b2l_surface_start(s->surface);
			b2l_ycc_convert(&s->ycc, want, row, w, rows, base + s->offset + top * s->stride, s->stride,
			    base + s->chroma_offset + b2l_ycc_rows(&s->ycc, top) * s->chroma_stride, s->chroma_stride, blend);
			IOSurfaceUnlock(s->surface, kIOSurfaceLockReadOnly, NULL);
			most = 0;
			for (size_t i = 0; i < 2 * row; i++) {
				const int by = abs((int)got[i] - (int)want[2 * row + i]);
				most = MAX2(most, by);
				off += by > 2;
			}
		}
	}
	free(got);
	free(want);
	free(blend);
	dev->ycc_looked++;
	if (most >= 0 && off <= row / 100) {
		dev->ycc_right++;
	} else if (dev->ycc_looked >= 3) {
		dev->ycc_on_core = true;
	}
	b2l_drm_note("mtl M4: pid %d a video frame's colours, the GPU's against a core's: %ux%u, two rows of %u: %u values more "
	    "than 2 off, %d at most: %s", (int)getpid(), w, s->height, w, off, most, dev->ycc_right != 0 ?
	    "right, the GPU does them from now on" : dev->ycc_on_core ? "WRONG again, a core does them from now on" :
	    "WRONG, the next frame is looked at too");
}

/*
 * Round 139: a shadow's colours by the GPU, in a pass of their own before the
 * command buffer's. The planes are the surface's memory: what the decoder
 * wrote with the CPU is cleaned by the kernel before the job (the seed moved).
 * False: not by the GPU, and a core must. Under dev->lock.
 */
static bool
ycc_by_gpu(struct b2l_mtl_cmdbuf *cb, struct encoder_state *st, struct surface_shadow *s)
{
	struct b2l_mtl_device *dev = cb->dev;
	if (s->planes[0] == NULL || dev->ycc_on_core) {
		return false;
	}
	struct b2l_mtl_render_pipeline *p = ycc_pipeline(dev, &s->ycc);
	if (p == NULL) {
		dev->ycc_on_core = true;
		return false;
	}
	s->seed = IOSurfaceGetSeed(s->surface);
	s->stale = false;
	struct b2l_mtl_texture into;            /* the storage as plain numbers, whatever the texture says it decodes */
	memset(&into, 0, sizeof(into));
	into.dev = dev;
	into.res = s->res;
	into.format = PIPE_FORMAT_R8G8B8A8_UNORM;
	texture_whole(&into);
	struct b2l_mtl_pass_desc pass;
	memset(&pass, 0, sizeof(pass));
	pass.color[0].texture = &into;          /* load 0: every pixel is written */
	pass.color[0].store = 1;
	char why[96] = "";
	const unsigned before = st->draws;
	exec_pass_begin(cb, st, &pass, NULL, why, sizeof(why));
	s->written = s->give_back = false;      /* (shadow_drawn: not by the caller) */
	st->pipeline = p;
	st->textures[B2L_MTL_FRAGMENT][0] = s->planes[0];
	st->textures[B2L_MTL_FRAGMENT][1] = s->planes[1];
	st->buffers[B2L_MTL_FRAGMENT][0] = (struct bound){ .bytes = (const uint8_t *)&s->uniform, .length = sizeof(s->uniform) };
	const struct b2l_mtl_draw draw = { .primitive = 3, .count = 3, .instances = 1 };
	exec_draw(dev, st, &draw, why, sizeof(why));
	const unsigned after = st->draws;
	memset(st, 0, sizeof(*st));             /* nothing of it is for the caller's encoders */
	st->draws = after;
	if (after == before) {
		b2l_drm_note("mtl M4: a video frame's colours: no draw (%s), a core does them from now on", why);
		dev->ycc_on_core = true;
		return false;
	}
	if (dev->ycc_right == 0 && s->height >= 16) {
		ycc_look(dev, s);
		if (dev->ycc_on_core) {
			return false;
		}
	}
	if (++dev->ycc_passes % 1800 == 1) {
		b2l_drm_note("mtl M4: video frames as colours by the GPU: %u so far, %ux%u (%u by a core); shadows given back: %u",
		    dev->ycc_passes, s->width, s->height, dev->ycc_fills, dev->shadow_gone);
	}
	return true;
}

/*
 * Round 148 (b2l_ahead.h): the end of a command buffer whose commit need not
 * wait for the GPU. What it has recorded is submitted, and the number of its
 * last chain is what work_wait waits for: 0 when it must be waited for here,
 * because the processor has something to do with what the GPU writes. (Not
 * with Gallium's fence: to make one, Panfrost waits for the chains.) Under
 * dev->lock.
 */
static uint64_t
work_leave(struct b2l_mtl_device *dev, bool writes_linear, bool timed, bool failed)
{
	if (!b2l_drm_ahead()) {
		return 0;
	}
	const int why = dev->wrote != NULL || dev->gpu_wrote_since || dev->num_asks != 0 ? KEPT_BUFFER : writes_linear ? KEPT_LINEAR :
	    timed ? KEPT_TIMED : failed ? KEPT_ERROR : -1;
	if (why >= 0) {
		dev->kept[why]++;
		return 0;
	}
	dev->pipe->flush(dev->pipe, NULL, 0);           /* (still pending: a timed one after it waits first) */
	dev->left++;
	return b2l_drm_last_chain();
}

/* Version 13: until chain `left` is done. Any thread, no lock. */
static void
work_wait(uint64_t left)
{
	const uint64_t t0 = now_us();
	b2l_drm_wait_chain(left);
	const uint64_t took = now_us() - t0;
	__atomic_fetch_add(&left_us, took, __ATOMIC_RELAXED);
	if (took > __atomic_load_n(&left_most_us, __ATOMIC_RELAXED)) {
		__atomic_store_n(&left_most_us, took, __ATOMIC_RELAXED);
	}
}

/*
 * Round 178, -setVisibilityResultMode:offset:. Until then it was passed over, and the buffer kept what it had: VectorKit asks for each
 * label of a map whether something stands before it, and Maps showed names where they do not belong.
 *
 * Each stretch of draws between two settings is one question to Panfrost, whose answer the GPU writes to memory of its own: one number for
 * each of its cores, so not to where Metal wants it. They are read when the command buffer is done, and before anybody hears that it is, and
 * the sum goes to the 8 bytes at the offset. The same offset twice in a pass is one count. For that the commit waits for the GPU, as it does
 * for buffers that shaders write.
 */
struct seen_ask {
	struct pipe_query *query;
	struct b2l_mtl_buffer *buffer;          /* the operation's, which stays until the command buffer goes */
	uint64_t offset;
	uint32_t pass;                          /* offsets of two passes are two counts */
	bool counts;                            /* how many samples, or only whether any */
};

static void
seen_end(struct b2l_mtl_device *dev)
{
	if (dev->asking != NULL) {
		dev->pipe->end_query(dev->pipe, dev->asking);
		dev->asking = NULL;
	}
}

/* mode: Metal's, 0 none, 1 whether any sample is seen, 2 how many */
static void
seen_set(struct b2l_mtl_device *dev, struct b2l_mtl_buffer *buffer, uint32_t mode, uint64_t offset, uint32_t pass)
{
	const bool counts = mode == 2;

	seen_end(dev);
	if (mode == 0 || buffer == NULL || (offset & 7) != 0 || buffer->length < 8 || offset > buffer->length - 8) {
		return;
	}
	if (dev->num_asks == dev->room_asks) {
		const unsigned room = dev->room_asks != 0 ? dev->room_asks * 2 : 64;
		struct seen_ask *more = realloc(dev->asks, room * sizeof(*more));
		if (more == NULL) {
			return;
		}
		dev->asks = more;
		dev->room_asks = room;
	}
	struct pipe_query *q = dev->num_free_asks[counts] != 0 ? dev->free_asks[counts][--dev->num_free_asks[counts]] :
	    dev->pipe->create_query(dev->pipe, counts ? PIPE_QUERY_OCCLUSION_COUNTER : PIPE_QUERY_OCCLUSION_PREDICATE, 0);
	if (q == NULL) {
		return;
	}
	dev->asks[dev->num_asks++] = (struct seen_ask){ q, buffer, offset, pass, counts };
	dev->pipe->begin_query(dev->pipe, q);
	dev->asking = q;
}

/* The answers to where Metal wants them. Under dev->lock, the GPU done with all of it (settle). */
static void
seen_give(struct b2l_mtl_device *dev)
{
	for (unsigned i = 0; i < dev->num_asks; i++) {
		const struct seen_ask *a = &dev->asks[i];
		struct b2l_mtl_buffer *b = a->buffer;
		union pipe_query_result r;
		uint64_t seen = 0;
		bool again = false;

		memset(&r, 0, sizeof(r));
		if (dev->pipe->get_query_result(dev->pipe, a->query, true, &r)) {
			seen = a->counts ? r.u64 : r.b;
		}
		for (unsigned k = 0; k < i && !again; k++) {
			again = dev->asks[k].buffer == b && dev->asks[k].offset == a->offset && dev->asks[k].pass == a->pass;
		}
		uint8_t *const places[] = { b->source != NULL ? buffer_cpu(b) : NULL, b->map };
		for (unsigned k = 0; k < ARRAY_SIZE(places); k++) {
			if (places[k] != NULL) {
				uint64_t had = 0;
				if (again) {
					memcpy(&had, places[k] + a->offset, sizeof(had));
				}
				had += seen;
				memcpy(places[k] + a->offset, &had, sizeof(had));
			}
		}
		if (dev->num_free_asks[a->counts] < ARRAY_SIZE(dev->free_asks[0])) {
			dev->free_asks[a->counts][dev->num_free_asks[a->counts]++] = a->query;
		} else {
			dev->pipe->destroy_query(dev->pipe, a->query);
		}
		if (dev->seen_said++ == 0) {
			b2l_drm_note("mtl M2: [%d %s] the first visibility result: %llu at byte %llu of a buffer of %llu", (int)getpid(),
			    getprogname(), (unsigned long long)seen, (unsigned long long)a->offset, (unsigned long long)b->length);
		}
	}
	dev->num_asks = 0;
}

static int
cmdbuf_submit(struct b2l_mtl_cmdbuf *cb, uint64_t *gpu_us, uint64_t *left, char *why, size_t why_size)
{
	*left = 0;
	if (cb == NULL || cb->executed) {
		say(why, why_size, "%s", cb == NULL ? "no command buffer" : "already executed");
		return -1;
	}
	cb->executed = true;
	struct b2l_mtl_device *dev = cb->dev;
	struct pipe_context *pipe = dev->pipe;
	char first[160] = "";
	device_worked(dev);
	struct encoder_state *st = calloc(1, sizeof(*st));
	if (st == NULL) {
		say(why, why_size, "out of memory");
		return -1;
	}
	/* Boot 91: a gap of 0.5 s or more since the last command buffer, and
	 * what this layer did in it (stall_add). Gaps over 30 s with little work
	 * are the screen at rest; at most 80 lines. */
	static uint64_t last_done_us;
	static unsigned stalls_noted;
	const uint64_t arrived = now_us();
	uint64_t c[STALL_KINDS], u[STALL_KINDS], work = 0;
	for (unsigned k = 0; k < STALL_KINDS; k++) {
		c[k] = __atomic_exchange_n(&stall_count[k], 0, __ATOMIC_RELAXED);
		u[k] = __atomic_exchange_n(&stall_us[k], 0, __ATOMIC_RELAXED);
		work += k == STALL_PIPELINE_LOCK ? 0 : u[k];
	}
	const uint64_t gap = last_done_us != 0 ? arrived - last_done_us : 0;
	if (gap >= 500000 && (gap <= 30000000 || work >= 100000) &&
	    __atomic_add_fetch(&stalls_noted, 1, __ATOMIC_RELAXED) <= 80) {
		b2l_drm_note("mtl M4: [%d %s] %llu ms without a command buffer; in it pipelines %llu in %llu ms (%llu ms waiting for "
		    "the device), textures %llu in %llu ms, replaceRegion %llu in %llu ms, buffers %llu in %llu ms, "
		    "functions %llu in %llu ms", (int)getpid(), getprogname(),
		    (unsigned long long)(gap / 1000), (unsigned long long)c[STALL_PIPELINE],
		    (unsigned long long)(u[STALL_PIPELINE] / 1000), (unsigned long long)(u[STALL_PIPELINE_LOCK] / 1000),
		    (unsigned long long)c[STALL_TEXTURE], (unsigned long long)(u[STALL_TEXTURE] / 1000),
		    (unsigned long long)c[STALL_UPLOAD], (unsigned long long)(u[STALL_UPLOAD] / 1000),
		    (unsigned long long)c[STALL_BUFFER], (unsigned long long)(u[STALL_BUFFER] / 1000),
		    (unsigned long long)c[STALL_FUNCTION], (unsigned long long)(u[STALL_FUNCTION] / 1000));
	}
	pthread_mutex_lock(&dev->lock);
	uint64_t t0 = now_us();
	/* M4: textures on buffers take what the CPU wrote there since. */
	struct b2l_mtl_texture *linear[LINEAR_MAX];
	bool linear_written[LINEAR_MAX];
	struct b2l_mtl_buffer *on_surfaces[SURFACE_BUFFERS];
	unsigned surfaces = 0;
	dev->serial++;
	/* Boot 99: shared (NoCopy) buffers the GPU reads, in step with their memory. */
	util_dynarray_foreach(&cb->ops, struct op, sop) {
		if (sop->kind == OP_SET_BUFFER || sop->kind == OP_DRAW || sop->kind == OP_INDIRECT) {
			struct b2l_mtl_buffer *b = sop->kind == OP_DRAW ? sop->u.draw.index_buffer :
			    sop->kind == OP_INDIRECT ? sop->u.indirect.buffer : sop->u.bind.buffer;
			if (b != NULL && b->in_step != dev->serial) {   /* once, however often it is bound */
				b->in_step = dev->serial;
				buffer_refresh(b);
				if (b->on_surface && surfaces < SURFACE_BUFFERS) {
					on_surfaces[surfaces++] = b;
				}
			}
		} else if (sop->kind == OP_COPY_BUFFER) {
			buffer_refresh(sop->u.copy_buffer.from);
			buffer_refresh(sop->u.copy_buffer.to);  /* round 144: whole, as what is given back is one range */
			buffer_ready(sop->u.copy_buffer.to);
		} else if (sop->kind == OP_FILL_BUFFER) {
			buffer_refresh(sop->u.fill.buffer);
			buffer_ready(sop->u.fill.buffer);
		}
	}
	const unsigned linears = linear_collect(cb, linear, linear_written);
	if (linears > dev->linear_most) {
		dev->linear_most = linears;
	}
	for (unsigned i = 0; i < linears; i++) {
		linear_sync(linear[i], false);
		linear[i]->in_step = dev->serial;
	}
	shadows_refresh(dev, cb, st);
	const struct b2l_mtl_pass_desc *pass = NULL;    /* the one that is open */
	uint32_t passes = 0;
	dev->gpu_wrote = false;
	struct pass_timing timing;
	memset(&timing, 0, sizeof(timing));
	timing.on = b2l_drm_talks() && b2l_pass_clock_pick(&pass_clock, now_us());      /* round 131; 174: when asked for */
	util_dynarray_foreach(&cb->ops, struct op, op) {
		struct pipe_box box;
		switch (op->kind) {
		case OP_PASS_BEGIN:
			surface_buffers_meet(dev, on_surfaces, surfaces);
			pass_timing_before(dev, &timing);
			exec_pass_begin(cb, st, op->u.pass, op, first[0] == 0 ? first : NULL, sizeof(first));
			pass = op->u.pass;
			passes++;
			pass_timing_begin(&timing, st, pass);
			break;
		case OP_PASS_END:
			seen_end(dev);
			if (pass != NULL) {
				exec_pass_end(dev, pass);
				pass_timing_end(dev, &timing);
				pass = NULL;
			}
			st->in_pass = false;
			break;
		case OP_SET_PIPELINE:
		case OP_SET_BUFFER:
		case OP_SET_BUFFER_OFFSET:
		case OP_SET_BYTES:
		case OP_SET_TEXTURE:
		case OP_SET_SAMPLER:
		case OP_SET_VIEWPORT:
		case OP_SET_SCISSOR:
		case OP_SET_RASTER:
		case OP_SET_DEPTH_STENCIL:
		case OP_SET_STENCIL_REF:
		case OP_SET_BLEND_COLOR:
			exec_state(st, op);
			break;
		case OP_SET_VISIBILITY:
			if (pass != NULL) {
				seen_set(dev, op->u.visibility.buffer, op->u.visibility.mode, op->u.visibility.offset, passes);
			}
			break;
		case OP_INDIRECT:
			if (op + 1 < (struct op *)util_dynarray_end(&cb->ops) && (op[1].kind == OP_DRAW || op[1].kind == OP_DISPATCH)) {
				exec_indirect(dev, op, op + 1, first, sizeof(first));
			}
			break;
		case OP_DRAW: {
			const uint64_t d0 = now_us();
			exec_draws(dev, st, &op->u.draw, first, sizeof(first));
			pass_timing_draw(&timing, st);
			if (st->pipeline != NULL && (st->pipeline->bind[B2L_MTL_VERTEX].ssbo_written |
			    st->pipeline->bind[B2L_MTL_FRAGMENT].ssbo_written) != 0) {
				gpu_wrote_buffer(dev);
				for (unsigned s = B2L_MTL_VERTEX; s <= B2L_MTL_FRAGMENT; s++) {
					gpu_wrote_these(dev, st->buffers[s], st->pipeline->bind[s].ssbo_written);
				}
			}
			dev->draw_us += now_us() - d0;
			slow_draw(st, now_us() - d0);
			break;
		}
		case OP_COMPUTE_BEGIN:
			surface_buffers_meet(dev, on_surfaces, surfaces);
			exec_state(st, op);
			break;
		case OP_COMPUTE_END:
		case OP_SET_COMPUTE_PIPELINE:
		case OP_SET_THREADGROUP_MEMORY:
			exec_state(st, op);
			break;
		case OP_DISPATCH:
			exec_dispatch(dev, st, op, first, sizeof(first));
			if (st->compute != NULL && st->compute->bind.ssbo_written != 0) {
				gpu_wrote_buffer(dev);
				gpu_wrote_these(dev, st->buffers[B2L_MTL_COMPUTE], st->compute->bind.ssbo_written);
			}
			break;
		case OP_COPY_BUFFER:
			if (op->u.copy_buffer.from->res == NULL || op->u.copy_buffer.to->res == NULL) {
				break;          /* round 116: no GPU copy could be made (logged by buffer_ready) */
			}
			if (op->u.copy_buffer.from_offset + op->u.copy_buffer.size > op->u.copy_buffer.from->length ||
			    op->u.copy_buffer.to_offset + op->u.copy_buffer.size > op->u.copy_buffer.to->length) {
				if (first[0] == 0) {
					say(first, sizeof(first), "copyFromBuffer: outside a buffer");
				}
				break;
			}
			u_box_1d((unsigned)op->u.copy_buffer.from_offset, (unsigned)op->u.copy_buffer.size, &box);
			pipe->resource_copy_region(pipe, op->u.copy_buffer.to->res, 0, (unsigned)op->u.copy_buffer.to_offset,
			    0, 0, op->u.copy_buffer.from->res, 0, &box);
			buffer_wrote(op->u.copy_buffer.to, op->u.copy_buffer.to_offset,
			    op->u.copy_buffer.to_offset + op->u.copy_buffer.size);
			gpu_wrote_buffer(dev);
			break;
		case OP_FILL_BUFFER:
			if (op->u.fill.buffer->res == NULL) {
				break;          /* round 116: no GPU copy could be made (logged by buffer_ready) */
			}
			if (op->u.fill.offset + op->u.fill.length > op->u.fill.buffer->length) {
				if (first[0] == 0) {
					say(first, sizeof(first), "fillBuffer: outside the buffer");
				}
				break;
			}
			pipe->clear_buffer(pipe, op->u.fill.buffer->res, (unsigned)op->u.fill.offset,
			    (unsigned)op->u.fill.length, &op->u.fill.value, 1);
			buffer_wrote(op->u.fill.buffer, op->u.fill.offset, op->u.fill.offset + op->u.fill.length);
			gpu_wrote_buffer(dev);
			break;
		case OP_COPY_TEXTURE: {
			struct b2l_mtl_texture *from = op->u.copy_texture.from, *to = op->u.copy_texture.to;
			texture_box(from, &op->u.copy_texture.region, op->u.copy_texture.from_slice, &box);
			unsigned z = to->res->target == PIPE_TEXTURE_3D ? op->u.copy_texture.to_z : op->u.copy_texture.to_slice;
			if (to->res->target != PIPE_TEXTURE_3D) {
				z += to->first_layer;
			}
			pipe->resource_copy_region(pipe, to->res, texture_level(to, op->u.copy_texture.to_level),
			    op->u.copy_texture.to_x, op->u.copy_texture.to_y, z, from->res,
			    texture_level(from, op->u.copy_texture.from_level), &box);
			shadow_drawn(dev, to->res);
			plane_drawn(dev, to);
			break;
		}
		case OP_BUFFER_TO_TEXTURE:
		case OP_TEXTURE_TO_BUFFER:
			exec_buffer_texture(cb, op);
			if (op->kind == OP_BUFFER_TO_TEXTURE && op->u.buffer_texture.texture != NULL) {
				shadow_drawn(dev, op->u.buffer_texture.texture->res);
				plane_drawn(dev, op->u.buffer_texture.texture);
			} else if (op->kind == OP_TEXTURE_TO_BUFFER) {
				gpu_wrote_buffer(dev);
			}
			break;
		case OP_GENERATE_MIPMAPS:
			exec_mipmaps(dev, op->u.resource.texture, first, sizeof(first));
			break;
		case OP_UNSUPPORTED:
			if (first[0] == 0) {
				say(first, sizeof(first), "not implemented yet: %s", op->u.what);
			}
			break;
		}
	}
	seen_end(dev);
	turned_write(cb, st, first[0] == 0 ? first : NULL, sizeof(first));
	const uint64_t t_wait = now_us();
	bool writes_linear = shadows_to_give(dev);
	for (unsigned i = 0; i < linears; i++) {
		writes_linear |= linear_written[i];
	}
	*left = work_leave(dev, writes_linear, timing.on, first[0] != 0);
	if (*left == 0) {
		settle(dev);
	}
	/* round 131: a timed command buffer's waits at its passes are waits, not encoding */
	execute_summary(dev, t_wait - t0 - timing.waited_us, now_us() - t_wait + timing.waited_us, st->draws,
	    util_dynarray_num_elements(&cb->ops, struct op));
	pass_timing_done(&timing, t_wait - t0 - timing.waited_us);
	last_done_us = now_us();
	buffers_give_back(dev);
	seen_give(dev);
	for (unsigned i = 0; i < linears; i++) {
		if (linear_written[i]) {
			linear_sync(linear[i], true);   /* the GPU is done: back into the buffer */
		}
	}
	shadows_give_back(dev);
	planes_told(dev);
	if (st->draws != 0) {
		unbind_all(dev);
	}
	unaligned_forget(dev);
	free(st);
	/* Let go of the surfaces: the context keeps its own references in its
	 * framebuffer state until it is replaced. */
	struct pipe_framebuffer_state none;
	memset(&none, 0, sizeof(none));
	pipe->set_framebuffer_state(pipe, &none);
	util_dynarray_foreach(&cb->surfaces, struct pipe_surface *, s) {
		pipe_surface_reference(s, NULL);
	}
	util_dynarray_clear(&cb->surfaces);
	uint64_t took = now_us() - t0;
	pthread_mutex_unlock(&dev->lock);
	gone_take(dev);         /* what others let go of meanwhile */
	if (gpu_us != NULL) {
		*gpu_us = took;
	}
	if (first[0] != 0) {
		say(why, why_size, "%s", first);
		return 1;
	}
	return 0;
}

static int
cmdbuf_execute(struct b2l_mtl_cmdbuf *cb, uint64_t *gpu_us, char *why, size_t why_size)
{
	uint64_t left;
	const int result = cmdbuf_submit(cb, gpu_us, &left, why, why_size);
	if (left != 0) {
		work_wait(left);
	}
	return result;
}

static void
cmdbuf_release(struct b2l_mtl_cmdbuf *cb)
{
	obj_unref(cb);
}

/* ---- the table ---- */

static const struct b2l_mtl_api api = {
	.version = B2L_MTL_API_VERSION,
	.device_open = device_open,
	.device_max_texture_2d = device_max_texture_2d,
	.buffer_new = buffer_new,
	.buffer_contents = buffer_contents,
	.buffer_share = buffer_share,
	.buffer_length = buffer_length,
	.buffer_release = buffer_release,
	.texture_new = texture_new,
	.texture_from_iosurface = texture_from_iosurface,
	.texture_replace = texture_replace,
	.texture_get = texture_get,
	.texture_allocated_size = texture_allocated_size,
	.texture_release = texture_release,
	.sampler_new = sampler_new,
	.sampler_release = sampler_release,
	.depth_stencil_new = depth_stencil_new,
	.depth_stencil_release = depth_stencil_release,
	.library_open = library_open,
	.library_new_data = library_new_data,
	.library_count = library_count,
	.library_name = library_name,
	.library_find = library_find,
	.library_release = library_release,
	.function_new = function_new,
	.function_stage = function_stage,
	.function_name = function_name,
	.function_release = function_release,
	.render_pipeline_new = render_pipeline_new,
	.render_pipeline_release = render_pipeline_release,
	.cmdbuf_new = cmdbuf_new,
	.cmdbuf_pass_begin = cmdbuf_pass_begin,
	.cmdbuf_pass_end = cmdbuf_pass_end,
	.cmdbuf_copy_buffer = cmdbuf_copy_buffer,
	.cmdbuf_fill_buffer = cmdbuf_fill_buffer,
	.cmdbuf_copy_texture = cmdbuf_copy_texture,
	.cmdbuf_copy_buffer_to_texture = cmdbuf_copy_buffer_to_texture,
	.cmdbuf_copy_texture_to_buffer = cmdbuf_copy_texture_to_buffer,
	.cmdbuf_unsupported = cmdbuf_unsupported,
	.cmdbuf_execute = cmdbuf_execute,
	.cmdbuf_release = cmdbuf_release,
	.cmdbuf_set_pipeline = cmdbuf_set_pipeline,
	.cmdbuf_set_buffer = cmdbuf_set_buffer,
	.cmdbuf_set_buffer_offset = cmdbuf_set_buffer_offset,
	.cmdbuf_set_bytes = cmdbuf_set_bytes,
	.cmdbuf_set_texture = cmdbuf_set_texture,
	.cmdbuf_set_sampler = cmdbuf_set_sampler,
	.cmdbuf_set_viewport = cmdbuf_set_viewport,
	.cmdbuf_set_scissor = cmdbuf_set_scissor,
	.cmdbuf_set_raster = cmdbuf_set_raster,
	.cmdbuf_set_depth_stencil = cmdbuf_set_depth_stencil,
	.cmdbuf_set_stencil_ref = cmdbuf_set_stencil_ref,
	.cmdbuf_set_blend_color = cmdbuf_set_blend_color,
	.cmdbuf_draw = cmdbuf_draw,
	.compute_pipeline_new = compute_pipeline_new,
	.compute_pipeline_release = compute_pipeline_release,
	.cmdbuf_compute_begin = cmdbuf_compute_begin,
	.cmdbuf_compute_end = cmdbuf_compute_end,
	.cmdbuf_set_compute_pipeline = cmdbuf_set_compute_pipeline,
	.cmdbuf_set_threadgroup_memory = cmdbuf_set_threadgroup_memory,
	.cmdbuf_dispatch = cmdbuf_dispatch,
	.texture_view_new = texture_view_new,
	.cmdbuf_generate_mipmaps = cmdbuf_generate_mipmaps,
	.texture_from_buffer = texture_from_buffer,
	.buffer_new_shared = buffer_new_shared,
	.texture_label = texture_label,
	.alive_bytes = alive_bytes,
	.buffer_address = buffer_address,
	.texture_handle = texture_handle,
	.sampler_handle = sampler_handle,
	.function_argument_buffer = function_argument_buffer,
	.buffer_on_release = buffer_on_release,
	.cmdbuf_submit = cmdbuf_submit,
	.work_wait = work_wait,
	.function_library = function_library,
	.function_arguments_off = function_arguments_off,
	.function_constant = function_constant,
	.function_linked = function_linked,
	.function_signature = function_signature,
	.cmdbuf_set_visibility = cmdbuf_set_visibility,
	.cmdbuf_indirect = cmdbuf_indirect,
	.buffer_on_surface = buffer_on_surface,
};

/* Versions 3 and 4 (M4) only add to the end of version 2's table, so a
 * plug-in that asks for 2 or 3 is given the same table. */
B2L_EXPORT const struct b2l_mtl_api *
b2l_mtl_api(uint32_t version)
{
	return version == B2L_MTL_API_VERSION ? &api : NULL;     /* versions 8 to 10 changed a structure, 11 to 19 add to the end */
}
