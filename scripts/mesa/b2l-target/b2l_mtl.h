// SPDX-License-Identifier: MIT
/*
 * S10 port: the C interface between B2LMetal.bundle (userspace/b2l-metal.c,
 * Objective-C on the runtime) and libb2l-mesa (b2l_mtl.c, Gallium over
 * Panfrost). Metal milestone M2 (docs/metal-on-panfrost.md).
 *
 * The plug-in reads Metal's own descriptor objects and fills these plain
 * structures; libb2l-mesa never sees an Objective-C object. One dlsym:
 * b2l_mtl_api() gives the table below. Enumerations are Metal's own numbers
 * (MTLPixelFormat, MTLLoadAction, ...), converted on the Mesa side.
 *
 * Objects are reference counted: every *_new gives one reference, *_release
 * drops one, and a command buffer holds its own on what it records.
 * Everything a device does on the GPU is serialised under that device's lock
 * (one Gallium context per device).
 *
 * Version 2 (M2b): the render encoder's state and draws.
 */
#ifndef B2L_MTL_H
#define B2L_MTL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_MTL_API_VERSION 19     /* 11: what argument buffers hold; 12: buffer_on_release; 13: cmdbuf_submit; 14: reflection;
                                    * 15: function_constant, function_linked; 16: function_signature; 17: cmdbuf_set_visibility;
                                    * 18: cmdbuf_indirect; 19: buffer_on_surface */

#define B2L_MTL_MAX_COLORS     8
#define B2L_MTL_MAX_ATTRIBUTES 31
#define B2L_MTL_MAX_BUFFERS    31
#define B2L_MTL_MOST_ARGUMENTS 256
#define B2L_MTL_MAX_TEXTURES   32
#define B2L_MTL_MAX_SAMPLERS   16

/* What a [[stitchable]] function takes and returns (struct air_signature of nir_air.h: the numbers are Metal's own). */
#define B2L_MTL_NO_TYPE UINT32_MAX
struct b2l_mtl_signature_type {
	const char *name;                       /* a struct's */
	uint32_t data_type;                     /* MTLDataType */
	uint32_t size, align;
	uint32_t element;                       /* which of the types, for an array, a pointer and a texture */
	uint32_t count;                         /* an array's */
	uint32_t first_field, num_fields;       /* a struct's */
	uint32_t texture_type, access;          /* MTLTextureType, MTLBindingAccess */
	uint32_t depth;
};
struct b2l_mtl_signature_field {
	const char *name;
	uint32_t offset, type;
};
struct b2l_mtl_signature {
	struct b2l_mtl_signature_type *types;
	struct b2l_mtl_signature_field *fields;
	uint32_t num_types, num_fields;
	uint32_t first_argument, num_arguments; /* in `fields` */
	uint32_t returns;                       /* B2L_MTL_NO_TYPE: nothing */
};

/* Shader stages of the encoders' set* calls. */
#define B2L_MTL_VERTEX   0
#define B2L_MTL_FRAGMENT 1
#define B2L_MTL_COMPUTE  2
#define B2L_MTL_STAGES   3

/* cmdbuf_set_raster's `which`: MTLCullMode, MTLWinding, MTLTriangleFillMode,
 * MTLDepthClipMode. */
#define B2L_MTL_CULL       0
#define B2L_MTL_WINDING    1
#define B2L_MTL_FILL       2
#define B2L_MTL_DEPTH_CLIP 3
#define B2L_MTL_DEPTH_BIAS 4    /* to 6 (round 122): units, slope scale and clamp, the bits of a float */

struct b2l_mtl_device;
struct b2l_mtl_buffer;
struct b2l_mtl_texture;
struct b2l_mtl_sampler;
struct b2l_mtl_depth_stencil;
struct b2l_mtl_library;
struct b2l_mtl_function;
struct b2l_mtl_render_pipeline;
struct b2l_mtl_compute_pipeline;
struct b2l_mtl_cmdbuf;

struct b2l_mtl_texture_desc {
	uint32_t type;                  /* MTLTextureType */
	uint32_t pixel_format;          /* MTLPixelFormat */
	uint32_t width, height, depth;
	uint32_t mip_levels, array_length, sample_count;
	uint32_t usage;                 /* MTLTextureUsage */
	uint32_t storage_mode;          /* MTLStorageMode */
	uint32_t swizzle;               /* MTLTextureSwizzleChannels, see below; 0: none given */
	uint32_t rotation;              /* round 136: MTLTextureRotation, quarter turns (b2l_turn.h); 0: none */
};

/*
 * Round 130: MTLTextureSwizzleChannels, the channel a shader gets for each of
 * red, green, blue and alpha when it reads the texture: a byte each, red in
 * the lowest, with MTLTextureSwizzle's values (0 zero, 1 one, 2 red, 3 green,
 * 4 blue, 5 alpha). A descriptor has one (setSwizzle:) and a view can be
 * made with one. Until boot 130 neither was looked at: RenderBox, which
 * draws SwiftUI and the widgets, sets one on its descriptors.
 * A view's is taken over its parent's: what the view calls red is what the
 * parent gives for the channel the view names, so a view made without one
 * reads as its parent does.
 */
#define B2L_MTL_SWIZZLE_IDENTITY 0x05040302u

static inline uint32_t
b2l_mtl_swizzle_over(uint32_t base, uint32_t view)
{
	if (base == 0) {
		base = B2L_MTL_SWIZZLE_IDENTITY;
	}
	if (view == 0) {
		view = B2L_MTL_SWIZZLE_IDENTITY;
	}
	uint32_t out = 0;
	for (unsigned c = 0; c < 4; c++) {
		uint32_t v = view >> (8 * c) & 0xff;
		if (v > 5) {
			v = 2 + c;              /* not a value of MTLTextureSwizzle: the channel itself */
		}
		uint32_t b = v < 2 ? v : (base >> (8 * (v - 2)) & 0xff);
		if (b > 5) {
			b = v;
		}
		out |= b << (8 * c);
	}
	return out;
}

struct b2l_mtl_region {
	uint32_t x, y, z, width, height, depth;
};

struct b2l_mtl_sampler_desc {
	uint32_t min_filter, mag_filter, mip_filter;    /* MTLSamplerMinMagFilter, MTLSamplerMipFilter */
	uint32_t address[3];                            /* MTLSamplerAddressMode s, t, r */
	uint32_t compare;                               /* MTLCompareFunction */
	uint32_t border;                                /* MTLSamplerBorderColor */
	uint32_t max_anisotropy;
	bool normalized;
	float lod_min, lod_max;
};

struct b2l_mtl_stencil_desc {
	uint32_t compare, fail, depth_fail, pass;       /* MTLCompareFunction, MTLStencilOperation */
	uint32_t read_mask, write_mask;
};

struct b2l_mtl_depth_stencil_desc {
	uint32_t depth_compare;                         /* MTLCompareFunction */
	bool depth_write;
	bool stencil;                                   /* either face has a stencil descriptor */
	struct b2l_mtl_stencil_desc front, back;
};

/* A function constant's value as Metal gives it: by index or by name, its
 * MTLDataType and the bytes of its value (at most 8 are used). */
struct b2l_mtl_constant {
	int32_t index;                  /* -1: given by name */
	const char *name;
	uint32_t data_type;             /* MTLDataType */
	uint8_t bytes[16];
	uint32_t size;
};

/* A function constant as its function declares it. */
struct b2l_mtl_constant_decl {
	const char *name, *type;        /* "enable_texture_2d", "bool"; as long as the function lives */
	uint32_t index;
	bool required;                  /* the shader never asks whether it was given */
};

struct b2l_mtl_color_desc {
	uint32_t pixel_format;          /* MTLPixelFormatInvalid (0): no attachment */
	bool blend;
	uint32_t rgb_op, alpha_op;      /* MTLBlendOperation */
	uint32_t src_rgb, dst_rgb, src_alpha, dst_alpha;        /* MTLBlendFactor */
	uint32_t write_mask;            /* MTLColorWriteMask */
};

struct b2l_mtl_render_pipeline_desc {
	struct b2l_mtl_function *vertex, *fragment;
	struct b2l_mtl_color_desc color[B2L_MTL_MAX_COLORS];
	uint32_t depth_format, stencil_format;          /* MTLPixelFormat */
	uint32_t sample_count;
	uint32_t topology_class;                        /* MTLPrimitiveTopologyClass */
	bool alpha_to_coverage;
	bool rasterization;
	bool vertex_descriptor;                         /* the descriptor gave one */
	struct {
		uint32_t format;                        /* MTLVertexFormat; 0: not described */
		uint32_t offset, buffer;
	} attribute[B2L_MTL_MAX_ATTRIBUTES];
	struct {
		uint32_t stride, step_function, step_rate;
	} layout[B2L_MTL_MAX_BUFFERS];
	/* S10 port, M2c: the descriptor's label (last, so that an older library
	 * reads the fields before it unchanged). */
	char label[48];
};

/* What making a pipeline took, for the log. */
struct b2l_mtl_pipeline_report {
	uint32_t translate_ms;          /* AIR to NIR, for the functions not yet translated */
	uint32_t compile_ms;            /* Panfrost's shader CSOs (Bifrost, default variant) */
	uint32_t vs_instructions, fs_instructions;      /* NIR after the frontend's clean-up */
	uint32_t varyings_linked, varyings_unmatched;   /* fragment inputs matched by name */
	uint32_t attributes;                            /* vertex elements made */
};

struct b2l_mtl_compute_report {
	uint32_t translate_ms, compile_ms, instructions;
	uint32_t max_threads;                   /* Panfrost's limit for one threadgroup */
	uint32_t simd_width;                    /* its preferred SIMD size */
	uint32_t threadgroup_bytes;             /* static threadgroup memory */
};

struct b2l_mtl_attachment {
	struct b2l_mtl_texture *texture;        /* NULL: none */
	uint32_t level, slice, depth_plane;
	uint32_t load, store;                   /* MTLLoadAction, MTLStoreAction */
	double clear[4];                        /* colour; clear[0] is the depth of a depth attachment */
	uint32_t clear_stencil;
	/* version 8 (round 122): where MTLStoreActionMultisampleResolve puts the
	 * one sample the texture's samples come to; NULL: nowhere */
	struct b2l_mtl_texture *resolve;
	uint32_t resolve_level, resolve_slice, resolve_depth_plane;
};

struct b2l_mtl_pass_desc {
	struct b2l_mtl_attachment color[B2L_MTL_MAX_COLORS];
	struct b2l_mtl_attachment depth, stencil;
	uint32_t width, height;                 /* renderTargetWidth/Height, 0 when not set */
};

/* MTLViewport: the origin at the top left, in pixels; depth near and far. */
struct b2l_mtl_viewport {
	double x, y, width, height, znear, zfar;
};

/* A draw: MTLPrimitiveType; vertices start..start+count, or count indices of
 * index_buffer (MTLIndexType 0 = 16-bit, 1 = 32-bit) from index_offset. */
struct b2l_mtl_draw {
	uint32_t primitive;
	uint32_t start, count, instances, base_instance;
	int32_t base_vertex;
	struct b2l_mtl_buffer *index_buffer;    /* NULL: not indexed */
	uint32_t index_type;
	uint64_t index_offset;
};

/* What a member of an argument buffer is. */
enum {
	B2L_MTL_ARGUMENT_VALUE = 0,             /* a number, in the set itself */
	B2L_MTL_ARGUMENT_BUFFER,
	B2L_MTL_ARGUMENT_TEXTURE,
	B2L_MTL_ARGUMENT_SAMPLER,
	B2L_MTL_ARGUMENT_SET,                   /* a pointer to another set */
	B2L_MTL_ARGUMENT_OTHER,                 /* a pipeline, a function table...: nothing here fills it */
};

/* A member of an argument buffer: from [[id(id)]], `count` in a row, each at `stride` bytes from the one before. */
struct b2l_mtl_argument_member {
	uint32_t id, count, offset, stride, size, kind;
};

/* One function a pipeline links to its shader: what the shader calls it, and what it is. */
struct b2l_mtl_linked {
	const char *name;
	struct b2l_mtl_function *function;
};
#define B2L_MTL_MOST_LINKED 16

struct b2l_mtl_api {
	uint32_t version;

	/* The device: Panfrost's screen (the one the EAGL layer uses in its
	 * process) and a context of its own. NULL with the reason in why. */
	struct b2l_mtl_device *(*device_open)(char *why, size_t why_size);
	uint32_t (*device_max_texture_2d)(struct b2l_mtl_device *device);

	/* Buffers: GPU memory mapped once for the CPU, for good (contents). */
	struct b2l_mtl_buffer *(*buffer_new)(struct b2l_mtl_device *device, uint64_t length, const void *bytes,
	    char *why, size_t why_size);
	void *(*buffer_contents)(struct b2l_mtl_buffer *buffer);
	uint64_t (*buffer_length)(struct b2l_mtl_buffer *buffer);
	void (*buffer_release)(struct b2l_mtl_buffer *buffer);

	/* Textures; from an IOSurface (IOSurfaceRef) the surface's own memory. */
	struct b2l_mtl_texture *(*texture_new)(struct b2l_mtl_device *device, const struct b2l_mtl_texture_desc *desc,
	    char *why, size_t why_size);
	struct b2l_mtl_texture *(*texture_from_iosurface)(struct b2l_mtl_device *device,
	    const struct b2l_mtl_texture_desc *desc, void *iosurface, uint32_t plane, char *why, size_t why_size);
	void (*texture_replace)(struct b2l_mtl_texture *texture, const struct b2l_mtl_region *region, uint32_t level,
	    uint32_t slice, const void *bytes, uint64_t bytes_per_row, uint64_t bytes_per_image);
	void (*texture_get)(struct b2l_mtl_texture *texture, const struct b2l_mtl_region *region, uint32_t level,
	    uint32_t slice, void *bytes, uint64_t bytes_per_row, uint64_t bytes_per_image);
	uint64_t (*texture_allocated_size)(struct b2l_mtl_texture *texture);
	void (*texture_release)(struct b2l_mtl_texture *texture);

	struct b2l_mtl_sampler *(*sampler_new)(struct b2l_mtl_device *device, const struct b2l_mtl_sampler_desc *desc);
	void (*sampler_release)(struct b2l_mtl_sampler *sampler);

	struct b2l_mtl_depth_stencil *(*depth_stencil_new)(struct b2l_mtl_device *device,
	    const struct b2l_mtl_depth_stencil_desc *desc);
	void (*depth_stencil_release)(struct b2l_mtl_depth_stencil *state);

	/* Libraries: a .metallib (fat or thin) from a file, mapped, or from bytes,
	 * copied. Stages are Mesa's gl_shader_stage numbers (0 vertex, 4 fragment,
	 * 5 compute), -1 unknown. */
	struct b2l_mtl_library *(*library_open)(struct b2l_mtl_device *device, const char *path, char *why,
	    size_t why_size);
	struct b2l_mtl_library *(*library_new_data)(struct b2l_mtl_device *device, const void *bytes, size_t size,
	    char *why, size_t why_size);
	uint32_t (*library_count)(struct b2l_mtl_library *library);
	const char *(*library_name)(struct b2l_mtl_library *library, uint32_t index);
	int32_t (*library_find)(struct b2l_mtl_library *library, const char *name);
	void (*library_release)(struct b2l_mtl_library *library);

	/* A function: one entry of a library with the constants given to it;
	 * translated when a pipeline first needs it. */
	struct b2l_mtl_function *(*function_new)(struct b2l_mtl_library *library, uint32_t index,
	    const struct b2l_mtl_constant *constants, uint32_t count, char *why, size_t why_size);
	int32_t (*function_stage)(struct b2l_mtl_function *function);
	const char *(*function_name)(struct b2l_mtl_function *function);
	void (*function_release)(struct b2l_mtl_function *function);

	/* A render pipeline: both functions translated, linked by varying name,
	 * and made into Panfrost's shader, blend and vertex element CSOs. */
	struct b2l_mtl_render_pipeline *(*render_pipeline_new)(struct b2l_mtl_device *device,
	    const struct b2l_mtl_render_pipeline_desc *desc, struct b2l_mtl_pipeline_report *report, char *why,
	    size_t why_size);
	void (*render_pipeline_release)(struct b2l_mtl_render_pipeline *pipeline);

	/* Command buffers: recorded on any thread, executed in order by
	 * cmdbuf_execute (the GPU's work is finished when it returns). */
	struct b2l_mtl_cmdbuf *(*cmdbuf_new)(struct b2l_mtl_device *device);
	void (*cmdbuf_pass_begin)(struct b2l_mtl_cmdbuf *cmdbuf, const struct b2l_mtl_pass_desc *desc);
	void (*cmdbuf_pass_end)(struct b2l_mtl_cmdbuf *cmdbuf);
	void (*cmdbuf_copy_buffer)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_buffer *from, uint64_t from_offset,
	    struct b2l_mtl_buffer *to, uint64_t to_offset, uint64_t size);
	void (*cmdbuf_fill_buffer)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_buffer *buffer, uint64_t offset,
	    uint64_t length, uint8_t value);
	void (*cmdbuf_copy_texture)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_texture *from, uint32_t from_slice,
	    uint32_t from_level, const struct b2l_mtl_region *from_region, struct b2l_mtl_texture *to,
	    uint32_t to_slice, uint32_t to_level, uint32_t to_x, uint32_t to_y, uint32_t to_z);
	void (*cmdbuf_copy_buffer_to_texture)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_buffer *from,
	    uint64_t offset, uint64_t bytes_per_row, uint64_t bytes_per_image, const struct b2l_mtl_region *region,
	    struct b2l_mtl_texture *to, uint32_t slice, uint32_t level);
	void (*cmdbuf_copy_texture_to_buffer)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_texture *from,
	    uint32_t slice, uint32_t level, const struct b2l_mtl_region *region, struct b2l_mtl_buffer *to,
	    uint64_t offset, uint64_t bytes_per_row, uint64_t bytes_per_image);
	/* Notes a command the recorder could not express (logged at execution,
	 * the buffer's error). */
	void (*cmdbuf_unsupported)(struct b2l_mtl_cmdbuf *cmdbuf, const char *what);
	/* 0 when everything ran; otherwise the first error is in why. gpu_us:
	 * the time from the first submission to the end. */
	int (*cmdbuf_execute)(struct b2l_mtl_cmdbuf *cmdbuf, uint64_t *gpu_us, char *why, size_t why_size);
	void (*cmdbuf_release)(struct b2l_mtl_cmdbuf *cmdbuf);

	/* Version 2: the render encoder (between cmdbuf_pass_begin and _end). Its
	 * state starts afresh with each pass, as Metal's encoders do: viewport and
	 * scissor the whole target, no cull, clockwise front faces, fill, depth
	 * clip, no depth-stencil state (no depth test), blend colour zero. */
	void (*cmdbuf_set_pipeline)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_render_pipeline *pipeline);
	void (*cmdbuf_set_buffer)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t stage, uint32_t index,
	    struct b2l_mtl_buffer *buffer, uint64_t offset);
	void (*cmdbuf_set_buffer_offset)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t stage, uint32_t index,
	    uint64_t offset);
	void (*cmdbuf_set_bytes)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t stage, uint32_t index, const void *bytes,
	    uint64_t length);
	void (*cmdbuf_set_texture)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t stage, uint32_t index,
	    struct b2l_mtl_texture *texture);
	void (*cmdbuf_set_sampler)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t stage, uint32_t index,
	    struct b2l_mtl_sampler *sampler);
	void (*cmdbuf_set_viewport)(struct b2l_mtl_cmdbuf *cmdbuf, const struct b2l_mtl_viewport *viewport);
	void (*cmdbuf_set_scissor)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t x, uint32_t y, uint32_t width,
	    uint32_t height);
	void (*cmdbuf_set_raster)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t which, uint32_t value);
	void (*cmdbuf_set_depth_stencil)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_depth_stencil *state);
	void (*cmdbuf_set_stencil_ref)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t front, uint32_t back);
	void (*cmdbuf_set_blend_color)(struct b2l_mtl_cmdbuf *cmdbuf, const float rgba[4]);
	void (*cmdbuf_draw)(struct b2l_mtl_cmdbuf *cmdbuf, const struct b2l_mtl_draw *draw);

	/* Compute: a pipeline of one kernel; an encoder between compute_begin and
	 * _end, whose buffers, bytes, textures (read, or written as images) and
	 * samplers are set with the calls above and stage B2L_MTL_COMPUTE. */
	struct b2l_mtl_compute_pipeline *(*compute_pipeline_new)(struct b2l_mtl_device *device,
	    struct b2l_mtl_function *function, struct b2l_mtl_compute_report *report, char *why, size_t why_size);
	void (*compute_pipeline_release)(struct b2l_mtl_compute_pipeline *pipeline);
	void (*cmdbuf_compute_begin)(struct b2l_mtl_cmdbuf *cmdbuf);
	void (*cmdbuf_compute_end)(struct b2l_mtl_cmdbuf *cmdbuf);
	void (*cmdbuf_set_compute_pipeline)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_compute_pipeline *pipeline);
	void (*cmdbuf_set_threadgroup_memory)(struct b2l_mtl_cmdbuf *cmdbuf, uint32_t index, uint32_t length);
	void (*cmdbuf_dispatch)(struct b2l_mtl_cmdbuf *cmdbuf, const uint32_t threadgroups[3],
	    const uint32_t threads_per_threadgroup[3]);

	/* A view of a texture: the same memory, another format of the same size
	 * per pixel, a type, a range of levels and of slices. */
	struct b2l_mtl_texture *(*texture_view_new)(struct b2l_mtl_texture *texture, uint32_t pixel_format,
	    uint32_t type, uint32_t first_level, uint32_t levels, uint32_t first_slice, uint32_t slices,
	    uint32_t swizzle, char *why, size_t why_size);

	/* Version 3 (M4). A blit: every level of the texture after its first
	 * made from the one before (generateMipmapsForTexture:). */
	void (*cmdbuf_generate_mipmaps)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_texture *texture);

	/* Version 4 (M4). A texture on a buffer's memory (newLinearTextureWith-
	 * Descriptor:offset:bytesPerRow:bytesPerImage:): one 2D level, kept in
	 * step with the buffer at each command buffer. NULL with the reason. */
	struct b2l_mtl_texture *(*texture_from_buffer)(struct b2l_mtl_buffer *buffer,
	    const struct b2l_mtl_texture_desc *desc, uint64_t offset, uint64_t bytes_per_row, char *why,
	    size_t why_size);

	/* Version 5 (boot 99). newBufferWithBytesNoCopy: the caller's memory is
	 * the buffer's contents from now on (the CPU reads and writes it there);
	 * the GPU's copy is brought in step before each command buffer using it. */
	void (*buffer_share)(struct b2l_mtl_buffer *buffer, const void *bytes);

	/* Version 6 (round 116). newBufferWithBytesNoCopy: the caller's memory is
	 * the buffer's contents from the start, and the GPU gets a copy only when
	 * it first uses the buffer as one (vertices, constants, storage, indices,
	 * a copy or a fill). A linear texture on it (texture_from_buffer) reads the
	 * caller's memory. NULL with the reason. */
	struct b2l_mtl_buffer *(*buffer_new_shared)(struct b2l_mtl_device *device, uint64_t length, const void *bytes,
	    char *why, size_t why_size);

	/* version 7 (round 121, boot 120): the texture's label, for the census of
	 * what is alive, and the bytes of every texture and buffer alive. */
	void (*texture_label)(struct b2l_mtl_texture *texture, const char *label);
	uint64_t (*alive_bytes)(void);

	/* Version 11 (round 143): the eight bytes that name a buffer (its first
	 * byte: add the offset), a texture and a sampler in an argument buffer
	 * (b2l_argbuf.h), the same as long as the object lives; 0: none. */
	uint64_t (*buffer_address)(struct b2l_mtl_buffer *buffer);
	uint64_t (*texture_handle)(struct b2l_mtl_texture *texture);
	uint64_t (*sampler_handle)(struct b2l_mtl_sampler *sampler);

	/* The set a function takes at Metal's buffer index `buffer`, or the one inside it that the ids of `path` lead
	 * to: how many members it has (the first `max` are written) and its size in bytes, as its shader has them.
	 * -1, with the reason in why, when the function has no set there. */
	int32_t (*function_argument_buffer)(struct b2l_mtl_function *function, uint32_t buffer, const uint32_t *path,
	    uint32_t steps, struct b2l_mtl_argument_member *members, uint32_t max, uint32_t *size, char *why,
	    size_t why_size);

	/* Version 12 (round 144). `over(context)` once, when nothing here looks at
	 * the buffer's memory any more: neither the buffer, nor a texture on it,
	 * nor a command buffer that uses either. Called with no lock held. */
	void (*buffer_on_release)(struct b2l_mtl_buffer *buffer, void (*over)(void *context), void *context);

	/* Version 13 (round 148, b2l_ahead.h). cmdbuf_execute, but the GPU may
	 * still be at it when it returns: then *left is not 0, and work_wait
	 * returns when it is finished. That is for a thread of its own: it takes
	 * no lock of the device. */
	int (*cmdbuf_submit)(struct b2l_mtl_cmdbuf *cmdbuf, uint64_t *gpu_us, uint64_t *left, char *why, size_t why_size);
	void (*work_wait)(uint64_t left);

	/* Version 14 (round 152, b2l_reflection.h). The library a function is of, thin, as long as the function lives;
	 * and which of its arguments (in the order of its metadata) the constants it was made with leave out: false
	 * when that cannot be said. */
	const void *(*function_library)(struct b2l_mtl_function *function, size_t *size);
	bool (*function_arguments_off)(struct b2l_mtl_function *function, uint32_t off[B2L_MTL_MOST_ARGUMENTS / 32],
	    uint32_t *count);

	/* Version 15 (round 159, -functionConstantsDictionary). The function constant `which` of those a function
	 * declares, given a value or not; false after the last. */
	bool (*function_constant)(struct b2l_mtl_function *function, uint32_t which, struct b2l_mtl_constant_decl *decl);

	/* Version 15 too (MTLLinkedFunctions). A function as `function` is, with the functions a pipeline gives it:
	 * those its shader calls by these names and only declares. New; NULL when it cannot be made. */
	struct b2l_mtl_function *(*function_linked)(struct b2l_mtl_function *function, const struct b2l_mtl_linked *linked,
	    uint32_t count, char *why, size_t why_size);

	/* Version 16 (round 177, -returnType and -arguments of a [[stitchable]] function). In one piece, for the caller to
	 * free(); NULL: the function is not one, or `why` says what cannot be told. */
	struct b2l_mtl_signature *(*function_signature)(struct b2l_mtl_function *function, char *why, size_t why_size);

	/* Version 17 (round 178, -setVisibilityResultMode:offset:). Of the draws from here to the next one or the pass's end: 1 whether
	 * any sample is seen, 2 how many, 0 nothing. `buffer` is the pass's visibilityResultBuffer; its 8 bytes at `offset` have the
	 * number once the command buffer is done. */
	void (*cmdbuf_set_visibility)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_buffer *buffer, uint32_t mode, uint64_t offset);

	/* Version 18 (round 179, the draws and dispatches with an indirectBuffer). How much the cmdbuf_draw or cmdbuf_dispatch that
	 * comes next draws is in `buffer` at `offset`, as the GPU leaves it there: Metal's MTLDrawPrimitivesIndirectArguments,
	 * MTLDrawIndexedPrimitivesIndirectArguments or MTLDispatchThreadgroupsIndirectArguments. That one is given with zeros. */
	void (*cmdbuf_indirect)(struct b2l_mtl_cmdbuf *cmdbuf, struct b2l_mtl_buffer *buffer, uint64_t offset);

	/* Version 19 (round 179, newBufferWithIOSurface:). The memory of this buffer_new_shared is a surface's: textures of the same
	 * surface write it too, on the GPU, between two encoders of one command buffer as well. */
	void (*buffer_on_surface)(struct b2l_mtl_buffer *buffer);
};

/* The table, or NULL if this library does not have that version. */
const struct b2l_mtl_api *b2l_mtl_api(uint32_t version);

#endif
