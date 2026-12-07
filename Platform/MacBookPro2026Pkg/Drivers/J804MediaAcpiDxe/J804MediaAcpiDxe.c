// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152): query Aura EL2 J8MEDCAP HVC and
// conditionally install the gated Audio (\_SB.AOPA, NTAS0081) and FaceTime
// HD Camera ISP (\_SB.ISP0, AURA8190 / NTAS0090) SSDTs.
//
#include <PiDxe.h>
#include <Library/AcpiLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <J804M1.h>
#include <J804Windows.h>

#define J804_MEDIA_CAPS_CALL  0x4A384D4544434150ULL /* "J8MEDCAP" */
#define J804_MEDIA_CAPS_ACK   0x4A384D45444F4BULL   /* "J8MEDOK\0" */
#define J804_MEDIA_CAP_AUDIO  (1ULL << 0)
#define J804_MEDIA_CAP_ISP    (1ULL << 1)

STATIC CONST EFI_GUID  mJ804AudioSsdt = {
  0x7b3e4c10, 0x5a2f, 0x4f92, { 0x8d, 0x11, 0x3c, 0x4a, 0x8e, 0x91, 0x02, 0xb4 }
};

STATIC CONST EFI_GUID  mJ804Isp0Ssdt = {
  0x9c4d72a1, 0x8e13, 0x4b5a, { 0x9f, 0x22, 0x6d, 0x81, 0xe4, 0xa2, 0x0c, 0x71 }
};

EFI_STATUS
EFIAPI
J804MediaAcpiEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  ARM_HVC_ARGS  Call;
  UINT64        CurrentEl;
  UINT64        Mpidr;
  EFI_STATUS    Status;

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  Mpidr = ArmReadMpidr () & 0xff00ffffffULL;
  if ((((CurrentEl >> 2) & 3) != 1) || (Mpidr != J804_BOOT_CPU_MPIDR) || !J804M1AdtIsJ804 ()) {
    return EFI_UNSUPPORTED;
  }

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = J804_MEDIA_CAPS_CALL;
  ArmCallHvc (&Call);
  if (Call.Arg0 != J804_MEDIA_CAPS_ACK) {
    DEBUG ((DEBUG_INFO, "J804_MEDIA: carrier does not advertise J8MEDCAP; skipping Audio/ISP SSDTs\n"));
    return EFI_SUCCESS;
  }

  if ((Call.Arg1 & J804_MEDIA_CAP_AUDIO) != 0) {
    Status = LocateAndInstallAcpiFromFv (&mJ804AudioSsdt);
    DEBUG ((DEBUG_INFO, "J804_MEDIA: AOPA (NTAS0081) SSDT installed: %r\n", Status));
  }

  if ((Call.Arg1 & J804_MEDIA_CAP_ISP) != 0) {
    Status = LocateAndInstallAcpiFromFv (&mJ804Isp0Ssdt);
    DEBUG ((DEBUG_INFO, "J804_MEDIA: ISP0 (AURA8190/NTAS0090) SSDT installed: %r\n", Status));
  }

  return EFI_SUCCESS;
}
