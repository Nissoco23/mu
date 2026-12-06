/** @file
  J516c (Mac15,9 / T6031 / M3 Max) Dynamic USB-C & USB4/Thunderbolt ACPI Publisher.

  Extracts live iBoot ADT tunables and router DROM into EfiReservedMemoryType
  handoff buffers (zero proprietary blobs in firmware or driver sources) and
  publishes:
    - \_SB.TYPC (ACPI\AURA6038): AppleTypeC.sys (Dual Gen-3 SPMI Ace3 + T8122 ATCPHY + PIPEHANDLER)
    - \_SB.USB4 (ACPI\AURA6039): AppleUsb4.sys  (T6031 ACIO v1 + DART v2.0 + TBT PCIe)

  Only guest-owned ports surviving Aura's proxy-port strip are published.

  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef AURA_J516C_USB_DEVICES_H_
#define AURA_J516C_USB_DEVICES_H_

#include <Protocol/AcpiTable.h>
#include <Uefi.h>

#include "AuraJ813UsbDevices.h"

EFI_STATUS
AuraInstallJ516cUsbTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_J516C_USB_DEVICES_H_ */
