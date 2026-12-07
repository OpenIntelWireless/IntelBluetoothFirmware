/** @file
  Send the Intel AX200 Bluetooth (USB 8087:0029) back to its bootloader before
  macOS starts, so IntelBluetoothFirmware always loads it from a clean state, the
  way it does after a cold boot.

  After a warm restart the controller keeps the firmware from the last session
  and can stop answering HCI commands. The vendor Intel Reset still works then
  (tested live on this NUC9 from macOS), so:
    Read Version says bootloader (0x06)     -> nothing to do
    Read Version says operational (0x23)    -> Intel Reset
    no answer, or a rejected Read Version   -> Intel Reset
  At most one reset per boot. If the controller comes back before macOS starts,
  it is read once more so the status shows whether it returned to its bootloader.

  Argument "probe" only reads and reports. The result is in the volatile variable
  IntelBtResetStatus. Every USB transfer has a timeout: a silent controller costs
  about 0.6 s, the theoretical worst case is about 2.5 s (two probes of
  0.1 + 4 x 0.25 s, plus the reset), and the driver always returns EFI_SUCCESS.

  Copyright (c) 2026, d3vl0pr. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/OcBootManagementLib.h>
#include <Library/OcFlexArrayLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/UsbIo.h>

#include "IntelBtHci.h"

#define IBR_STATUS_NAME  L"IntelBtResetStatus"

#define IBR_CTRL_TIMEOUT_MS  100
#define IBR_INT_TIMEOUT_MS   250
#define IBR_INT_READS        64     // packets read while waiting for the reply; a scanning controller floods LE reports
#define IBR_TRACE_READS      4      // reads traced into the status
#define IBR_RESET_SETTLE_US  150000 // Linux btintel_reset_to_bootloader waits 150 ms
#define IBR_MAX_PROBES       2      // before and after the reset; a flapping device cannot loop

//
// CA17EF25-B22C-4577-B035-795382244719
//
STATIC EFI_GUID  mIbrStatusGuid = {
  0xCA17EF25, 0xB22C, 0x4577, { 0xB0, 0x35, 0x79, 0x53, 0x82, 0x24, 0x47, 0x19 }
};

STATIC BOOLEAN  mIbrProbeOnly;
STATIC BOOLEAN  mIbrResetSent;
STATIC UINTN    mIbrProbes;
STATIC VOID     *mIbrRegistration;
STATIC CHAR8    mIbrStatus[512];

STATIC
VOID
IbrAppend (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  UINTN    Used;

  Used = AsciiStrLen (mIbrStatus);
  if (Used + 1 >= sizeof (mIbrStatus)) {
    return;
  }

  VA_START (Marker, Format);
  AsciiVSPrint (mIbrStatus + Used, sizeof (mIbrStatus) - Used, Format, Marker);
  VA_END (Marker);
}

STATIC
VOID
IbrPublish (
  IN CONST CHAR8  *Text
  )
{
  EFI_STATUS  Status;

  DEBUG ((DEBUG_INFO, "IBR: %a\n", Text));
  Status = gRT->SetVariable (
                  IBR_STATUS_NAME,
                  &mIbrStatusGuid,
                  EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  AsciiStrLen (Text),
                  (VOID *)Text
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "IBR: Cannot set %s - %r\n", IBR_STATUS_NAME, Status));
  }
}

/**
  Send one HCI command the way btusb does: class request to the device, bRequest 0.
**/
STATIC
EFI_STATUS
IbrSendCommand (
  IN EFI_USB_IO_PROTOCOL  *UsbIo,
  IN UINT8                *Cmd,
  IN UINTN                Size
  )
{
  EFI_USB_DEVICE_REQUEST  Request;
  UINT32                  UsbStatus;

  ZeroMem (&Request, sizeof (Request));
  Request.RequestType = 0x20;
  Request.Request     = 0;
  Request.Value       = 0;
  Request.Index       = 0;
  Request.Length      = (UINT16)Size;
  return UsbIo->UsbControlTransfer (UsbIo, &Request, EfiUsbDataOut, IBR_CTRL_TIMEOUT_MS, Cmd, Size, &UsbStatus);
}

/**
  Read Version on the HCI event endpoint. Returns IbtEvtVersion with Ver filled,
  IbtEvtFailed for a rejected or malformed reply, IbtEvtIncomplete when nothing
  usable arrived in time. Why holds the last transfer error, if any.
**/
STATIC
IBT_EVT
IbrReadVersion (
  IN  EFI_USB_IO_PROTOCOL  *UsbIo,
  IN  UINT8                EventEndpoint,
  OUT IBT_VERSION          *Ver,
  OUT EFI_STATUS           *Why,
  OUT BOOLEAN              *SawLe
  )
{
  UINT8    Cmd[IBT_READ_VERSION_CMD_SIZE];
  UINT8    Packet[64];
  UINT8    Event[64];
  UINTN    Have;
  UINTN    Got;
  UINTN    Index;
  UINTN    Trace;
  UINT32   UsbStatus;
  IBT_EVT  Result;

  *SawLe = FALSE;
  *Why = IbrSendCommand (UsbIo, Cmd, IbtBuildReadVersion (Cmd, sizeof (Cmd)));
  if (EFI_ERROR (*Why)) {
    return IbtEvtIncomplete;
  }

  Have   = 0;
  Result = IbtEvtIncomplete;
  for (Index = 0; Index < IBR_INT_READS && Result == IbtEvtIncomplete; ++Index) {
    Got  = sizeof (Packet);
    *Why = UsbIo->UsbSyncInterruptTransfer (UsbIo, EventEndpoint, Packet, &Got, IBR_INT_TIMEOUT_MS, &UsbStatus);
    //
    // Trace each read (status, length, first bytes): the only view we get of what this USB stack returns.
    //
    if (Index < IBR_TRACE_READS) {
      IbrAppend ("[%r %u", *Why, (UINT32)Got);
      for (Trace = 0; Trace < MIN (Got, sizeof (Packet)) && Trace < 8; ++Trace) {
        IbrAppend (" %02x", Packet[Trace]);
      }

      IbrAppend ("] ");
    }
    //
    // Got comes from firmware; never trust it past the buffer.
    //
    if (EFI_ERROR (*Why) || (Got > sizeof (Packet))) {
      break;
    }

    //
    // sizeof (Packet) == sizeof (Event), so a runaway event starts over here.
    //
    if (Have + Got > sizeof (Event)) {
      Have = 0;
    }

    CopyMem (Event + Have, Packet, Got);
    Have  += Got;
    Result = IbtParseVersionEvent (Event, Have, Ver);
    if (Result == IbtEvtOther) {
      //
      // An LE Meta event means LE scanning is running, which only the operational firmware can do.
      //
      *SawLe |= (Event[0] == IBT_EVT_LE_META);
      Have    = 0;   // an unrelated event; keep waiting for ours
      Result = IbtEvtIncomplete;
    }
  }

  IbrAppend ("reads %u: ", (UINT32)Index);
  return Result;
}

/**
  Find the interrupt IN endpoint of interface 0, which carries HCI events.
**/
STATIC
BOOLEAN
IbrFindEventEndpoint (
  IN  EFI_USB_IO_PROTOCOL  *UsbIo,
  OUT UINT8                *Endpoint
  )
{
  EFI_USB_INTERFACE_DESCRIPTOR  Interface;
  EFI_USB_ENDPOINT_DESCRIPTOR   Ep;
  UINT8                         Index;

  if (  EFI_ERROR (UsbIo->UsbGetInterfaceDescriptor (UsbIo, &Interface))
     || (Interface.InterfaceNumber != 0))
  {
    return FALSE;
  }

  for (Index = 0; Index < Interface.NumEndpoints; ++Index) {
    if (  !EFI_ERROR (UsbIo->UsbGetEndpointDescriptor (UsbIo, Index, &Ep))
       && ((Ep.Attributes & 0x03) == 0x03)
       && ((Ep.EndpointAddress & 0x80) != 0))
    {
      *Endpoint = Ep.EndpointAddress;
      return TRUE;
    }
  }

  return FALSE;
}

/**
  Handle one UsbIo instance if it is interface 0 of 8087:0029.
**/
STATIC
VOID
IbrHandleUsbIo (
  IN EFI_HANDLE  Handle
  )
{
  EFI_USB_IO_PROTOCOL        *UsbIo;
  EFI_USB_DEVICE_DESCRIPTOR  Device;
  UINT8                      Endpoint;
  UINT8                      Cmd[IBT_RESET_CMD_SIZE];
  IBT_VERSION                Ver;
  IBT_EVT                    Result;
  EFI_STATUS                 Why;
  BOOLEAN                    Reset;
  BOOLEAN                    SawLe;

  if (  EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo))
     || EFI_ERROR (UsbIo->UsbGetDeviceDescriptor (UsbIo, &Device))
     || (Device.IdVendor != IBT_VID)
     || (Device.IdProduct != IBT_PID)
     || !IbrFindEventEndpoint (UsbIo, &Endpoint))
  {
    return;
  }

  if (mIbrProbes >= IBR_MAX_PROBES) {
    return;
  }

  IbrAppend ("%a%a", mIbrProbes > 0 ? "; " : "", mIbrResetSent ? "after reset: " : "8087:0029: ");
  ++mIbrProbes;

  ZeroMem (&Ver, sizeof (Ver));
  Result = IbrReadVersion (UsbIo, Endpoint, &Ver, &Why, &SawLe);
  if (Result == IbtEvtVersion) {
    IbrAppend ("hw %02x/%02x fw 0x%02x", Ver.HwPlatform, Ver.HwVariant, Ver.FwVariant);
    Reset = IbtNeedsReset (&Ver);
  } else if (SawLe && (Result == IbtEvtIncomplete)) {
    IbrAppend ("no version reply, LE events: operational fw");
    Reset = TRUE;
  } else {
    IbrAppend ("no version reply (%a, %r)", Result == IbtEvtFailed ? "rejected" : "timeout", Why);
    //
    // Only a silent or refusing controller is reset. Any other transfer error
    // means this USB stack cannot talk to it, and resetting would hit cold boots too.
    //
    Reset = (Result == IbtEvtFailed) || (Why == EFI_TIMEOUT);
  }

  if (!Reset) {
    IbrAppend (", ok");
  } else if (mIbrResetSent) {
    IbrAppend (", not reset again");
  } else if (mIbrProbeOnly) {
    IbrAppend (", probe: would reset");
  } else {
    Why           = IbrSendCommand (UsbIo, Cmd, IbtBuildResetToBootloader (Cmd, sizeof (Cmd)));
    mIbrResetSent = !EFI_ERROR (Why);
    IbrAppend (", reset sent - %r", Why);
    //
    // The device drops off the bus now; UsbIo must not be used again.
    //
    gBS->Stall (IBR_RESET_SETTLE_US);
  }

  IbrPublish (mIbrStatus);
}

STATIC
VOID
EFIAPI
IbrOnUsbIo (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE  Handle;
  UINTN       Size;

  while (TRUE) {
    Size = sizeof (Handle);
    if (EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, mIbrRegistration, &Size, &Handle))) {
      break;
    }

    IbrHandleUsbIo (Handle);
  }
}

/**
  Accept only the optional "probe" argument.
**/
STATIC
CONST CHAR8 *
IbrGetOptions (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  OC_FLEX_ARRAY              *Options;
  CONST CHAR8                *Reason;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (EFI_ERROR (Status)) {
    return "cannot read driver arguments";
  }

  Status = OcParseLoadOptions (LoadedImage, &Options);
  if (Status == EFI_NOT_FOUND) {
    return NULL;
  }

  if (EFI_ERROR (Status)) {
    return "cannot parse driver arguments";
  }

  mIbrProbeOnly = OcHasParsedVar (Options, L"probe", OcStringFormatUnicode);
  Reason        = (Options->Count == (mIbrProbeOnly ? 1U : 0U)) ? NULL : "unknown driver argument";
  OcFlexArrayFree (&Options);
  return Reason;
}

EFI_STATUS
EFIAPI
IntelBtResetEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS   Status;
  EFI_EVENT    Event;
  EFI_HANDLE   *Handles;
  UINTN        Count;
  UINTN        Index;
  CONST CHAR8  *Reason;
  CHAR8        Waiting[sizeof (mIbrStatus)];

  Reason = IbrGetOptions (ImageHandle);
  if (Reason != NULL) {
    AsciiSPrint (mIbrStatus, sizeof (mIbrStatus), "skipped: %a", Reason);
    IbrPublish (mIbrStatus);
    return EFI_SUCCESS;
  }

  AsciiSPrint (mIbrStatus, sizeof (mIbrStatus), "%a", mIbrProbeOnly ? "probe; " : "");

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, IbrOnUsbIo, NULL, &Event);
  if (!EFI_ERROR (Status)) {
    Status = gBS->RegisterProtocolNotify (&gEfiUsbIoProtocolGuid, Event, &mIbrRegistration);
    if (EFI_ERROR (Status)) {
      gBS->CloseEvent (Event);
    }
  }

  if (!EFI_ERROR (Status)) {
    //
    // A new registration also returns the handles installed before it, so one
    // signal handles every existing UsbIo exactly once, at TPL_CALLBACK. Later
    // ones (OpenCore ConnectDrivers, re-enumeration after the reset) follow.
    //
    gBS->SignalEvent (Event);
  } else {
    IbrAppend ("no UsbIo notify - %r; ", Status);
    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles);
    if (!EFI_ERROR (Status)) {
      for (Index = 0; Index < Count; ++Index) {
        IbrHandleUsbIo (Handles[Index]);
      }

      FreePool (Handles);
    }
  }

  if (mIbrProbes == 0) {
    //
    // Overwritten when the device shows up later (OpenCore ConnectDrivers).
    //
    AsciiSPrint (Waiting, sizeof (Waiting), "%a8087:0029 not seen yet", mIbrStatus);
    IbrPublish (Waiting);
  }

  return EFI_SUCCESS;
}
