#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Argument buffers (round 143): what a program writes by [[id(n)]] is what the shader's draw reads by byte.

scripts/mesa/b2l-target/b2l_argbuf.h (the eight bytes that name an object, and the way to them through sets inside
sets) and userspace/b2l_arg_layout.h (where each member is), one after the other as in a frame."""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
body = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_argbuf.h"
#include "b2l_arg_layout.h"

static struct b2l_handles handles = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* a buffer of the application */
struct buf { uint8_t bytes[256]; uint64_t length; bool gone; };

static bool bytes_of(void *who, void *buffer, uint64_t offset, const uint8_t **bytes, uint64_t *left)
{
    struct buf *b = buffer;
    assert(who == &handles);
    if (b->gone || offset > b->length) return false;
    *bytes = b->bytes + offset;
    *left = b->length - offset;
    return true;
}

static void put(struct b2l_arg_layout *l, struct buf *b, uint64_t at, uint64_t id, uint64_t value)
{
    uint64_t offset = ~0ull;
    assert(b2l_arg_layout_find(l, id, &offset) != NULL && at + offset + 8 <= b->length);
    memcpy(b->bytes + at + offset, &value, 8);
}

static void numbers(void)
{
    static int things[3000];
    static uint32_t given[3000];
    for (unsigned i = 0; i < 3000; i++) {
        given[i] = b2l_handle_new(&handles, i % 2 ? B2L_HANDLE_TEXTURE : B2L_HANDLE_BUFFER, &things[i]);
        assert(given[i] != 0);
    }
    for (unsigned i = 0; i < 3000; i++) {
        const uint64_t a = b2l_handle_address(given[i], 0);
        assert(b2l_handle_find(&handles, i % 2 ? B2L_HANDLE_TEXTURE : B2L_HANDLE_BUFFER, a) == &things[i]);
        /* of another kind: nothing */
        assert(b2l_handle_find(&handles, i % 2 ? B2L_HANDLE_BUFFER : B2L_HANDLE_TEXTURE, a) == NULL);
        for (unsigned k = 0; i < 40 && k < i; k++) assert(given[k] != given[i]);
    }
    /* an address and an offset is an address */
    assert(b2l_handle_find(&handles, B2L_HANDLE_BUFFER, b2l_handle_address(given[0], 0) + 0x0fffffff) == &things[0]);
    /* gone: nothing there, and the number is not the next object's */
    b2l_handle_free(&handles, given[7]);
    b2l_handle_free(&handles, given[7]);
    b2l_handle_free(&handles, 0);
    assert(b2l_handle_find(&handles, B2L_HANDLE_TEXTURE, b2l_handle_address(given[7], 0)) == NULL);
    assert(b2l_handle_new(&handles, B2L_HANDLE_SAMPLER, &things[7]) != given[7]);
    /* nothing, rubbish, an address of a real GPU */
    assert(b2l_handle_find(&handles, B2L_HANDLE_BUFFER, 0) == NULL);
    assert(b2l_handle_find(&handles, B2L_HANDLE_BUFFER, 12) == NULL);
    assert(b2l_handle_find(&handles, B2L_HANDLE_BUFFER, ~0ull) == NULL);
    assert(b2l_handle_address(0, 64) == 0);
}

static void sizes(void)
{
    static const struct { unsigned long type; uint32_t size, align; } t[] = {
        { 3, 4, 4 }, { 4, 8, 8 }, { 5, 16, 16 }, { 6, 16, 16 },           /* float1..4 */
        { 7, 16, 8 }, { 8, 32, 16 }, { 9, 32, 16 }, { 10, 24, 8 }, { 11, 48, 16 }, { 13, 32, 8 }, { 15, 64, 16 },
        { 16, 2, 2 }, { 18, 8, 8 }, { 20, 8, 4 }, { 28, 32, 8 },          /* half, half3, half2x2, half4x4 */
        { 29, 4, 4 }, { 33, 4, 4 }, { 39, 8, 8 }, { 45, 1, 1 }, { 52, 4, 4 }, { 53, 1, 1 }, { 55, 4, 4 },
        { 58, 8, 8 }, { 59, 8, 8 }, { 60, 8, 8 }, { 81, 8, 8 }, { 88, 32, 32 }, { 121, 2, 2 }, { 133, 32, 8 },
        { 70, 4, 1 }, { 74, 8, 2 }, { 139, 8, 8 },
        { 0, 0, 1 }, { 1, 0, 1 }, { 2, 0, 1 }, { 61, 0, 1 }, { 500, 0, 1 },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        uint32_t align = 99, size = b2l_data_type_size(t[i].type, &align);
        if (size != t[i].size || align != t[i].align) {
            printf("type %lu: %u to %u, not %u to %u\n", t[i].type, size, align, t[i].size, t[i].align);
            assert(0);
        }
    }
}

int main(void)
{
    numbers();
    sizes();

    /* The set of Weather's sky: a float, a float4, a texture, then an array of three textures, and a pointer to
     * another set; given out of order, as a program may declare its ids. */
    struct b2l_arg_layout outer = { 0 }, inner = { 0 };
    assert(b2l_arg_layout_add(&outer, B2L_MTL_ARGUMENT_TEXTURE, 2, 1, 32, 0, 8, 8));
    assert(b2l_arg_layout_add(&outer, B2L_MTL_ARGUMENT_VALUE, 1, 1, 16, 0, 16, 16));
    assert(b2l_arg_layout_add(&outer, B2L_MTL_ARGUMENT_VALUE, 0, 1, 0, 0, 4, 4));
    assert(b2l_arg_layout_add(&outer, B2L_MTL_ARGUMENT_SET, 9, 1, 64, 0, 8, 8));
    assert(b2l_arg_layout_add(&outer, B2L_MTL_ARGUMENT_TEXTURE, 3, 3, 40, 8, 8, 8));
    assert(outer.count == 5 && b2l_arg_layout_length(&outer) == 80 && b2l_arg_layout_alignment(&outer) == 16);
    uint64_t at = 0;
    for (unsigned i = 1; i < outer.count; i++) assert(outer.member[i - 1].id < outer.member[i].id);
    assert(b2l_arg_layout_find(&outer, 0, &at)->kind == B2L_MTL_ARGUMENT_VALUE && at == 0);
    assert(b2l_arg_layout_find(&outer, 1, &at)->size == 16 && at == 16);
    assert(b2l_arg_layout_find(&outer, 5, &at)->kind == B2L_MTL_ARGUMENT_TEXTURE && at == 56);
    assert(b2l_arg_layout_find(&outer, 6, &at) == NULL && b2l_arg_layout_find(&outer, 8, &at) == NULL);
    assert(b2l_arg_layout_find(&outer, 9, &at)->kind == B2L_MTL_ARGUMENT_SET && at == 64);
    assert(b2l_arg_layout_find(&outer, 10, &at) == NULL && b2l_arg_layout_find(&outer, ~0ull, &at) == NULL);
    assert(b2l_arg_layout_add(&inner, B2L_MTL_ARGUMENT_BUFFER, 0, 1, 0, 0, 8, 8));
    assert(b2l_arg_layout_add(&inner, B2L_MTL_ARGUMENT_SAMPLER, 1, 1, 8, 0, 8, 8));

    /* The program fills them; the draw follows. */
    static struct buf sets = { .length = 256 }, in = { .length = 48 }, data = { .length = 256 };
    int texture, sampler;
    const uint32_t hs = b2l_handle_new(&handles, B2L_HANDLE_BUFFER, &sets), hi = b2l_handle_new(&handles,
        B2L_HANDLE_BUFFER, &in), hd = b2l_handle_new(&handles, B2L_HANDLE_BUFFER, &data);
    const uint32_t ht = b2l_handle_new(&handles, B2L_HANDLE_TEXTURE, &texture), hm = b2l_handle_new(&handles,
        B2L_HANDLE_SAMPLER, &sampler);
    const uint64_t second = b2l_arg_layout_length(&outer);          /* the second set of the same buffer */
    put(&outer, &sets, second, 4, b2l_handle_address(ht, 0));
    put(&outer, &sets, second, 9, b2l_handle_address(hi, 0) + 32);  /* the inner set is 32 bytes into its buffer */
    put(&inner, &in, 32, 0, b2l_handle_address(hd, 0) + 100);
    put(&inner, &in, 32, 1, b2l_handle_address(hm, 0));

    const struct b2l_arg at_texture = { B2L_HANDLE_TEXTURE, 0, 2, 1, { 48 }, { 0 } };
    const struct b2l_arg at_buffer = { B2L_HANDLE_BUFFER, 5, 2, 2, { 64, 0 }, { 0 } };
    const struct b2l_arg at_sampler = { B2L_HANDLE_SAMPLER, 1, 2, 2, { 64, 8 }, { 0 } };
    const struct b2l_arg beyond = { B2L_HANDLE_SAMPLER, 1, 2, 2, { 64, 16 }, { 0 } };
    const uint8_t *bytes;
    uint64_t left, a;
    assert(bytes_of(&handles, &sets, second, &bytes, &left));
    a = b2l_arg_address(&at_texture, &handles, bytes, left, bytes_of, &handles);
    assert(b2l_handle_find(&handles, B2L_HANDLE_TEXTURE, a) == &texture);
    a = b2l_arg_address(&at_buffer, &handles, bytes, left, bytes_of, &handles);
    assert(b2l_handle_find(&handles, B2L_HANDLE_BUFFER, a) == &data && (uint32_t)a == 100);
    a = b2l_arg_address(&at_sampler, &handles, bytes, left, bytes_of, &handles);
    assert(b2l_handle_find(&handles, B2L_HANDLE_SAMPLER, a) == &sampler);
    /* past the end of the inner set's buffer, of the outer one, no set at all: nothing, and nothing read */
    assert(b2l_arg_address(&beyond, &handles, bytes, left, bytes_of, &handles) == 0);
    assert(b2l_arg_address(&at_texture, &handles, bytes, 55, bytes_of, &handles) == 0);
    assert(b2l_arg_address(&at_texture, &handles, NULL, 0, bytes_of, &handles) == 0);
    /* the inner set's buffer is let go of by the program */
    in.gone = true;
    assert(b2l_arg_address(&at_buffer, &handles, bytes, left, bytes_of, &handles) == 0);
    b2l_handle_free(&handles, hi);
    in.gone = false;
    assert(b2l_arg_address(&at_buffer, &handles, bytes, left, bytes_of, &handles) == 0);
    (void)hs;

    /* A set of one number needs eight bytes, an empty one is not of length 0, and what cannot be is refused. */
    struct b2l_arg_layout small = { 0 }, bad = { 0 };
    assert(b2l_arg_layout_length(&small) == 8 && b2l_arg_layout_find(&small, 0, &at) == NULL);
    assert(b2l_arg_layout_add(&small, B2L_MTL_ARGUMENT_VALUE, 0, 1, 0, 0, 4, 4) && b2l_arg_layout_length(&small) == 8);
    assert(!b2l_arg_layout_add(&bad, B2L_MTL_ARGUMENT_VALUE, 0, 4000000000u, 0, 4096, 4, 4) && bad.failed);
    assert(!b2l_arg_layout_add(&bad, B2L_MTL_ARGUMENT_VALUE, 0, 1, 0, 0, 4, 4));     /* and stays so */
    /* 48 bytes x 9, the largest array of structs in VFX, seven ids each */
    struct b2l_arg_layout many = { 0 };
    for (unsigned i = 0; i < 9; i++)
        for (unsigned k = 0; k < 7; k++)
            assert(b2l_arg_layout_add(&many, B2L_MTL_ARGUMENT_VALUE, i * 7 + k, 1, i * 48 + k * 4, 0, 4, 4));
    assert(b2l_arg_layout_find(&many, 8 * 7 + 6, &at) != NULL && at == 8 * 48 + 24 && many.count == 63);
    b2l_arg_layout_free(&outer);
    b2l_arg_layout_free(&inner);
    b2l_arg_layout_free(&small);
    b2l_arg_layout_free(&bad);
    b2l_arg_layout_free(&many);
    free(handles.slots);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-args-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    sanitize = [] if os.name == 'nt' else ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitize, '-I', str(root / 'userspace'),
                    '-I', str(root / 'scripts/mesa/b2l-target'), str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('argument buffers: numbers, types, members, sets inside sets and what is gone PASS')
