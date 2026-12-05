/** @file
  J813 (Mac17,3 / T8142 / M5) Dynamic USB-C & USB4/Thunderbolt ACPI Publisher.

  Extracts live iBoot ADT tunables and router DROM into EfiReservedMemoryType
  handoff buffers (zero proprietary blobs in firmware or driver sources) and
  publishes:
    - \_SB.TYPC (ACPI\AURA8158): AppleTypeC.sys (Ace3 SPMI + T8142 ATCPHY + PIPEHANDLER)
    - \_SB.USB4 (ACPI\AURA8159): AppleUsb4.sys  (T8142 Type-7 ACIO + DART + TBT PCIe)

  Only guest-owned ports surviving Aura's proxy-port strip are published.

  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#ifndef AURA_J813_USB_DEVICES_H_
#define AURA_J813_USB_DEVICES_H_

#include <Protocol/AcpiTable.h>
#include <Uefi.h>

#define AURA_USBC_HANDOFF_MAGIC    0x54435541U /* 'AUCT' */
#define AURA_USBC_HANDOFF_VERSION  1U
#define AURA_USBC_HANDOFF_SIZE     0x10000U    /* 64 KiB EfiReservedMemoryType */

/* Tagged tunable / data section IDs inside the reserved handoff table. */
#define AURA_USBC_SEC_ATCPHY_AXI2AF       0x01U
#define AURA_USBC_SEC_ATCPHY_COMMON_B     0x02U
#define AURA_USBC_SEC_ATCPHY_LANE0_USB    0x03U
#define AURA_USBC_SEC_ATCPHY_LANE1_USB    0x04U
#define AURA_USBC_SEC_ATCPHY_LANE0_CIO    0x05U
#define AURA_USBC_SEC_ATCPHY_LANE1_CIO    0x06U
#define AURA_USBC_SEC_ATCPHY_USB2_DFLT    0x07U
#define AURA_USBC_SEC_ATCPHY_USB2_HOST    0x08U
#define AURA_USBC_SEC_ATCPHY_USB2_DEV     0x09U
#define AURA_USBC_SEC_ATCPHY_LIOA         0x0AU
#define AURA_USBC_SEC_DWC3_GBL_DFLT       0x10U
#define AURA_USBC_SEC_DWC3_GBL_HOST       0x11U
#define AURA_USBC_SEC_DWC3_LINK_DFLT      0x12U
#define AURA_USBC_SEC_DWC3_DBG_DFLT       0x13U
#define AURA_USBC_SEC_DWC3_PIPEHANDLER    0x14U
#define AURA_USBC_SEC_DWC3_CFG_HOST       0x15U
#define AURA_USBC_SEC_ACIO_RC             0x20U
#define AURA_USBC_SEC_ACIO_NHI            0x21U
#define AURA_USBC_SEC_ACIO_PCIE_ADAPTER   0x22U
#define AURA_USBC_SEC_ACIO_ROUTER_AP_FW   0x23U
#define AURA_USBC_SEC_ACIO_DROM           0x24U
#define AURA_USBC_SEC_DART_ACIO           0x25U
#define AURA_USBC_SEC_APCIEC_RC           0x30U
#define AURA_USBC_SEC_APCIEC_FABRIC       0x31U
#define AURA_USBC_SEC_APCIEC_DEBUG        0x32U
#define AURA_USBC_SEC_APCIEC_PORT0_CFG    0x33U
#define AURA_USBC_SEC_DART_APCIEC         0x34U

#define AURA_USBC_SEC_FLAG_RAW            0x0001U /* Payload is raw bytes, not triples */

#pragma pack(push, 1)

typedef struct {
  UINT32  Offset;
  UINT32  Mask;
  UINT32  Value;
} AURA_USBC_TUNABLE_TRIPLE;

typedef struct {
  UINT16  SectionId;
  UINT16  PortIndex;
  UINT16  Flags;
  UINT16  Reserved;
  UINT32  DataOffset; /* Byte offset from start of handoff buffer */
  UINT32  DataSize;   /* Byte size of payload */
} AURA_USBC_HANDOFF_SECTION;

typedef struct {
  UINT32  Magic;
  UINT32  Version;
  UINT32  TotalSize;
  UINT32  UsedBytes;
  UINT32  ChipId;
  UINT32  BoardId;
  UINT32  GuestPortMask;
  UINT32  SectionCount;
  UINT32  Crc32;
  UINT32  Reserved;
  /* Followed by SectionCount AURA_USBC_HANDOFF_SECTION descriptors, then payload bytes. */
} AURA_USBC_HANDOFF_HEADER;

#pragma pack(pop)

EFI_STATUS
AuraInstallJ813UsbTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  );

#endif /* AURA_J813_USB_DEVICES_H_ */
