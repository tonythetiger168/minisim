#!/usr/bin/env python3
"""patch-xnu.py XNU_SOURCE_DIR - the changes the mvplat XNU probe makes to
Apple's XNU sources before building them on the scratch runner (nothing of
XNU is kept in this repository; this script only names the lines it
changes).

1. cpuid_set_info() panics with "Unsupported CPU" unless the vendor is
   GenuineIntel and the family/model is one Apple shipped. mvplat's
   processor names itself "MvplatX86CPU" and claims no Intel model, so the
   probe kernel logs it and goes on as a generic x86-64 processor.
2. kalloc_type_view_parse() panics for a kernel that was not loaded as a
   kernel collection (KCFormatDynamic, what a bare kernel.development is on
   x86-64). With no kexts there is only the kernel's own __kalloc_type
   section to read, as the KCGEN branch does first.
3. The crypto_random_* entry points and cc_rand_generate() call through
   g_crypto_funcs, which the corecrypto kext fills in. A bare kernel has no
   kexts, so g_crypto_funcs is NULL and kmem_crypto_init() faults. When it
   is NULL the probe uses a small splitmix64 generator seeded from the TSC
   (not cryptographic; the probe only needs the kernel to keep booting).
4. read_random() and write_random() call the kernel PRNG that corecrypto
   installs (prng_funcs). Until it is installed (never, here) read_random
   uses the early DRBG that early_random() already uses, and write_random
   drops its seed.
"""
import sys

EDITS = [
    ("osfmk/i386/cpuid.c",
     'panic("Unsupported CPU");',
     'kprintf("cpuid: vendor %s family %u model %u: not a known Intel processor, going on (mvplat probe)\\n", '
     'info_p->cpuid_vendor, info_p->cpuid_family, info_p->cpuid_model);'),
    ("osfmk/kern/kalloc.c",
     "\t} else {\n\t\t/*\n\t\t * When kc_format is KCFormatDynamic",
     "\t} else if (kc_format == KCFormatDynamic) {\n"
     "\t\tkalloc_type_view_copy(type, kalloc_type_var(type, sec_start),\n"
     "\t\t    kalloc_type_var(type, sec_end), &cur_count, false, NULL);\n"
     "\t} else {\n\t\t/*\n\t\t * When kc_format is KCFormatDynamic"),
    ("libkern/crypto/corecrypto_rand.c",
     "int\ncc_rand_generate(void *out, size_t outlen)\n{",
     "static uint64_t mv_mix(uint64_t *s) { uint64_t z = (*s += 0x9e3779b97f4a7c15ULL); z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL; z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL; return z ^ (z >> 31); }\nstatic void mv_fill(uint64_t *s, void *out, size_t n) { uint8_t *o = out; while (n) { uint64_t v = mv_mix(s); size_t k = n < 8 ? n : 8; __builtin_memcpy(o, &v, k); o += k; n -= k; } }\nstatic uint64_t mv_global_seed;\n\nint\ncc_rand_generate(void *out, size_t outlen)\n{\n"
     "\tif (g_crypto_funcs == NULL) {\n\t\tif (!mv_global_seed) mv_global_seed = __builtin_ia32_rdtsc();\n"
     "\t\tmv_fill(&mv_global_seed, out, outlen);\n\t\treturn 0;\n\t}"),
    ("libkern/crypto/corecrypto_rand.c",
     "{\n\tg_crypto_funcs->random_generate_fn(ctx, random, random_size);",
     "{\n\tif (g_crypto_funcs == NULL) { mv_fill((uint64_t *)ctx, random, random_size); return; }\n"
     "\tg_crypto_funcs->random_generate_fn(ctx, random, random_size);"),
    ("libkern/crypto/corecrypto_rand.c",
     "{\n\tg_crypto_funcs->random_uniform_fn(ctx, bound, random);",
     "{\n\tif (g_crypto_funcs == NULL) { *random = bound ? mv_mix((uint64_t *)ctx) % bound : 0; return; }\n"
     "\tg_crypto_funcs->random_uniform_fn(ctx, bound, random);"),
    ("libkern/crypto/corecrypto_rand.c",
     "{\n\treturn g_crypto_funcs->random_kmem_ctx_size_fn();",
     "{\n\tif (g_crypto_funcs == NULL) { return sizeof(uint64_t); }\n"
     "\treturn g_crypto_funcs->random_kmem_ctx_size_fn();"),
    ("libkern/crypto/corecrypto_rand.c",
     "{\n\tg_crypto_funcs->random_kmem_init_fn(ctx);",
     "{\n\tif (g_crypto_funcs == NULL) { *(uint64_t *)ctx = __builtin_ia32_rdtsc() ^ (uint64_t)ctx; return; }\n"
     "\tg_crypto_funcs->random_kmem_init_fn(ctx);"),
    ("osfmk/prng/prng_random.c",
     "{\n\tprng_funcs.refresh(prng_ctx);",
     "{\n\tif (!prng_ready) { read_erandom_generate(buffer, numbytes); return; }\n\tprng_funcs.refresh(prng_ctx);"),
    ("osfmk/prng/prng_random.c",
     "{\n\tuint8_t seed[SHA256_DIGEST_LENGTH];\n\tSHA256_CTX ctx;\n",
     "{\n\tif (!prng_ready) { return 0; }\n\tuint8_t seed[SHA256_DIGEST_LENGTH];\n\tSHA256_CTX ctx;\n"),
]


def main():
    root = sys.argv[1]
    for path, old, new in EDITS:
        p = f"{root}/{path}"
        with open(p) as f:
            s = f.read()
        if s.count(old) != 1:
            sys.exit(f"patch-xnu: {path}: expected one '{old}', found {s.count(old)}")
        with open(p, "w") as f:
            f.write(s.replace(old, new))
        print(f"patched {path}")


if __name__ == "__main__":
    main()
