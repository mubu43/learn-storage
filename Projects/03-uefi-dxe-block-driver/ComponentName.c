/** @file
  ComponentName.c - EFI_COMPONENT_NAME2_PROTOCOL for the RAM disk driver.

  This protocol lets UEFI tools (e.g. `drivers`, `devtree` at the shell)
  print a human-readable name for the driver and for each controller it
  manages, instead of just a handle number. It is optional but expected of any
  well-behaved Driver-Model driver, and EfiLibInstallDriverBindingComponentName2
  in DriverBinding.c installs it for us.
**/

#include "RamDiskDxe.h"

//
// The driver's own name, offered in (at least) US English. The lookup helper
// matches the caller's RFC-4646 language request against this table.
//
STATIC EFI_UNICODE_STRING_TABLE mDriverNameTable[] = {
  { "en", (CHAR16 *)L"Virtual RAM Disk DXE Driver" },
  { NULL, NULL }
};

STATIC EFI_UNICODE_STRING_TABLE mControllerNameTable[] = {
  { "en", (CHAR16 *)L"Virtual RAM Disk (8 MiB, 512-byte blocks)" },
  { NULL, NULL }
};

/**
  Return the driver's name in the requested language.
**/
EFI_STATUS
EFIAPI
RamDiskComponentNameGetDriverName (
  IN  EFI_COMPONENT_NAME2_PROTOCOL  *This,
  IN  CHAR8                         *Language,
  OUT CHAR16                        **DriverName
  )
{
  return LookupUnicodeString2 (
           Language,
           This->SupportedLanguages,
           mDriverNameTable,
           DriverName,
           FALSE
           );
}

/**
  Return the name of a controller (and optional child) this driver manages.
**/
EFI_STATUS
EFIAPI
RamDiskComponentNameGetControllerName (
  IN  EFI_COMPONENT_NAME2_PROTOCOL  *This,
  IN  EFI_HANDLE                    ControllerHandle,
  IN  EFI_HANDLE                    ChildHandle OPTIONAL,
  IN  CHAR8                         *Language,
  OUT CHAR16                        **ControllerName
  )
{
  return LookupUnicodeString2 (
           Language,
           This->SupportedLanguages,
           mControllerNameTable,
           ControllerName,
           FALSE
           );
}

//
// The component-name-2 instance. "en" is the supported-language list (RFC 4646
// for the -2 protocol variant).
//
EFI_COMPONENT_NAME2_PROTOCOL gRamDiskComponentName2 = {
  RamDiskComponentNameGetDriverName,
  RamDiskComponentNameGetControllerName,
  "en"
};
