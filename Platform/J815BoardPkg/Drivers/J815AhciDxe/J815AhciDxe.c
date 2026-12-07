// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J815 carrier AHCI-over-NVMe DXE driver.
// Registers Aura's emulated AHCI 1.3.1 HBA at 0xF40000000 (GSIV 972) when
// /chosen/aura,windows-ahci-v1 is present, connects the EDK2 ATA/FAT stack,
// and sets BootNext to \EFI\Microsoft\Boot\bootmgfw.efi.
//
#include <PiDxe.h>
#include <Guid/GlobalVariable.h>
#include <Protocol/DevicePath.h>
#include <Protocol/NonDiscoverableDevice.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define J815_AHCI_BASE               0xF40000000ULL
#define J815_AHCI_SIZE               0x4000ULL
#define J815_GSIV_AHCI               972U
#define J815_AHCI_ADT_PROPERTY       "aura,windows-ahci-v1"
#define J815_AHCI_ADT_PROPERTY_SHORT 24U
#define J815_AHCI_ADT_PROPERTY_SIZE  40U
#define J815_AHCI_BOOT_DISK          0U
#define J815_AHCI_BOOT_RAMDISK       1U
#define J815_AHCI_UNIQUE_ID          0x815AU
#define J815_AHCI_OPTION_NAME        L"Windows Boot Manager (AHCI)"

STATIC CONST CHAR16  *mJ815AhciLoaders[] = {
  L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
  L"\\EFI\\BOOT\\BOOTAA64.EFI",
};

STATIC
UINT64
J815AhciLe (
  IN CONST UINT8  *Bytes,
  IN UINTN        Count
  )
{
  UINT64  Value = 0;

  while (Count > 0) {
    Count--;
    Value = (Value << 8) | Bytes[Count];
  }

  return Value;
}

STATIC
EFI_STATUS
J815AhciMapAbar (
  VOID
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_STATUS                       Status;

  Status = gDS->GetMemorySpaceDescriptor (J815_AHCI_BASE, &Desc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    J815_AHCI_BASE,
                    J815_AHCI_SIZE,
                    EFI_MEMORY_UC
                    );
  } else if ((Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
             (Desc.BaseAddress > J815_AHCI_BASE) ||
             (Desc.BaseAddress + Desc.Length < J815_AHCI_BASE + J815_AHCI_SIZE))
  {
    Status = EFI_ACCESS_DENIED;
  }

  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (J815_AHCI_BASE, J815_AHCI_SIZE, EFI_MEMORY_UC);
  }

  return Status;
}

STATIC
EFI_STATUS
J815AhciRegister (
  OUT EFI_HANDLE  *Controller
  )
{
  NON_DISCOVERABLE_DEVICE  *Device;
  EFI_STATUS               Status;

  *Controller = NULL;
  Status      = RegisterNonDiscoverableMmioDevice (
                  J815_AHCI_UNIQUE_ID,
                  NonDiscoverableDeviceTypeAhci,
                  NonDiscoverableDeviceDmaTypeCoherent,
                  NULL,
                  Controller,
                  1,
                  (UINTN)J815_AHCI_BASE,
                  (UINTN)J815_AHCI_SIZE
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->HandleProtocol (*Controller, &gEdkiiNonDiscoverableDeviceProtocolGuid, (VOID **)&Device);
  if (EFI_ERROR (Status) ||
      (Device->Resources[0].AddrRangeMin != J815_AHCI_BASE) ||
      (Device->Resources[0].AddrLen != J815_AHCI_SIZE))
  {
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }

  Device->Resources[0].AddrSpaceGranularity = 32;
  return EFI_SUCCESS;
}

STATIC
EFI_DEVICE_PATH_PROTOCOL *
J815AhciFindLoader (
  IN EFI_HANDLE  Controller
  )
{
  EFI_DEVICE_PATH_PROTOCOL         *ControllerPath;
  EFI_DEVICE_PATH_PROTOCOL         *Candidate;
  EFI_DEVICE_PATH_PROTOCOL         *Found;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_HANDLE                       *Handles;
  EFI_STATUS                       Status;
  UINTN                            HandleCount;
  UINTN                            Loader;
  UINTN                            Index;
  UINTN                            PrefixSize;

  ControllerPath = DevicePathFromHandle (Controller);
  if (ControllerPath == NULL) {
    return NULL;
  }

  PrefixSize = GetDevicePathSize (ControllerPath) - END_DEVICE_PATH_LENGTH;
  Handles    = NULL;
  Status     = gBS->LocateHandleBuffer (
                      ByProtocol,
                      &gEfiSimpleFileSystemProtocolGuid,
                      NULL,
                      &HandleCount,
                      &Handles
                      );
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  Found = NULL;
  for (Loader = 0; (Loader < ARRAY_SIZE (mJ815AhciLoaders)) && (Found == NULL); Loader++) {
    for (Index = 0; (Index < HandleCount) && (Found == NULL); Index++) {
      Candidate = DevicePathFromHandle (Handles[Index]);
      if ((Candidate == NULL) ||
          (GetDevicePathSize (Candidate) <= PrefixSize + END_DEVICE_PATH_LENGTH) ||
          (CompareMem (Candidate, ControllerPath, PrefixSize) != 0))
      {
        continue;
      }

      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Root   = NULL;
      Status = Fs->OpenVolume (Fs, &Root);
      if (EFI_ERROR (Status) || (Root == NULL)) {
        continue;
      }

      File   = NULL;
      Status = Root->Open (Root, &File, (CHAR16 *)mJ815AhciLoaders[Loader], EFI_FILE_MODE_READ, 0);
      if (!EFI_ERROR (Status) && (File != NULL)) {
        File->Close (File);
        Found = FileDevicePath (Handles[Index], mJ815AhciLoaders[Loader]);
        DEBUG ((DEBUG_INFO, "J815_WINDOWS_AHCI: loader %s on fs %u\n", mJ815AhciLoaders[Loader], (UINT32)Index));
      }

      Root->Close (Root);
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
EFI_STATUS
J815AhciAddBootOption (
  IN EFI_DEVICE_PATH_PROTOCOL  *LoaderPath,
  IN UINT32                    Boot
  )
{
  EFI_BOOT_MANAGER_LOAD_OPTION  Option;
  EFI_STATUS                    Status;
  UINT16                        *Existing;
  UINT16                        BootNext;

  Status = EfiBootManagerInitializeLoadOption (
             &Option,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             J815_AHCI_OPTION_NAME,
             LoaderPath,
             NULL,
             0
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EfiBootManagerAddLoadOptionVariable (
             &Option,
             (Boot == J815_AHCI_BOOT_DISK) ? 0 : MAX_UINTN
             );
  if (EFI_ERROR (Status) || (Option.OptionNumber > MAX_UINT16)) {
    EfiBootManagerFreeLoadOption (&Option);
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }

  BootNext = (UINT16)Option.OptionNumber;
  EfiBootManagerFreeLoadOption (&Option);

  if (Boot == J815_AHCI_BOOT_RAMDISK) {
    Existing = NULL;
    GetEfiGlobalVariable2 (EFI_BOOT_NEXT_VARIABLE_NAME, (VOID **)&Existing, NULL);
    if (Existing != NULL) {
      FreePool (Existing);
      return EFI_SUCCESS;
    }
  }

  return gRT->SetVariable (
                EFI_BOOT_NEXT_VARIABLE_NAME,
                &gEfiGlobalVariableGuid,
                EFI_VARIABLE_NON_VOLATILE |
                EFI_VARIABLE_BOOTSERVICE_ACCESS |
                EFI_VARIABLE_RUNTIME_ACCESS,
                sizeof (BootNext),
                &BootNext
                );
}

EFI_STATUS
EFIAPI
J815AhciEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *LoaderPath;
  EFI_HANDLE                Controller;
  EFI_STATUS                Status;
  dt_node_t                 *Chosen;
  CONST UINT8               *Bytes;
  size_t                    Length;
  UINT64                    CurrentEl;
  UINT64                    AbarBase;
  UINT64                    AbarSize;
  UINT32                    Gsiv;
  UINT32                    Boot;

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  if (((CurrentEl >> 2) & 3) != 1) {
    return EFI_UNSUPPORTED;
  }

  Chosen = dt_get ("/chosen");
  Length = 0;
  Bytes  = (Chosen != NULL) ? (CONST UINT8 *)dt_prop (Chosen, J815_AHCI_ADT_PROPERTY, &Length) : NULL;
  if (Bytes == NULL) {
    return EFI_NOT_FOUND;
  }

  if ((Length != J815_AHCI_ADT_PROPERTY_SHORT) && (Length != J815_AHCI_ADT_PROPERTY_SIZE)) {
    DEBUG ((DEBUG_ERROR, "J815_WINDOWS_AHCI: bad property length %u\n", (UINT32)Length));
    return EFI_UNSUPPORTED;
  }

  AbarBase = J815AhciLe (Bytes + 0x00, 8);
  AbarSize = J815AhciLe (Bytes + 0x08, 8);
  Gsiv     = (UINT32)J815AhciLe (Bytes + 0x10, 4);
  Boot     = (UINT32)J815AhciLe (Bytes + 0x14, 4);
  if ((AbarBase != J815_AHCI_BASE) || (AbarSize != J815_AHCI_SIZE) ||
      (Gsiv != J815_GSIV_AHCI) || (Boot > J815_AHCI_BOOT_RAMDISK))
  {
    DEBUG ((DEBUG_ERROR, "J815_WINDOWS_AHCI: bad handshake (0x%lx/0x%lx gsiv=%u boot=%u)\n",
            AbarBase, AbarSize, Gsiv, Boot));
    return EFI_UNSUPPORTED;
  }

  Status = J815AhciMapAbar ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "J815_WINDOWS_AHCI: map ABAR failed: %r\n", Status));
    return Status;
  }

  Status = J815AhciRegister (&Controller);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "J815_WINDOWS_AHCI: register failed: %r\n", Status));
    return Status;
  }

  Status = gBS->ConnectController (Controller, NULL, NULL, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "J815_WINDOWS_AHCI: connect failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  LoaderPath = J815AhciFindLoader (Controller);
  if (LoaderPath == NULL) {
    DEBUG ((DEBUG_WARN, "J815_WINDOWS_AHCI: no Windows loader found on AHCI disk\n"));
    return EFI_SUCCESS;
  }

  Status = J815AhciAddBootOption (LoaderPath, Boot);
  FreePool (LoaderPath);
  DEBUG ((DEBUG_INFO, "J815_WINDOWS_AHCI: BootNext configured: %r\n", Status));
  return EFI_SUCCESS;
}
