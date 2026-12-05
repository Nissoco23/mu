/** @file
  J813 (Mac17,3 / T8142 / M5) Dynamic USB-C & USB4/Thunderbolt ACPI Publisher.

  Extracts live iBoot ADT tunables and router DROM into two 64 KiB
  EfiReservedMemoryType handoff buffers (one for TYPC / ACPI\AURA8158, one for
  USB4 / ACPI\AURA8159) and dynamically installs their SSDTs with exact,
  disjoint MMIO windows and verified Aura AIC3 aliased GSIVs.

  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "AuraJ813UsbDevices.h"

#define J813_CHIP_ID                 0x8142U
#define J813_BOARD_ID                0x24U
#define J813_MAX_PORTS               2U
#define J813_MAX_SECTIONS            64U

#define J813_NUB_SPMI_A0_BASE        0x0000000388908000ULL
#define J813_NUB_SPMI_A0_SIZE        0x00004000ULL
#define J813_NUB_SPMI_A0_GSIV        591U

/* Disjoint PMGR slices verified against live J813 ADT and ANE/ISP/ANS/KBL. */
#define J813_PMGR_NUB_USBC_BASE      0x0000000388280070ULL /* NUB_SPMI_A0 (+0x70) .. ATC1_USB (+0xE0) */
#define J813_PMGR_NUB_USBC_SIZE      0x00000080ULL
#define J813_PMGR_ATC_COMMON_BASE    0x00000003807002C8ULL /* ATC0_COMMON (+0x2C8), ATC1_COMMON (+0x2D0) */
#define J813_PMGR_ATC_COMMON_SIZE    0x00000010ULL
#define J813_CIO_RESET_BASE          0x0000000380780000ULL /* +0x30 = T8142_CIO_CTRL */
#define J813_CIO_RESET_SIZE          0x00004000ULL
#define J813_PMGR_ATC_CIO_BASE       0x00000003807003C8ULL /* ATC0/1 PCIE & CIO */
#define J813_PMGR_ATC_CIO_SIZE       0x00000020ULL
#define J813_PMGR_ATC_CIO_SUB_BASE   0x00000003807004D8ULL /* ATC0/1 CIO_PCIE & CIO_USB */
#define J813_PMGR_ATC_CIO_SUB_SIZE   0x00000020ULL

#define J813_ATC_PORT_STRIDE         0x08000000ULL
#define J813_APCIEC_ECAM_BASE        0x0000001C50000000ULL
#define J813_APCIEC_ECAM_STRIDE      0x0000000010000000ULL
#define J813_APCIEC_ECAM_MAP_SIZE    0x01000000ULL /* 16 buses (0..15) */

/* T8122/T8142 CIO RX lane quirk from Aura kboot_atc.c: clear BIT(1) at +0x480. */
#define AUSPMA_RX_TOP_PMAFSM_RX_CTRL                     0x480U
#define AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START (1U << 1)

STATIC CONST EFI_GUID  mDsdPropertiesGuid = {
  0xdaffd814, 0x6eba, 0x4d8c,
  { 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 }
};

#pragma pack(push, 1)
typedef struct {
  UINT32  Location; /* [23:0]=offset, [31:24]=width_bits */
  UINT32  Mask;
  UINT32  Value;
} ADT_COMPACT_TUNABLE;

typedef struct {
  UINT32  Offset;
  UINT32  SizeBytes;
  UINT64  Mask;
  UINT64  Value;
} ADT_LOCAL_TUNABLE;
#pragma pack(pop)

typedef struct {
  CONST CHAR8  *AdtName;
  UINT16       SectionId;
  UINT32       RegOffset;
  UINT32       RegSize;
  BOOLEAN      LocalFormat; /* TRUE = 24-byte ADT_LOCAL_TUNABLE, FALSE = 12-byte ADT_COMPACT_TUNABLE */
} TUNABLE_SPEC;

/* Exact T8142/T8122 ATCPHY tunable table matching Aura src/kboot_atc.c atc_tunables_t8122[]. */
STATIC CONST TUNABLE_SPEC  mAtcPhyTunables[] = {
  { "tunable_ATC0AXI2AF",          AURA_USBC_SEC_ATCPHY_AXI2AF,    0x00000U, 0x08000U, FALSE },
  { "tunable_ATCAXI2AF_LIOA_IOA",  AURA_USBC_SEC_ATCPHY_LIOA,      0x00000U, 0x04000U, FALSE },
  { "tunable_ATC_FABRIC",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x44000U, 0x04000U, FALSE },
  { "tunable_CIO3PLL_CORE",        AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02A00U, 0x00200U, FALSE },
  { "tunable_CIO3PLL_TOP",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02800U, 0x00200U, FALSE },
  { "tunable_ACIOPHY_LANE_USBC0",  AURA_USBC_SEC_ATCPHY_COMMON_B,  0x05000U, 0x01000U, FALSE },
  { "tunable_ACIOPHY_PLL_TOP",     AURA_USBC_SEC_ATCPHY_COMMON_B,  0x01000U, 0x04000U, FALSE },
  { "tunable_ACIOPHY_TOP",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00000U, 0x04000U, FALSE },
  { "tunable_AUSCMN_DIG",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00800U, 0x00200U, FALSE },
  { "tunable_AUSPLL_CORE",         AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02200U, 0x04000U, FALSE },
  { "tunable_AUX_TOP",             AURA_USBC_SEC_ATCPHY_COMMON_B,  0x16000U, 0x04000U, FALSE },
  { "tunable_AUSCMN_SHM",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x00A00U, 0x00200U, FALSE },
  { "tunable_CLKMON_CFG",          AURA_USBC_SEC_ATCPHY_COMMON_B,  0x02600U, 0x00100U, FALSE },
  { "tunable_CIO_SHIM",            AURA_USBC_SEC_ATCPHY_COMMON_B,  0x04000U, 0x04000U, FALSE },
  { "tunable_LN0_RX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_TOP_USB_EQA",  AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_EQ_USB_EQA",   AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0A000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0B000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0C000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_USB, 0x0D000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x09000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_EQ_CIO_EQA",   AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0A000U, 0x01000U, FALSE },
  { "tunable_LN0_RX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0B000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0C000U, 0x01000U, FALSE },
  { "tunable_LN0_TX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE0_CIO, 0x0D000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_USB_EQA",  AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_EQ_USB_EQA",   AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x11000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x12000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_TOP_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x13000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_SHM_USB_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_USB, 0x14000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x10000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_EQ_CIO_EQA",   AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x11000U, 0x01000U, FALSE },
  { "tunable_LN1_RX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x12000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_TOP_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x13000U, 0x01000U, FALSE },
  { "tunable_LN1_TX_SHM_CIO_DFLT", AURA_USBC_SEC_ATCPHY_LANE1_CIO, 0x14000U, 0x01000U, FALSE },
  { "tunable_USB2PHY_DFLT",        AURA_USBC_SEC_ATCPHY_USB2_DFLT, 0x00000U, 0x04000U, FALSE },
  { "tunable_USB2PHY_HOST",        AURA_USBC_SEC_ATCPHY_USB2_HOST, 0x00000U, 0x04000U, FALSE },
  { "tunable_USB2PHY_DEV",         AURA_USBC_SEC_ATCPHY_USB2_DEV,  0x00000U, 0x04000U, FALSE },
};

STATIC CONST TUNABLE_SPEC  mDrdTunables[] = {
  { "tunable_DRD_USB31_GBL_DEFAULT", AURA_USBC_SEC_DWC3_GBL_DFLT,    0x00000U, 0x00600U, FALSE },
  { "tunable_DRD_USB31_GBL_HOST",    AURA_USBC_SEC_DWC3_GBL_HOST,    0x00000U, 0x00600U, FALSE },
  { "tunable_LINK_REGS_DEFAULT",     AURA_USBC_SEC_DWC3_LINK_DFLT,   0x00000U, 0x00800U, FALSE },
  { "tunable_DRD_USB31_DBG_DEFAULT", AURA_USBC_SEC_DWC3_DBG_DFLT,    0x00000U, 0x00800U, FALSE },
  { "tunable_PIPE_HANDLER_DEFAULT",  AURA_USBC_SEC_DWC3_PIPEHANDLER, 0x00000U, 0x04000U, FALSE },
  { "tunable_DRD_USB31_CFG_HOST",    AURA_USBC_SEC_DWC3_CFG_HOST,    0x00000U, 0x04000U, FALSE },
};

/* ACIO v2 (T8142) tunables matching Aura src/kboot.c usb4_rc_tunables & usb4_v2_nhi_tunables. */
STATIC CONST TUNABLE_SPEC  mAcioTunables[] = {
  { "top_tunables",                   AURA_USBC_SEC_ACIO_RC,           0x00000U, 0x04000U, TRUE },
  { "hbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x04000U, 0x04000U, TRUE },
  { "lbw_fabric_tunables",            AURA_USBC_SEC_ACIO_RC,           0x08000U, 0x04000U, TRUE },
  { "hi_up_tx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xE8000U, 0x04000U, TRUE },
  { "hi_up_tx_data_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xEC000U, 0x04000U, TRUE },
  { "hi_up_rx_desc_fabric_tunables",  AURA_USBC_SEC_ACIO_NHI,          0xF0000U, 0x04000U, TRUE },
  { "hi_up_wr_fabric_tunables",       AURA_USBC_SEC_ACIO_NHI,          0xF4000U, 0x04000U, TRUE },
  { "hi_up_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xF8000U, 0x04000U, TRUE },
  { "hi_dn_merge_fabric_tunables",    AURA_USBC_SEC_ACIO_NHI,          0xFC000U, 0x04000U, TRUE },
  { "fw_int_ctl_management_tunables", AURA_USBC_SEC_ACIO_NHI,          0x04000U, 0x04000U, TRUE },
  { "pcie_adapter_regs_tunables",     AURA_USBC_SEC_ACIO_PCIE_ADAPTER, 0x00000U, 0x04000U, TRUE },
  { "pcie_router_ap_fw",              AURA_USBC_SEC_ACIO_ROUTER_AP_FW, 0x00000U, 0x04000U, TRUE },
};

STATIC CONST TUNABLE_SPEC  mApciecTunables[] = {
  { "atc-apcie-rc-tunables",     AURA_USBC_SEC_APCIEC_RC,        0x00000U, 0x04000U, TRUE },
  { "atc-apcie-fabric-tunables", AURA_USBC_SEC_APCIEC_FABRIC,    0x00000U, 0x04000U, TRUE },
  { "atc-apcie-debug-tunables",  AURA_USBC_SEC_APCIEC_DEBUG,     0x00000U, 0x02000U, TRUE },
  { "apcie-config-tunables",     AURA_USBC_SEC_APCIEC_PORT0_CFG, 0x00000U, 0x04000U, TRUE },
};

typedef struct {
  UINT8                      *Buffer;
  UINT32                     Capacity;
  AURA_USBC_HANDOFF_SECTION  Sections[J813_MAX_SECTIONS];
  UINT32                     SectionCount;
  UINT32                     PayloadCursor;
} HANDOFF_BUILDER;

STATIC
UINT32
ComputeCrc32 (
  IN CONST UINT8  *Data,
  IN UINTN        Length
  )
{
  UINT32  Crc = 0xFFFFFFFFU;
  UINTN   i;
  UINTN   Bit;

  for (i = 0; i < Length; i++) {
    Crc ^= (UINT32)Data[i];
    for (Bit = 0; Bit < 8; Bit++) {
      if ((Crc & 1U) != 0) {
        Crc = (Crc >> 1) ^ 0xEDB88320U;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

STATIC
BOOLEAN
BuilderInit (
  OUT HANDOFF_BUILDER  *B
  )
{
  VOID  *Pages;

  ZeroMem (B, sizeof (*B));
  Pages = AllocateReservedPages (EFI_SIZE_TO_PAGES (AURA_USBC_HANDOFF_SIZE));
  if (Pages == NULL) {
    return FALSE;
  }
  ZeroMem (Pages, AURA_USBC_HANDOFF_SIZE);
  B->Buffer        = (UINT8 *)Pages;
  B->Capacity      = AURA_USBC_HANDOFF_SIZE;
  B->PayloadCursor = sizeof (AURA_USBC_HANDOFF_HEADER) +
                     J813_MAX_SECTIONS * sizeof (AURA_USBC_HANDOFF_SECTION);
  B->PayloadCursor = (B->PayloadCursor + 15U) & ~15U;
  return TRUE;
}

STATIC
AURA_USBC_HANDOFF_SECTION *
BuilderFindOrOpenSection (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     UINT16           Flags
  )
{
  if ((B->SectionCount > 0) &&
      (B->Sections[B->SectionCount - 1].SectionId == SectionId) &&
      (B->Sections[B->SectionCount - 1].PortIndex == PortIndex) &&
      (B->Sections[B->SectionCount - 1].Flags == Flags) &&
      (B->Sections[B->SectionCount - 1].DataOffset +
       B->Sections[B->SectionCount - 1].DataSize == B->PayloadCursor))
  {
    return &B->Sections[B->SectionCount - 1];
  }

  if (B->SectionCount >= J813_MAX_SECTIONS) {
    return NULL;
  }

  B->PayloadCursor = (B->PayloadCursor + 3U) & ~3U;
  AURA_USBC_HANDOFF_SECTION  *Sec = &B->Sections[B->SectionCount++];
  Sec->SectionId  = SectionId;
  Sec->PortIndex  = PortIndex;
  Sec->Flags      = Flags;
  Sec->Reserved   = 0;
  Sec->DataOffset = B->PayloadCursor;
  Sec->DataSize   = 0;
  return Sec;
}

STATIC
VOID
BuilderAppendTriple (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     UINT32           Offset,
  IN     UINT32           Mask,
  IN     UINT32           Value
  )
{
  AURA_USBC_HANDOFF_SECTION  *Sec;
  AURA_USBC_TUNABLE_TRIPLE   Triple;

  if (B->PayloadCursor + sizeof (Triple) > B->Capacity) {
    return;
  }
  Sec = BuilderFindOrOpenSection (B, SectionId, PortIndex, 0);
  if (Sec == NULL) {
    return;
  }
  Triple.Offset = Offset;
  Triple.Mask   = Mask;
  Triple.Value  = Value;
  CopyMem (B->Buffer + B->PayloadCursor, &Triple, sizeof (Triple));
  B->PayloadCursor += sizeof (Triple);
  Sec->DataSize    += sizeof (Triple);
}

STATIC
VOID
BuilderAppendRaw (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT16           SectionId,
  IN     UINT16           PortIndex,
  IN     CONST VOID       *Data,
  IN     UINT32           Length
  )
{
  AURA_USBC_HANDOFF_SECTION  *Sec;

  if ((Data == NULL) || (Length == 0) || (B->PayloadCursor + Length > B->Capacity)) {
    return;
  }
  Sec = BuilderFindOrOpenSection (B, SectionId, PortIndex, AURA_USBC_SEC_FLAG_RAW);
  if (Sec == NULL) {
    return;
  }
  CopyMem (B->Buffer + B->PayloadCursor, Data, Length);
  B->PayloadCursor += Length;
  Sec->DataSize    += Length;
}

STATIC
VOID
BuilderExtractFromNode (
  IN OUT HANDOFF_BUILDER     *B,
  IN     dt_node_t           *Node,
  IN     UINT16              PortIndex,
  IN     CONST TUNABLE_SPEC  *Specs,
  IN     UINTN               SpecCount
  )
{
  UINTN  i;

  if (Node == NULL) {
    return;
  }

  for (i = 0; i < SpecCount; i++) {
    CONST TUNABLE_SPEC  *S = &Specs[i];
    size_t              Len = 0;
    CONST VOID          *Raw = dt_node_prop (Node, S->AdtName, &Len);

    if ((Raw == NULL) && (AsciiStrCmp (S->AdtName, "tunable_ATC0AXI2AF") == 0)) {
      Raw = dt_node_prop (Node, "tunable_ATCAXI2AF", &Len);
    }
    if ((Raw == NULL) || (Len == 0)) {
      continue;
    }

    if (!S->LocalFormat) {
      UINTN  Count = Len / sizeof (ADT_COMPACT_TUNABLE);
      UINTN  j;
      for (j = 0; j < Count; j++) {
        ADT_COMPACT_TUNABLE  T;
        UINT32               Off;
        UINT32               Width;
        CopyMem (&T, (CONST UINT8 *)Raw + j * sizeof (T), sizeof (T));
        Off   = T.Location & 0x00FFFFFFU;
        Width = T.Location >> 24;
        if ((Width != 32U) || ((Off & 3U) != 0) || (Off + 4U > S->RegSize)) {
          continue;
        }
        BuilderAppendTriple (B, S->SectionId, PortIndex, S->RegOffset + Off, T.Mask, T.Value);
      }
    } else {
      UINTN  Count = Len / sizeof (ADT_LOCAL_TUNABLE);
      UINTN  j;
      for (j = 0; j < Count; j++) {
        ADT_LOCAL_TUNABLE  T;
        CopyMem (&T, (CONST UINT8 *)Raw + j * sizeof (T), sizeof (T));
        if ((T.SizeBytes == 0) && (T.Offset == 0) && (T.Mask == 0) && (T.Value == 0)) {
          break;
        }
        if ((T.SizeBytes != 4U) || ((T.Offset & 3U) != 0) || (T.Offset + 4U > S->RegSize)) {
          continue;
        }
        BuilderAppendTriple (
          B, S->SectionId, PortIndex,
          S->RegOffset + T.Offset, (UINT32)T.Mask, (UINT32)T.Value
          );
      }
    }
  }
}

STATIC
VOID
BuilderFinalize (
  IN OUT HANDOFF_BUILDER  *B,
  IN     UINT32           GuestPortMask
  )
{
  AURA_USBC_HANDOFF_HEADER  Hdr;

  ZeroMem (&Hdr, sizeof (Hdr));
  Hdr.Magic         = AURA_USBC_HANDOFF_MAGIC;
  Hdr.Version       = AURA_USBC_HANDOFF_VERSION;
  Hdr.TotalSize     = B->Capacity;
  Hdr.UsedBytes     = B->PayloadCursor;
  Hdr.ChipId        = J813_CHIP_ID;
  Hdr.BoardId       = J813_BOARD_ID;
  Hdr.GuestPortMask = GuestPortMask;
  Hdr.SectionCount  = B->SectionCount;
  Hdr.Crc32         = 0;

  CopyMem (B->Buffer, &Hdr, sizeof (Hdr));
  CopyMem (
    B->Buffer + sizeof (Hdr),
    B->Sections,
    B->SectionCount * sizeof (AURA_USBC_HANDOFF_SECTION)
    );

  Hdr.Crc32 = ComputeCrc32 (B->Buffer, B->PayloadCursor);
  CopyMem (B->Buffer, &Hdr, sizeof (Hdr));
  WriteBackInvalidateDataCacheRange (B->Buffer, B->Capacity);
}

STATIC
EFI_STATUS
AddMmioRes (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length,
  IN BOOLEAN                 Cacheable
  )
{
  return AmlCodeGenRdQWordMemory (
           TRUE,
           TRUE,
           TRUE,
           TRUE,
           Cacheable ? AmlMemoryCacheable : AmlMemoryNonCacheable,
           TRUE,
           0,
           Base,
           Base + Length - 1ULL,
           0,
           Length,
           0,
           NULL,
           AmlAddressRangeMemory,
           TRUE,
           CrsNode,
           NULL
           );
}

STATIC
EFI_STATUS
AddIrqRes (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT32                  Gsiv
  )
{
  UINT32  Vec = Gsiv;

  return AmlCodeGenRdInterrupt (TRUE, FALSE, FALSE, FALSE, &Vec, 1, CrsNode, NULL);
}

STATIC
UINT32
ReadHpmUsid (
  IN UINT32  PortIndex
  )
{
  CHAR8      Path[32];
  size_t     Len = 0;
  CONST UINT8 *Reg;

  AsciiSPrint (Path, sizeof (Path), "/arm-io/nub-spmi-a0/hpm%u", PortIndex);
  Reg = dt_get_prop (Path, "reg", &Len);
  if ((Reg != NULL) && (Len >= 1)) {
    return (UINT32)Reg[0];
  }
  return 0xFFU;
}

STATIC
EFI_STATUS
InstallTypecSsdt (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN UINT32                   GuestPortMask,
  IN UINT64                   HandoffBase
  )
{
  AML_ROOT_NODE_HANDLE         Root = NULL;
  AML_OBJECT_NODE_HANDLE       Scope = NULL;
  AML_OBJECT_NODE_HANDLE       Dev = NULL;
  AML_OBJECT_NODE_HANDLE       Crs = NULL;
  AML_OBJECT_NODE_HANDLE       Dsd = NULL;
  AML_OBJECT_NODE_HANDLE       DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER  *Table = NULL;
  UINTN                        TableHandle = 0;
  EFI_STATUS                   Status;
  UINT32                       p;

  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", "J813TYPC", 1, &Root);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenDevice ("TYPC", Scope, &Dev);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_HID", "AURA8158", Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, &Crs);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Fixed shared resources [0..3]. */
  Status = AddMmioRes (Crs, J813_NUB_SPMI_A0_BASE, J813_NUB_SPMI_A0_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, J813_PMGR_NUB_USBC_BASE, J813_PMGR_NUB_USBC_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, J813_PMGR_ATC_COMMON_BASE, J813_PMGR_ATC_COMMON_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, HandoffBase, AURA_USBC_HANDOFF_SIZE, TRUE);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Per-guest-port resources (7 windows per port, in bitmask order). */
  for (p = 0; p < J813_MAX_PORTS; p++) {
    UINT64  Off = (UINT64)p * J813_ATC_PORT_STRIDE;
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    /* core + dpxbar + lpdptx */
    Status = AddMmioRes (Crs, 0x403000000ULL + Off, 0x58000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* axi2af */
    Status = AddMmioRes (Crs, 0x400000000ULL + Off, 0x08000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* lioa */
    Status = AddMmioRes (Crs, 0x400020000ULL + Off, 0x04000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* usb2phy */
    Status = AddMmioRes (Crs, 0x402A90000ULL + Off, 0x04000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* usb2_evt (digital) */
    Status = AddMmioRes (Crs, 0x402800000ULL + Off, 0x04000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* pipehandler */
    Status = AddMmioRes (Crs, 0x402A84000ULL + Off, 0x04000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* drd_cfg */
    Status = AddMmioRes (Crs, 0x402200000ULL + Off, 0x04000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  Status = AddIrqRes (Crs, J813_NUB_SPMI_A0_GSIV);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddDeviceDataDescriptorPackage (&mDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,guest-port-mask", GuestPortMask, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,hpm0-usid", ReadHpmUsid (0), DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,hpm1-usid", ReadHpmUsid (1), DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-base", HandoffBase, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-size", AURA_USBC_HANDOFF_SIZE, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura USB-C ACPI: AURA8158 (TYPC) published, guest_mask=0x%x, handoff=0x%lx\n",
      GuestPortMask, HandoffBase
      ));
  }

Done:
  if (Table != NULL) { FreePool (Table); }
  if (Root != NULL) { AmlDeleteTree (Root); }
  return Status;
}

STATIC
EFI_STATUS
InstallUsb4Ssdt (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN UINT32                   GuestPortMask,
  IN UINT64                   HandoffBase
  )
{
  AML_ROOT_NODE_HANDLE         Root = NULL;
  AML_OBJECT_NODE_HANDLE       Scope = NULL;
  AML_OBJECT_NODE_HANDLE       Dev = NULL;
  AML_OBJECT_NODE_HANDLE       Crs = NULL;
  AML_OBJECT_NODE_HANDLE       Dsd = NULL;
  AML_OBJECT_NODE_HANDLE       DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER  *Table = NULL;
  UINTN                        TableHandle = 0;
  EFI_STATUS                   Status;
  UINT32                       p;

  STATIC CONST UINT32  Port0Irqs[] = { 991, 976, 990, 989, 988, 986, 987 };
  STATIC CONST UINT32  Port1Irqs[] = { 985, 975, 983, 982, 981, 979, 980 };

  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", "J813USB4", 1, &Root);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenDevice ("USB4", Scope, &Dev);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameString ("_HID", "AURA8159", Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, &Crs);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Fixed shared resources [0..3]. */
  Status = AddMmioRes (Crs, J813_CIO_RESET_BASE, J813_CIO_RESET_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, J813_PMGR_ATC_CIO_BASE, J813_PMGR_ATC_CIO_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, J813_PMGR_ATC_CIO_SUB_BASE, J813_PMGR_ATC_CIO_SUB_SIZE, FALSE);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AddMmioRes (Crs, HandoffBase, AURA_USBC_HANDOFF_SIZE, TRUE);
  if (EFI_ERROR (Status)) { goto Done; }

  /* Per-guest-port resources (14 windows per port, in bitmask order). */
  for (p = 0; p < J813_MAX_PORTS; p++) {
    UINT64  Off = (UINT64)p * J813_ATC_PORT_STRIDE;
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    /* 0: acio NHI (Type 7) */
    Status = AddMmioRes (Crs, 0x401F00000ULL + Off, 0x100000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 1: acio RC (top + hbw + lbw) */
    Status = AddMmioRes (Crs, 0x401AC0000ULL + Off, 0x00C000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 2: acio pcie_adapter */
    Status = AddMmioRes (Crs, 0x401E44000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 3: acio aux / router_ap_fw */
    Status = AddMmioRes (Crs, 0x401C80000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 4: acio-cpu cpu */
    Status = AddMmioRes (Crs, 0x401100000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 5: acio-cpu mbox */
    Status = AddMmioRes (Crs, 0x401108000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 6: acio SRAM (__DATA, iova 0x10000000, size 0x26000) */
    Status = AddMmioRes (Crs, 0x401080000ULL + Off, 0x026000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 7: dart-acio */
    Status = AddMmioRes (Crs, 0x401A80000ULL + Off, 0x00C000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 8: apciec RC */
    Status = AddMmioRes (Crs, 0x404034000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 9: apciec port0 */
    Status = AddMmioRes (Crs, 0x404020000ULL + Off, 0x008000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 10: apciec fabric */
    Status = AddMmioRes (Crs, 0x404038000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 11: apciec ltssm */
    Status = AddMmioRes (Crs, 0x40402C000ULL + Off, 0x004000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 12: dart-apciec */
    Status = AddMmioRes (Crs, 0x404000000ULL + Off, 0x00C000ULL, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
    /* 13: apciec ECAM (16 buses) */
    Status = AddMmioRes (Crs, J813_APCIEC_ECAM_BASE + (UINT64)p * J813_APCIEC_ECAM_STRIDE,
                         J813_APCIEC_ECAM_MAP_SIZE, FALSE);
    if (EFI_ERROR (Status)) { goto Done; }
  }

  for (p = 0; p < J813_MAX_PORTS; p++) {
    CONST UINT32  *Irqs = (p == 0) ? Port0Irqs : Port1Irqs;
    UINTN         i;
    if ((GuestPortMask & (1U << p)) == 0) {
      continue;
    }
    for (i = 0; i < 7; i++) {
      Status = AddIrqRes (Crs, Irqs[i]);
      if (EFI_ERROR (Status)) { goto Done; }
    }
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddDeviceDataDescriptorPackage (&mDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,guest-port-mask", GuestPortMask, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-base", HandoffBase, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,handoff-size", AURA_USBC_HANDOFF_SIZE, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }
  Status = AmlAddNameIntegerPackage ("aura,apciec0-msi-gsiv-base", 950U, DsdPkg);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) { goto Done; }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura USB4 ACPI: AURA8159 (USB4) published, guest_mask=0x%x, handoff=0x%lx\n",
      GuestPortMask, HandoffBase
      ));
  }

Done:
  if (Table != NULL) { FreePool (Table); }
  if (Root != NULL) { AmlDeleteTree (Root); }
  return Status;
}

EFI_STATUS
AuraInstallJ813UsbTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  CONST VOID       *Prop;
  size_t           Len = 0;
  UINT32           ChipId = 0;
  UINT32           BoardId = 0;
  UINT32           GuestMask = 0;
  UINT32           p;
  HANDOFF_BUILDER  TypecBuilder;
  HANDOFF_BUILDER  Usb4Builder;
  EFI_STATUS       Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  /* Gate strictly to J813 (T8142 / board 0x24). */
  Prop = dt_get_prop ("/chosen", "chip-id", &Len);
  if ((Prop == NULL) || (Len != sizeof (ChipId))) { return EFI_NOT_FOUND; }
  CopyMem (&ChipId, Prop, sizeof (ChipId));
  Prop = dt_get_prop ("/chosen", "board-id", &Len);
  if ((Prop == NULL) || (Len != sizeof (BoardId))) { return EFI_NOT_FOUND; }
  CopyMem (&BoardId, Prop, sizeof (BoardId));
  if ((ChipId != J813_CHIP_ID) || (BoardId != J813_BOARD_ID)) {
    return EFI_NOT_FOUND;
  }

  /* Respect explicit USB-disabled policy. */
  Prop = dt_get_prop ("/chosen", "aura,windows-usb-disabled", &Len);
  if (Prop != NULL) {
    UINT32  Disabled = 0;
    if ((Len == sizeof (Disabled))) {
      CopyMem (&Disabled, Prop, sizeof (Disabled));
      if (Disabled != 0) {
        return EFI_NOT_FOUND;
      }
    }
  }

  for (p = 0; p < J813_MAX_PORTS; p++) {
    CHAR8  DrdName[16];
    CHAR8  PhyName[16];
    AsciiSPrint (DrdName, sizeof (DrdName), "usb-drd%u", p);
    AsciiSPrint (PhyName, sizeof (PhyName), "atc-phy%u", p);
    if ((dt_get (DrdName) != NULL) && (dt_get (PhyName) != NULL)) {
      GuestMask |= (1U << p);
    }
  }

  if (GuestMask == 0) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura USB-C/USB4 ACPI: no guest USB-C ports in ADT; skipping\n"));
    return EFI_NOT_FOUND;
  }

  if (!BuilderInit (&TypecBuilder) || !BuilderInit (&Usb4Builder)) {
    DEBUG ((DEBUG_ERROR, "Aura USB-C/USB4 ACPI: failed to allocate reserved handoff tables\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  for (p = 0; p < J813_MAX_PORTS; p++) {
    CHAR8      NodeName[32];
    dt_node_t  *Node;

    if ((GuestMask & (1U << p)) == 0) {
      continue;
    }

    /* 1. Extract live ADT ATCPHY tunables + T8142 CIO lane RX quirk. */
    AsciiSPrint (NodeName, sizeof (NodeName), "atc-phy%u", p);
    Node = dt_get (NodeName);
    BuilderExtractFromNode (&TypecBuilder, Node, (UINT16)p, mAtcPhyTunables, ARRAY_SIZE (mAtcPhyTunables));
    BuilderAppendTriple (
      &TypecBuilder, AURA_USBC_SEC_ATCPHY_LANE0_CIO, (UINT16)p,
      0x09000U + AUSPMA_RX_TOP_PMAFSM_RX_CTRL,
      AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START, 0U
      );
    BuilderAppendTriple (
      &TypecBuilder, AURA_USBC_SEC_ATCPHY_LANE1_CIO, (UINT16)p,
      0x10000U + AUSPMA_RX_TOP_PMAFSM_RX_CTRL,
      AUSPMA_RX_TOP_PMAFSM_RX_CTRL_EQ_CDRLOCK_ON_START, 0U
      );

    /* 2. Extract live ADT usb-drd tunables. */
    AsciiSPrint (NodeName, sizeof (NodeName), "usb-drd%u", p);
    Node = dt_get (NodeName);
    BuilderExtractFromNode (&TypecBuilder, Node, (UINT16)p, mDrdTunables, ARRAY_SIZE (mDrdTunables));

    /* 3. Extract live ADT acio + DROM + dart-acio + apciec + dart-apciec tunables. */
    AsciiSPrint (NodeName, sizeof (NodeName), "acio%u", p);
    Node = dt_get (NodeName);
    if (Node != NULL) {
      CONST VOID  *Drom;
      size_t      DromLen = 0;
      BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, mAcioTunables, ARRAY_SIZE (mAcioTunables));
      Drom = dt_node_prop (Node, "thunderbolt-drom", &DromLen);
      if ((Drom != NULL) && (DromLen > 0) && (DromLen <= 1024)) {
        BuilderAppendRaw (&Usb4Builder, AURA_USBC_SEC_ACIO_DROM, (UINT16)p, Drom, (UINT32)DromLen);
      }
    }

    AsciiSPrint (NodeName, sizeof (NodeName), "dart-acio%u", p);
    Node = dt_get (NodeName);
    if (Node != NULL) {
      STATIC CONST TUNABLE_SPEC  DartSpec = {
        "dart-tunables-instance-0", AURA_USBC_SEC_DART_ACIO, 0x00000U, 0x0C000U, TRUE
      };
      BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, &DartSpec, 1);
    }

    AsciiSPrint (NodeName, sizeof (NodeName), "apciec%u", p);
    Node = dt_get (NodeName);
    BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, mApciecTunables, ARRAY_SIZE (mApciecTunables));

    AsciiSPrint (NodeName, sizeof (NodeName), "dart-apciec%u", p);
    Node = dt_get (NodeName);
    if (Node != NULL) {
      STATIC CONST TUNABLE_SPEC  DartSpec = {
        "dart-tunables-instance-0", AURA_USBC_SEC_DART_APCIEC, 0x00000U, 0x0C000U, TRUE
      };
      BuilderExtractFromNode (&Usb4Builder, Node, (UINT16)p, &DartSpec, 1);
    }
  }

  BuilderFinalize (&TypecBuilder, GuestMask);
  BuilderFinalize (&Usb4Builder, GuestMask);

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura USB-C/USB4 handoff built: TYPC=%u sections (%u B), USB4=%u sections (%u B)\n",
    TypecBuilder.SectionCount, TypecBuilder.PayloadCursor,
    Usb4Builder.SectionCount, Usb4Builder.PayloadCursor
    ));

  Status = InstallTypecSsdt (AcpiTable, GuestMask, (UINT64)(UINTN)TypecBuilder.Buffer);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Aura USB-C ACPI: TYPC SSDT install failed: %r\n", Status));
  }

  Status = InstallUsb4Ssdt (AcpiTable, GuestMask, (UINT64)(UINTN)Usb4Builder.Buffer);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Aura USB4 ACPI: USB4 SSDT install failed: %r\n", Status));
  }

  return EFI_SUCCESS;
}
