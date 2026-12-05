/* SPDX-License-Identifier: MIT */
/*
 * J516c (T6031 / Mac15,9) unified GPU + Display device
 * (Platform/J516cBoardPkg/AcpiTables/GPUF.asl, _HID "AURA6031", SSDT "AURA603F").
 *
 * Admitted only when PcdAppleJ516cUnifiedDisplay is TRUE, Aura injected
 * /chosen/aura,windows-unified-display-v1 = 1 (4-byte LE), chip_id == 0x6031,
 * board_id == 0x46, /arm-io/dcp and /arm-io/disp0 exist, and all seven iBoot
 * GPU DRAM carveouts (gfx-handoff, gpu-region, gfx-shared-region,
 * gfx-shared-l2-region, gfx-text, gfx-data, gfx-data-shared-ro) validate
 * 16-KiB aligned, pairwise disjoint, inside 42-bit DRAM, and wholly outside
 * UEFI System Memory. Any doubt withholds the table cleanly.
 */
#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include "AuraJ516cGpuDevice.h"

#define G15C_REGIONS            7
#define G15C_UNIFIED_MAXIMUM    0x1000000ULL
#define G15C_PAGE               0x4000ULL
#define G15C_PHYS_LIMIT         (1ULL << 42)
#define G15C_DRAM_BASE          0x10000000000ULL
#define G15C_PLACEHOLDER(n)     (0xA603000000000000ULL | ((UINT64)(n) << 36))
#define G15C_TEXT_SIZE          0x60000ULL
#define G15C_DATA_SIZE          0x12C000ULL
#define G15C_DATA_RO_SIZE       0x8000ULL
#define QWORD_TAG               0x8A
#define QWORD_LENGTH            0x2B
#define QWORD_MIN_OFFSET        14
#define QWORD_MAX_OFFSET        22
#define QWORD_LEN_OFFSET        38

#pragma pack(1)
typedef struct {
  UINT64  Phys;
  UINT64  Virt;
  UINT64  Remap;
  UINT32  Size;
  UINT32  Flags;
} ADT_SEGMENT_RANGE;
#pragma pack()

STATIC CONST CHAR8  *mSgxNames[G15C_REGIONS] = {
  "gfx-handoff",
  "gpu-region",
  "gfx-shared-region",
  "gfx-shared-l2-region",
  NULL, /* index 4: gfx-text from /arm-io/gfx-asc segment-ranges[0] */
  "gfx-data",
  "gfx-data-shared-ro"
};

STATIC CONST UINT64   mMinimum[G15C_REGIONS] = {
  0x648, 0x400, 0x40000, G15C_PAGE, G15C_TEXT_SIZE, G15C_DATA_SIZE, G15C_DATA_RO_SIZE
};

STATIC CONST BOOLEAN  mExact[G15C_REGIONS] = {
  FALSE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE
};

STATIC
BOOLEAN
ReadU32 (
  IN  CONST CHAR8  *Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  CONST VOID  *Property;
  size_t      Length;

  Property = dt_get_prop (Node, Name, &Length);
  if ((Property == NULL) || (Length != sizeof (*Value))) {
    return FALSE;
  }

  CopyMem (Value, Property, sizeof (*Value));
  return TRUE;
}

STATIC
BOOLEAN
ReadSgxU64 (
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Value
  )
{
  CONST VOID  *Property;
  size_t      Length;

  Property = dt_get_prop ("/arm-io/sgx", Name, &Length);
  if ((Property == NULL) || (Length != sizeof (*Value))) {
    return FALSE;
  }

  CopyMem (Value, Property, sizeof (*Value));
  return TRUE;
}

STATIC
BOOLEAN
ReadUnifiedMarker (
  VOID
  )
{
  dt_node_t   *Chosen;
  CONST VOID  *Property;
  size_t      Length;
  UINT32      Value;

  if (!FixedPcdGetBool (PcdAppleJ516cUnifiedDisplay)) {
    return FALSE;
  }

  Chosen   = dt_get ("/chosen");
  Length   = 0;
  Property = (Chosen != NULL) ?
             dt_prop (Chosen, AURA_J516C_UNIFIED_DISPLAY_MARKER, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }

  CopyMem (&Value, Property, sizeof (Value));
  return (BOOLEAN)(Value == 1);
}

STATIC
BOOLEAN
OverlapsSystemMemory (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map;
  UINTN                            Count;
  UINTN                            Index;
  BOOLEAN                          Overlap = FALSE;

  if (EFI_ERROR (gDS->GetMemorySpaceMap (&Count, &Map))) {
    return TRUE;
  }

  for (Index = 0; Index < Count; Index++) {
    if ((Map[Index].GcdMemoryType != EfiGcdMemoryTypeSystemMemory) &&
        (Map[Index].GcdMemoryType != EfiGcdMemoryTypeMoreReliable) &&
        (Map[Index].GcdMemoryType != EfiGcdMemoryTypePersistent))
    {
      continue;
    }

    if ((Base < Map[Index].BaseAddress + Map[Index].Length) &&
        (Map[Index].BaseAddress < Base + Size))
    {
      Overlap = TRUE;
      break;
    }
  }

  FreePool (Map);
  return Overlap;
}

STATIC
BOOLEAN
PatchDescriptor (
  IN OUT UINT8   *Bytes,
  IN     UINTN   Size,
  IN     UINTN   Index,
  IN     UINT64  Base,
  IN     UINT64  Length
  )
{
  UINT64  Placeholder = G15C_PLACEHOLDER (Index);
  UINT64  Value;
  UINT64  Max;
  UINTN   Offset;
  UINTN   Found      = 0;
  UINTN   Descriptor = 0;

  for (Offset = sizeof (EFI_ACPI_DESCRIPTION_HEADER) + QWORD_MIN_OFFSET;
       Offset + sizeof (UINT64) <= Size; Offset++)
  {
    CopyMem (&Value, Bytes + Offset, sizeof (Value));
    if (Value == Placeholder) {
      Found++;
      Descriptor = Offset - QWORD_MIN_OFFSET;
    }
  }

  if ((Found != 1) || (Descriptor + 3 + QWORD_LENGTH > Size) ||
      (Bytes[Descriptor] != QWORD_TAG) || (Bytes[Descriptor + 1] != QWORD_LENGTH) ||
      (Bytes[Descriptor + 2] != 0) || (Bytes[Descriptor + 3] != 0))
  {
    return FALSE;
  }

  Max = Base + Length - 1;
  CopyMem (Bytes + Descriptor + QWORD_MIN_OFFSET, &Base, sizeof (Base));
  CopyMem (Bytes + Descriptor + QWORD_MAX_OFFSET, &Max, sizeof (Max));
  CopyMem (Bytes + Descriptor + QWORD_LEN_OFFSET, &Length, sizeof (Length));
  return TRUE;
}

BOOLEAN
AppleJ516cGpuTableAdmitted (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN     UINTN                        Size
  )
{
  UINT32              Chip;
  UINT32              Board;
  UINT64              Base[G15C_REGIONS];
  UINT64              Length[G15C_REGIONS];
  CHAR8               Name[40];
  CONST VOID          *SegProp;
  size_t              SegLen;
  ADT_SEGMENT_RANGE   Seg0;
  UINTN               Index;
  UINTN               Other;

  if ((Table == NULL) || (Size < sizeof (*Table)) || (Table->Length > Size)) {
    return TRUE;
  }

  if ((Table->Signature != EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) ||
      (CompareMem (&Table->OemTableId, "AURA603F", 8) != 0))
  {
    return TRUE;
  }

  if (!ReadUnifiedMarker ()) {
    DEBUG ((DEBUG_INFO, "Aura J516c GPU: unified marker absent or disabled; withholding AURA6031\n"));
    return FALSE;
  }

  if (!ReadU32 ("/chosen", "chip-id", &Chip) ||
      !ReadU32 ("/chosen", "board-id", &Board) ||
      (Chip != 0x6031) || (Board != 0x46))
  {
    DEBUG ((DEBUG_WARN, "Aura J516c GPU: chip/board mismatch; withholding AURA6031\n"));
    return FALSE;
  }

  if ((dt_get ("/arm-io/dcp") == NULL) || (dt_get ("/arm-io/disp0") == NULL) ||
      (dt_get ("/arm-io/sgx") == NULL) || (dt_get ("/arm-io/gfx-asc") == NULL))
  {
    DEBUG ((DEBUG_WARN, "Aura J516c GPU: missing display or GPU ADT nodes; withholding AURA6031\n"));
    return FALSE;
  }

  SegProp = dt_get_prop ("/arm-io/gfx-asc", "segment-ranges", &SegLen);
  if ((SegProp == NULL) || (SegLen < 3 * sizeof (ADT_SEGMENT_RANGE))) {
    DEBUG ((DEBUG_WARN, "Aura J516c GPU: /arm-io/gfx-asc segment-ranges missing or short (%u bytes)\n", (UINT32)SegLen));
    return FALSE;
  }

  CopyMem (&Seg0, SegProp, sizeof (Seg0));

  for (Index = 0; Index < G15C_REGIONS; Index++) {
    if (Index == 4) {
      Base[Index]   = Seg0.Phys;
      Length[Index] = (UINT64)Seg0.Size;
    } else {
      AsciiSPrint (Name, sizeof (Name), "%a-base", mSgxNames[Index]);
      if (!ReadSgxU64 (Name, &Base[Index])) {
        DEBUG ((DEBUG_WARN, "Aura J516c GPU: missing /arm-io/sgx/%a\n", Name));
        return FALSE;
      }

      AsciiSPrint (Name, sizeof (Name), "%a-size", mSgxNames[Index]);
      if (!ReadSgxU64 (Name, &Length[Index])) {
        DEBUG ((DEBUG_WARN, "Aura J516c GPU: missing /arm-io/sgx/%a\n", Name));
        return FALSE;
      }
    }

    if ((Length[Index] == 0) ||
        (((Base[Index] | Length[Index]) & (G15C_PAGE - 1)) != 0) ||
        (Base[Index] < G15C_DRAM_BASE) || (Base[Index] >= G15C_PHYS_LIMIT) ||
        (Length[Index] > G15C_PHYS_LIMIT - Base[Index]) ||
        (Length[Index] < mMinimum[Index]) ||
        (mExact[Index] && (Length[Index] != mMinimum[Index])) ||
        (!mExact[Index] && (Length[Index] > G15C_UNIFIED_MAXIMUM)) ||
        OverlapsSystemMemory (Base[Index], Length[Index]))
    {
      DEBUG ((
        DEBUG_WARN,
        "Aura J516c GPU: region %u (0x%lx + 0x%lx) failed validation; withholding AURA6031\n",
        (UINT32)Index,
        Base[Index],
        Length[Index]
        ));
      return FALSE;
    }

    for (Other = 0; Other < Index; Other++) {
      if ((Base[Index] < Base[Other] + Length[Other]) &&
          (Base[Other] < Base[Index] + Length[Index]))
      {
        DEBUG ((DEBUG_WARN, "Aura J516c GPU: regions %u and %u overlap; withholding AURA6031\n", (UINT32)Other, (UINT32)Index));
        return FALSE;
      }
    }
  }

  for (Index = 0; Index < G15C_REGIONS; Index++) {
    if (!PatchDescriptor ((UINT8 *)Table, Table->Length, Index, Base[Index], Length[Index])) {
      DEBUG ((DEBUG_WARN, "Aura J516c GPU: failed to patch placeholder %u; withholding AURA6031\n", (UINT32)Index));
      return FALSE;
    }
  }

  DEBUG ((
    DEBUG_INIT | DEBUG_INFO,
    "Aura J516c GPU: AURA6031 admitted (text=0x%lx data=0x%lx ro=0x%lx handoff=0x%lx ttbat=0x%lx pt=0x%lx l2=0x%lx)\n",
    Base[4], Base[5], Base[6], Base[0], Base[1], Base[2], Base[3]
    ));
  return TRUE;
}
