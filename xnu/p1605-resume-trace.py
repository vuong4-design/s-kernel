#!/usr/bin/env python3
"""Inject read/mark-only P1605 BIG3 warm-reset resume stage trace into start.s and arm_init.c,
and read-only GICv2 target-mask observer into gic_v3_irq.c.
Does not alter cold-boot paths (guarded by BIG3 MPIDR 0x103 + hakios_p1605_resume_trace.armed != 0)
and performs zero MMIO writes."""
from pathlib import Path
import sys

START_S_MARKER = "/* P1605_RESUME_TRACE_S1 */"
START_S1_ANCHOR = '#include "hakios_start_ids.h"\n'
START_S1_PATCH = START_S1_ANCHOR + """#if defined(GENERIC_PSCI_SMP)
\t/* P1605_RESUME_TRACE_S1 */
\tand\t\tx9, x15, #0xFFFF
\tcmp\t\tx9, #0x103
\tb.ne\tLp1605_s1_skip
\tadrp\tx9, EXT(hakios_p1605_resume_trace)@page
\tadd\t\tx9, x9, EXT(hakios_p1605_resume_trace)@pageoff
\tldr\t\tw10, [x9, #0]
\tcbz\t\tw10, Lp1605_s1_skip
\tldr\t\tw10, [x9, #4]
\torr\t\tw10, w10, #2
\tstr\t\tw10, [x9, #4]
\tmov\t\tw10, #1
\tstr\t\tw10, [x9, #8]
\tldr\t\tw10, [x9, #12]
\tadd\t\tw10, w10, #1
\tstr\t\tw10, [x9, #12]
\tstr\t\tx15, [x9, #16]
\tdc\t\tcivac, x9
\tdsb\t\tsy
Lp1605_s1_skip:
#endif
"""

START_S2_ANCHOR = "LEXT(resume_idle_cpu)\n"
START_S2_PATCH = START_S2_ANCHOR + """#if defined(GENERIC_PSCI_SMP)
\t/* P1605_RESUME_TRACE_S2 */
\tmrs\t\tx10, MPIDR_EL1
\tand\t\tx10, x10, #0xFFFF
\tcmp\t\tx10, #0x103
\tb.ne\tLp1605_s2_skip
\tadrp\tx9, EXT(hakios_p1605_resume_trace)@page
\tadd\t\tx9, x9, EXT(hakios_p1605_resume_trace)@pageoff
\tldr\t\tw10, [x9, #0]
\tcbz\t\tw10, Lp1605_s2_skip
\tldr\t\tw10, [x9, #4]
\torr\t\tw10, w10, #4
\tstr\t\tw10, [x9, #4]
\tmov\t\tw10, #2
\tstr\t\tw10, [x9, #8]
\tstr\t\tx21, [x9, #24]
\tstr\t\tx0, [x9, #32]
\tdc\t\tcivac, x9
\tdsb\t\tsy
Lp1605_s2_skip:
#endif
"""

START_S3_ANCHOR = "arm_init_tramp:\n"
START_S3_PATCH = START_S3_ANCHOR + """#if defined(GENERIC_PSCI_SMP)
\t/* P1605_RESUME_TRACE_S3 */
\tmrs\t\tx10, MPIDR_EL1
\tand\t\tx10, x10, #0xFFFF
\tcmp\t\tx10, #0x103
\tb.ne\tLp1605_s3_skip
\tadrp\tx9, EXT(hakios_p1605_resume_trace)@page
\tadd\t\tx9, x9, EXT(hakios_p1605_resume_trace)@pageoff
\tldr\t\tw10, [x9, #0]
\tcbz\t\tw10, Lp1605_s3_skip
\tldr\t\tw10, [x9, #4]
\torr\t\tw10, w10, #8
\tstr\t\tw10, [x9, #4]
\tmov\t\tw10, #3
\tstr\t\tw10, [x9, #8]
\tmrs\t\tx10, SCTLR_EL1
\tstr\t\tx10, [x9, #40]
\tdmb\t\tsy
Lp1605_s3_skip:
#endif
"""

ARM_INIT_MARKER = "/* P1605_RESUME_TRACE_S4 */"
ARM_INIT_S4_ANCHOR = "void __attribute__((noreturn))\narm_init_idle_cpu(\n\tcpu_data_t      *cpu_data_ptr)\n{\n"
ARM_INIT_S4_PATCH = (
    "#if defined(GENERIC_PSCI_SMP)\n"
    "extern void hakios_p1605_trace_c_stage(uint32_t phys_id, uint32_t stage);\n"
    "#endif\n\n"
    + ARM_INIT_S4_ANCHOR
    + "#if defined(GENERIC_PSCI_SMP)\n"
    + "\thakios_p1605_trace_c_stage(cpu_data_ptr->cpu_phys_id, 4u); /* P1605_RESUME_TRACE_S4 */\n"
    + "#endif\n"
)
ARM_INIT_S5_ANCHOR = "\tfiq_context_init(FALSE);\n\n\tcpu_idle_exit(TRUE);\n"
ARM_INIT_S5_PATCH = (
    "\tfiq_context_init(FALSE);\n\n"
    "#if defined(GENERIC_PSCI_SMP)\n"
    "\thakios_p1605_trace_c_stage(cpu_data_ptr->cpu_phys_id, 5u); /* P1605_RESUME_TRACE_S5 */\n"
    "#endif\n"
    "\tcpu_idle_exit(TRUE);\n"
)

GIC_MARKER = "/* P1605_GIC_V2_TARGET_OBS */"
GIC_ANCHOR = "\n#endif /* GENERIC_GIC_V3_IRQ */\n"
GIC_PATCH = """
/* P1605_GIC_V2_TARGET_OBS */
uint32_t hakios_p1605_gic_v2_target_for_phys(uint32_t phys_id);
uint32_t
hakios_p1605_gic_v2_target_for_phys(uint32_t phys_id)
{
\tif (!gic_v2) {
\t\treturn 0u;
\t}
\tfor (int cpu = 0; cpu < MAX_CPUS; cpu++) {
\t\tuint8_t target = os_atomic_load(&gic_v2_target[cpu], acquire);
\t\tif (target != 0 && gic_v2_phys[cpu] == (phys_id & 0xffffu)) {
\t\t\treturn (uint32_t)target;
\t\t}
\t}
\treturn 0u;
}
""" + GIC_ANCHOR


def patch_start_s(source: str) -> str:
    if START_S_MARKER in source:
        for m in (START_S_MARKER, "/* P1605_RESUME_TRACE_S2 */", "/* P1605_RESUME_TRACE_S3 */"):
            if source.count(m) != 1:
                raise ValueError(f"P1605 start.s trace inconsistent: {m}")
        return source
    for a in (START_S1_ANCHOR, START_S2_ANCHOR, START_S3_ANCHOR):
        if source.count(a) != 1:
            raise ValueError(f"P1605 start.s anchor mismatch ({source.count(a)}): {a!r}")
    return (
        source.replace(START_S1_ANCHOR, START_S1_PATCH, 1)
        .replace(START_S2_ANCHOR, START_S2_PATCH, 1)
        .replace(START_S3_ANCHOR, START_S3_PATCH, 1)
    )


def patch_arm_init(source: str) -> str:
    if ARM_INIT_MARKER in source:
        for m in (ARM_INIT_MARKER, "/* P1605_RESUME_TRACE_S5 */"):
            if source.count(m) != 1:
                raise ValueError(f"P1605 arm_init.c trace inconsistent: {m}")
        return source
    for a in (ARM_INIT_S4_ANCHOR, ARM_INIT_S5_ANCHOR):
        if source.count(a) != 1:
            raise ValueError(f"P1605 arm_init.c anchor mismatch ({source.count(a)}): {a!r}")
    return source.replace(ARM_INIT_S4_ANCHOR, ARM_INIT_S4_PATCH, 1).replace(
        ARM_INIT_S5_ANCHOR, ARM_INIT_S5_PATCH, 1
    )


def patch_gic_v3_irq(source: str) -> str:
    if GIC_MARKER in source:
        if source.count(GIC_MARKER) != 1:
            raise ValueError("P1605 gic_v3_irq.c observer inconsistent")
        return source
    if source.count(GIC_ANCHOR) != 1:
        raise ValueError(f"P1605 gic_v3_irq.c anchor mismatch ({source.count(GIC_ANCHOR)})")
    return source.replace(GIC_ANCHOR, GIC_PATCH, 1)


if __name__ == "__main__":
    start_path = Path(sys.argv[1])
    arm_init_path = Path(sys.argv[2])
    s_orig = start_path.read_text(encoding="utf-8")
    s_new = patch_start_s(s_orig)
    if s_new != s_orig:
        start_path.write_text(s_new, encoding="utf-8")
    a_orig = arm_init_path.read_text(encoding="utf-8")
    a_new = patch_arm_init(a_orig)
    if a_new != a_orig:
        arm_init_path.write_text(a_new, encoding="utf-8")
    if len(sys.argv) >= 4:
        gic_path = Path(sys.argv[3])
        g_orig = gic_path.read_text(encoding="utf-8")
        g_new = patch_gic_v3_irq(g_orig)
        if g_new != g_orig:
            gic_path.write_text(g_new, encoding="utf-8")
    print("P1605 resume trace + GICv2 target observer installed (read/mark only)")
