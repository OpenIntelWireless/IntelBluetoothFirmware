/*
  ibtprobe: ask the Intel AX200 (8087:0029) for its HCI Read Version from macOS
  and say whether it is in bootloader (0x06) or operational (0x23) firmware.
  With --reset it also sends the same Intel Reset as IntelBtReset.efi.

  Only works while no driver holds the device (the broken state, or before IBF).
  Build: tools/build_probe.sh. Run: ./ibtprobe [--reset | --force-reset]
  --force-reset sends the Intel Reset even when the controller does not answer.

  SPDX-License-Identifier: BSD-3-Clause
*/

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <stdio.h>
#include <string.h>

#include "../src/IntelBtHci.h"

static UInt8   gBuf[64];
static UInt32  gGot;
static IOReturn gRes = kIOReturnNotResponding;

static void
ReadDone (void *refcon, IOReturn result, void *arg0)
{
  (void)refcon;
  gRes = result;
  gGot = (UInt32)(uintptr_t)arg0;
  CFRunLoopStop (CFRunLoopGetCurrent ());
}

static IOReturn
SendCmd (IOUSBInterfaceInterface650 **intf, UInt8 *cmd, UInt16 len)
{
  IOUSBDevRequestTO req = { 0 };

  req.bmRequestType     = 0x20; // class, host-to-device, device recipient (btusb)
  req.bRequest          = 0;
  req.wLength           = len;
  req.pData             = cmd;
  req.noDataTimeout     = 100;
  req.completionTimeout = 100;
  return (*intf)->ControlRequestTO (intf, 0, &req);
}

int
main (int argc, char **argv)
{
  int                          doReset = (argc > 1 && strcmp (argv[1], "--reset") == 0);
  int                          force   = (argc > 1 && strcmp (argv[1], "--force-reset") == 0);
  CFMutableDictionaryRef       match;
  io_service_t                 dev;
  io_iterator_t                it;
  io_service_t                 ifSvc = 0;
  IOCFPlugInInterface          **plug;
  IOUSBInterfaceInterface650   **intf;
  SInt32                       score;
  UInt8                        nEp, pipeIn = 0, i;
  UInt8                        cmd[16];
  UInt32                       have = 0;
  UInt8                        evt[64];
  IBT_VERSION                  ver;
  IBT_EVT                      r = IbtEvtIncomplete;
  int                          tries;
  int                          vid = IBT_VID, pid = IBT_PID;
  CFRunLoopSourceRef           src;
  IOReturn                     kr;

  match = IOServiceMatching ("IOUSBHostDevice");
  CFDictionarySetValue (match, CFSTR ("idVendor"), CFNumberCreate (NULL, kCFNumberIntType, &vid));
  CFDictionarySetValue (match, CFSTR ("idProduct"), CFNumberCreate (NULL, kCFNumberIntType, &pid));
  dev = IOServiceGetMatchingService (kIOMainPortDefault, match);
  if (dev == 0) {
    printf ("8087:0029 not found\n");
    return 1;
  }

  // Interface 0 is the child IOUSBHostInterface with bInterfaceNumber 0.
  IORegistryEntryGetChildIterator (dev, kIOServicePlane, &it);
  for (io_service_t c; (c = IOIteratorNext (it)) != 0;) {
    CFTypeRef n = IORegistryEntryCreateCFProperty (c, CFSTR ("bInterfaceNumber"), NULL, 0);
    int       v = -1;
    if (n != NULL) {
      CFNumberGetValue (n, kCFNumberIntType, &v);
      CFRelease (n);
    }

    if ((v == 0) && (ifSvc == 0)) {
      ifSvc = c;
    } else {
      IOObjectRelease (c);
    }
  }

  if (ifSvc == 0) {
    printf ("interface 0 not found\n");
    return 1;
  }

  kr = IOCreatePlugInInterfaceForService (ifSvc, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
  if (kr != kIOReturnSuccess) {
    printf ("plugin: 0x%x\n", kr);
    return 1;
  }

  (*plug)->QueryInterface (plug, CFUUIDGetUUIDBytes (kIOUSBInterfaceInterfaceID650), (LPVOID *)&intf);
  (*plug)->Release (plug);
  kr = (*intf)->USBInterfaceOpen (intf);
  if (kr != kIOReturnSuccess) {
    printf ("USBInterfaceOpen: 0x%x (a driver holds it?)\n", kr);
    return 1;
  }

  (*intf)->GetNumEndpoints (intf, &nEp);
  for (i = 1; i <= nEp; i++) {
    UInt8 dir, num, type, interval;
    UInt16 mps;
    (*intf)->GetPipeProperties (intf, i, &dir, &num, &type, &mps, &interval);
    if ((dir == kUSBIn) && (type == kUSBInterrupt)) {
      pipeIn = i;
      printf ("interrupt IN pipe %u ep 0x%02x mps %u interval %u\n", i, num | 0x80, mps, interval);
    }
  }

  if (pipeIn == 0) {
    printf ("no interrupt IN pipe\n");
    goto out;
  }

  (*intf)->CreateInterfaceAsyncEventSource (intf, &src);
  CFRunLoopAddSource (CFRunLoopGetCurrent (), src, kCFRunLoopDefaultMode);

  // Start the event read before sending, then collect up to 8 packets.
  for (tries = 0; tries < 8 && r == IbtEvtIncomplete; tries++) {
    gRes = kIOReturnNotResponding;
    kr = (*intf)->ReadPipeAsync (intf, pipeIn, gBuf, sizeof (gBuf), ReadDone, NULL);
    if (kr != kIOReturnSuccess) {
      printf ("ReadPipeAsync: 0x%x\n", kr);
      break;
    }

    if (tries == 0) {
      kr = SendCmd (intf, cmd, (UInt16)IbtBuildReadVersion (cmd, sizeof (cmd)));
      printf ("Read Version sent: 0x%x\n", kr);
    }

    if (CFRunLoopRunInMode (kCFRunLoopDefaultMode, 3.0, false) == kCFRunLoopRunTimedOut) {
      (*intf)->AbortPipe (intf, pipeIn);
      printf ("no event within 3 s\n");
      break;
    }

    if (gRes != kIOReturnSuccess) {
      printf ("read: 0x%x\n", gRes);
      break;
    }

    printf ("event:");
    for (i = 0; i < gGot; i++) {
      printf (" %02x", gBuf[i]);
    }

    printf ("\n");
    if (have + gGot <= sizeof (evt)) {
      memcpy (evt + have, gBuf, gGot);
      have += gGot;
    }

    r = IbtParseVersionEvent (evt, have, &ver);
    if (r == IbtEvtOther) {
      have = 0;     // skip an unrelated event
      r    = IbtEvtIncomplete;
    }
  }

  if (r != IbtEvtVersion) {
    printf ("no valid version reply (%d)\n", r);
    if (force) {
      kr = SendCmd (intf, cmd, (UInt16)IbtBuildResetToBootloader (cmd, sizeof (cmd)));
      printf ("forced Intel Reset sent: 0x%x\n", kr);
    }

    goto out;
  }

  printf (
    "hw_platform 0x%02x hw_variant 0x%02x hw_rev 0x%02x fw_variant 0x%02x (%s) fw_rev 0x%02x build %u-%u.%u patch %u\n",
    ver.HwPlatform, ver.HwVariant, ver.HwRevision, ver.FwVariant,
    ver.FwVariant == IBT_FW_BOOTLOADER ? "bootloader" : ver.FwVariant == IBT_FW_OPERATIONAL ? "operational" : "?",
    ver.FwRevision, ver.FwBuildNum, ver.FwBuildWw, 2000 + ver.FwBuildYy, ver.FwPatchNum
    );
  printf ("IntelBtReset would %s\n", IbtNeedsReset (&ver) ? "RESET" : "do nothing");

  if (doReset && IbtNeedsReset (&ver)) {
    kr = SendCmd (intf, cmd, (UInt16)IbtBuildResetToBootloader (cmd, sizeof (cmd)));
    printf ("Intel Reset sent: 0x%x (the device now drops off USB and re-enumerates)\n", kr);
  }

out:
  (*intf)->USBInterfaceClose (intf);
  (*intf)->Release (intf);
  return 0;
}
