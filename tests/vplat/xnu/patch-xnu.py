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
