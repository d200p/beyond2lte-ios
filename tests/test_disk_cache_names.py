#!/usr/bin/env python3
"""Round 144: a compiled shader is found on the disk by what it was made from, and by what it is.

Boot 150 compiled Core Animation's generic shader again (66 s before the first picture) though boots 140, 142 and 143
had compiled the same NIR: the disk cache's name covered our whole layer, so each new build began with an empty cache.
The patch is applied to the pieces of Mesa's file it looks for, and the result is compiled with a disk made of an array.
"""
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "scripts/mesa/b2l-drm/patch_pan_disk_cache.py"

HEAD = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t cache_key[20];
struct info { const char *name; };
struct nir { struct info info; };
struct panfrost_uncompiled_shader { struct nir *nir; unsigned char nir_sha1[20]; };
struct panfrost_shader_key { uint32_t formats; };
struct disk_cache { struct { cache_key key; int value; bool used; } at[16]; unsigned puts; };
struct made { void *data; size_t size; };
static char *no_env(const char *name) { (void)name; return NULL; }
#define getenv no_env

/* a key as good as any: every byte counts */
static void disk_cache_compute_key(struct disk_cache *c, const void *data, size_t size, cache_key out)
{
   uint64_t h = 0xcbf29ce484222325ull;
   (void)c;
   for (unsigned round = 0; round < 20; round++) {
      for (size_t i = 0; i < size; i++)
         h = (h ^ ((const uint8_t *)data)[i]) * 0x100000001b3ull;
      out[round] = (uint8_t)(h >> 29);
   }
}
static void disk_cache_put(struct disk_cache *c, const cache_key key, const void *data, size_t size, void *more)
{
   (void)size; (void)more;
   for (unsigned i = 0; i < 16; i++) {
      if (!c->at[i].used || !memcmp(c->at[i].key, key, 20)) {
         memcpy(c->at[i].key, key, 20);
         c->at[i].value = *(const int *)data;
         c->at[i].used = true;
         c->puts++;
         return;
      }
   }
}
static void *disk_cache_get(struct disk_cache *c, const cache_key key, size_t *size)
{
   for (unsigned i = 0; i < 16; i++) {
      if (c->at[i].used && !memcmp(c->at[i].key, key, 20)) {
         *size = sizeof(int);
         return &c->at[i].value;
      }
   }
   return NULL;
}
"""

# the lines of Mesa 25.0's pan_disk_cache.c that the patch looks for, with little around them
MESA = r"""
/**
 * Compute a disk cache key for the given uncompiled shader and shader key.
 */
static void
panfrost_disk_cache_compute_key(
   struct disk_cache *cache,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *shader_key, cache_key cache_key)
{
   uint8_t data[sizeof(uncompiled->nir_sha1) + sizeof(*shader_key)];

   memcpy(data, uncompiled->nir_sha1, sizeof(uncompiled->nir_sha1));
   memcpy(data + sizeof(uncompiled->nir_sha1), shader_key, sizeof(*shader_key));

   disk_cache_compute_key(cache, data, sizeof(data), cache_key);
}

static void store(struct disk_cache *cache, const struct panfrost_uncompiled_shader *uncompiled,
                  const struct panfrost_shader_key *key, int value)
{
   cache_key cache_key;
   struct made blob = { &value, sizeof(value) };
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);
   disk_cache_put(cache, cache_key, blob.data, blob.size, NULL);
}

static int find(struct disk_cache *cache, const struct panfrost_uncompiled_shader *uncompiled,
                const struct panfrost_shader_key *key)
{
   cache_key cache_key;
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);
   size_t size;
   void *buffer = disk_cache_get(cache, cache_key, &size);
   return buffer ? *(int *)buffer : 0;
}

static uint64_t init(uint64_t debug, uint64_t midgard_debug, uint64_t bifrost_debug, const char **name)
{
   uint64_t driver_flags = debug;
   const struct build_id_note *note =
      build_id_find_nhdr_for_addr(panfrost_disk_cache_init);
   assert(note && build_id_length(note) == 20); /* sha1 */

   const uint8_t *id_sha1 = build_id_data(note);
   assert(id_sha1);

   char timestamp[41];
   _mesa_sha1_format(timestamp, id_sha1);
   driver_flags |= ((uint64_t)(midgard_debug | bifrost_debug) << 32);
   *name = timestamp;
   return driver_flags;
}
"""

MAIN = r"""
#define A "00112233445566778899aabbccddeeff00112233"
#define B "ffeeddccbbaa99887766554433221100ffeeddcc"
#define N "0fa81e14000000000000000000000000deadbeef"
#define M "8c56be51000000000000000000000000deadbeef"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct panfrost_uncompiled_shader shader(struct nir *nir, const char *name, unsigned char hash)
{
   struct panfrost_uncompiled_shader s = { nir, { hash } };
   nir->info.name = name;
   return s;
}

int main(void)
{
   static struct disk_cache c, plain;
   struct panfrost_shader_key bgra = { 7 }, wide = { 9 };
   struct nir n[8];
   const char *name = NULL;
   struct panfrost_uncompiled_shader first = shader(&n[0], "b2l:" A ":" N, 1);
   store(&c, &first, &bgra, 100);
   CHECK(c.puts == 2 && find(&c, &first, &bgra) == 100);
   /* the next boot, where Mesa's own hash of the NIR may be another */
   struct panfrost_uncompiled_shader boot = shader(&n[1], "b2l:" A ":" M, 2);
   CHECK(find(&c, &boot, &bgra) == 100);
   /* a new build of our layer that gives the same NIR */
   struct panfrost_uncompiled_shader update = shader(&n[2], "b2l:" B ":" N, 3);
   CHECK(find(&c, &update, &bgra) == 100);
   /* a new build that gives another one, and another variant of the same shader */
   struct panfrost_uncompiled_shader other = shader(&n[3], "b2l:" B ":" M, 4);
   CHECK(find(&c, &other, &bgra) == 0 && find(&c, &first, &wide) == 0 && find(&c, &update, &wide) == 0);
   /* a name of one part, no name, and a name of somebody else's: as Mesa does */
   struct panfrost_uncompiled_shader one = shader(&n[4], "b2l:" A, 5), none = shader(&n[5], NULL, 6),
                                     theirs = shader(&n[6], "main", 6), torn = shader(&n[7], "b2l:" A "-" N, 6);
   CHECK(find(&c, &one, &bgra) == 100);
   store(&plain, &none, &bgra, 5);
   CHECK(plain.puts == 1 && find(&plain, &theirs, &bgra) == 5 && find(&plain, &torn, &bgra) == 5);
   CHECK(find(&plain, &one, &bgra) == 0);
   store(&plain, &one, &bgra, 6);
   CHECK(plain.puts == 2 && find(&plain, &one, &bgra) == 6);
   CHECK(init(1, 2, 4, &name) == (1 | 6ull << 32) && !strcmp(name, "0123456789abcdef0123456789abcdef01234567"));
   puts("PASS");
   return 0;
}
"""


def main():
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        source = work / "pan_disk_cache.c"
        source.write_text(HEAD + MESA, encoding="utf-8", newline="")
        arguments, sys.argv = sys.argv, [str(PATCH), str(source), "0123456789abcdef0123456789abcdef01234567"]
        runpy.run_path(str(PATCH), run_name="__main__")
        sys.argv = arguments
        source.write_text(source.read_text(encoding="utf-8") + MAIN, encoding="utf-8")
        subprocess.run(["cc", "-Wall", "-Wno-unused-function", "-o", str(work / "names"), str(source)], check=True)
        ran = subprocess.run([str(work / "names")], capture_output=True, text=True)
        assert ran.returncode == 0 and ran.stdout.strip() == "PASS", ran.stdout + ran.stderr

    build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
    layer = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
    # The compiler's name must change with every patch that is applied to Mesa.
    patches = {p.name for p in (ROOT / "scripts/mesa/b2l-drm").glob("patch_*.py")}
    assert set(re.findall(r"b2l-drm/(patch_\w+\.py)", build)) == patches
    assert "-name 'patch_*.py'" in build and '"${args[@]}" "$patches_id"' in build
    assert build.index("args+=(") < build.index("cache_id=$(")
    # What our layer makes is named by what decides it (round 176): the translations, and a shader's first name. A comment, a line
    # that is said and a blank change nothing; anything else does, in the translator and in the passes.
    names = runpy.run_path(str(ROOT / "scripts/mesa/layer_id.py"))
    one = '#define N 3 /* three */\nint f(int a) { b2l_drm_note("x (%d", a, g("(")); return a / N; } // end\n'
    code = names["code"]
    assert code(one) == "# define N 3 int f ( int a ) { b2l_says ; return a / N ; }"
    assert code(one) == code(one.replace("three", "3").replace('"x (%d"', '"y"').replace("return a", "return\n\ta"))
    assert code(one) != code(one.replace("N 3", "N 4")) and code(one) != code(one.replace("a / N", "a * N"))
    assert code('char *s = "/* no */ // b"; char c = \'"\';') == 'char * s = "/* no */ // b" ; char c = \'"\' ;'
    taken = {p.name for p in names["files"](ROOT)}
    assert {"air_to_nir.c", "air_stitch.c", "b2l_mtl.c", "b2l_ycc_nir.h", "b2l_const_table.h", "b2l_argbuf.h", "nir_air.h"} <= taken
    assert set(re.findall(r'#include "(b2l_\w+\.h)"', layer)) - taken <= {"b2l_layer_id.h", "b2l_drm.h", "b2l_mali_uapi.h", "b2l_pass_clock.h"}
    assert len(names["name"](ROOT)) == 40 and 'layer_id=$(python3 "$repo/scripts/mesa/layer_id.py" "$repo")' in build
    assert 'printf \'#define B2L_LAYER_ID "%s"\\n\' "$layer_id" > "$target/b2l_layer_id.h"' in build
    assert '#include "b2l_layer_id.h"' in layer
    for head in ("\nair_disk_key(", "\nname_for_disk("):
        body = layer[layer.index(head):]
        assert "B2L_LAYER_ID" in body[:body.index("\n}\n")], head
    print("disk cache names: passed")


if __name__ == "__main__":
    main()
