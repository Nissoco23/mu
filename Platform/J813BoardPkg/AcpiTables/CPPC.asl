/** @file
  J813 (Mac17,3 / T8142 / M5) ACPI 6.5 CPPC v3: _CPC/_PSD for the inbox processor driver's DVFS.

  Ported from J804 (MacBookPro2026Pkg DSDT). Backed by Aura's hooked page at 0xF70000000
  (aura src/hv/windows/hv_cppc_t8142.c, WINDOWS_CPPC=1); each processor UID u has its own
  registers at 0xF70000000 + u * 0x40, and Aura runs each cluster at the highest request of its
  cores. AcpiPlatformDxe publishes this table only when Aura set /chosen/aura,windows-cppc-v1 = 1
  (it does so after hooking the page). Performance units are MHz:

    E (UID 0..5): states 2..9,  972..3048 MHz
    P (UID 6..9): states 2..20, 1308..4464 MHz (CLPC/PMP may cap the top states, ~4.24 GHz)

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifdef NTASI_J813_CPPC

#define J813_CPPC_NULL  ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) }

//
// Dev: processor path. Dom/Num: _PSD domain and its processor count. Hi/Lo: performance (MHz).
// Des/Ref/Del/Lim: this processor's DesiredPerformance, Reference/Delivered counters and
// PerformanceLimited registers in Aura's page.
//
#define J813_CPPC_CPU(Dev, Dom, Num, Hi, Lo, Des, Ref, Del, Lim)                     \
    Scope (Dev)                                                                       \
    {                                                                                 \
        Name (_PSD, Package () { Package () { 5, 0, Dom, 0xFC, Num } })               \
        Name (_CPC, Package () {                                                      \
            23,                                                                       \
            3,                                                                        \
            Hi,                                                                       \
            Hi,                                                                       \
            Lo,                                                                       \
            Lo,                                                                       \
            J813_CPPC_NULL,                                                           \
            ResourceTemplate () { Register (SystemMemory, 32, 0, Des, 3) },           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            ResourceTemplate () { Register (SystemMemory, 64, 0, Ref, 4) },           \
            ResourceTemplate () { Register (SystemMemory, 64, 0, Del, 4) },           \
            ResourceTemplate () { Register (SystemMemory, 32, 0, Lim, 3) },           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            J813_CPPC_NULL,                                                           \
            Hi,                                                                       \
            Lo,                                                                       \
            Hi                                                                        \
        })                                                                            \
    }

DefinitionBlock ("CPPC.aml", "SSDT", 0x02, "Apple", "J813CPPC", 0x00000001)
{
    External (\_SB.SOC.CLU0.CPU0, DeviceObj)
    External (\_SB.SOC.CLU0.CPU1, DeviceObj)
    External (\_SB.SOC.CLU0.CPU2, DeviceObj)
    External (\_SB.SOC.CLU0.CPU3, DeviceObj)
    External (\_SB.SOC.CLU0.CPU4, DeviceObj)
    External (\_SB.SOC.CLU0.CPU5, DeviceObj)
    External (\_SB.SOC.CLU1.CPU6, DeviceObj)
    External (\_SB.SOC.CLU1.CPU7, DeviceObj)
    External (\_SB.SOC.CLU1.CPU8, DeviceObj)
    External (\_SB.SOC.CLU1.CPU9, DeviceObj)

    Scope (\_SB)
    {
        //
        // Platform-wide OSPM capabilities, as J804: grant CPPC (bit 5) and CPPC2 (bit 6) only.
        //
        Method (_OSC, 4, NotSerialized)
        {
            CreateDWordField (Arg3, 0, STS0)
            CreateDWordField (Arg3, 4, CAP0)
            If ((Arg0 == ToUUID ("0811B06E-4A27-44F9-8D60-3CBBC22E7B48")))
            {
                If ((Arg1 == One))
                {
                    Local0 = (CAP0 & 0x00000060)
                    If ((Local0 != CAP0))
                    {
                        STS0 |= 0x10
                        CAP0 = Local0
                    }
                }
                Else
                {
                    STS0 |= 0x08
                }
            }
            Else
            {
                STS0 |= 0x04
            }
            Return (Arg3)
        }
    }

    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU0, 0, 6, 3048, 972, 0xF70000000, 0xF70000008, 0xF70000010, 0xF70000018)
    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU1, 0, 6, 3048, 972, 0xF70000040, 0xF70000048, 0xF70000050, 0xF70000058)
    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU2, 0, 6, 3048, 972, 0xF70000080, 0xF70000088, 0xF70000090, 0xF70000098)
    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU3, 0, 6, 3048, 972, 0xF700000C0, 0xF700000C8, 0xF700000D0, 0xF700000D8)
    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU4, 0, 6, 3048, 972, 0xF70000100, 0xF70000108, 0xF70000110, 0xF70000118)
    J813_CPPC_CPU (\_SB.SOC.CLU0.CPU5, 0, 6, 3048, 972, 0xF70000140, 0xF70000148, 0xF70000150, 0xF70000158)
    J813_CPPC_CPU (\_SB.SOC.CLU1.CPU6, 1, 4, 4464, 1308, 0xF70000180, 0xF70000188, 0xF70000190, 0xF70000198)
    J813_CPPC_CPU (\_SB.SOC.CLU1.CPU7, 1, 4, 4464, 1308, 0xF700001C0, 0xF700001C8, 0xF700001D0, 0xF700001D8)
    J813_CPPC_CPU (\_SB.SOC.CLU1.CPU8, 1, 4, 4464, 1308, 0xF70000200, 0xF70000208, 0xF70000210, 0xF70000218)
    J813_CPPC_CPU (\_SB.SOC.CLU1.CPU9, 1, 4, 4464, 1308, 0xF70000240, 0xF70000248, 0xF70000250, 0xF70000258)
}

#else
// Off (NTASI_J813_CPPC=FALSE): an empty table, so the build has a CPPC.aml either way.
DefinitionBlock ("CPPC.aml", "SSDT", 0x02, "Apple", "J813CPPC", 0x00000001)
{
}
#endif
