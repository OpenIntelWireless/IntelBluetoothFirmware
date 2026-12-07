/** @file
  Pure Intel Bluetooth HCI helpers for IntelBtReset: build the vendor commands,
  parse the Read Version reply and decide whether a reset is needed. No hardware
  access, so the host test and the macOS probe tool share this file.

  Copyright (c) 2026, d3vl0pr. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#ifndef INTEL_BT_HCI_H
#define INTEL_BT_HCI_H

#include <Base.h>

#define IBT_VID  0x8087
#define IBT_PID  0x0029     // AX200

#define IBT_OP_RESET         0xFC01
#define IBT_OP_READ_VERSION  0xFC05

#define IBT_HW_PLATFORM      0x37
#define IBT_FW_BOOTLOADER    0x06
#define IBT_FW_OPERATIONAL   0x23

//
// Linux btintel.c: the legacy (non-TLV) bootloader hardware, SfP 0x0b to CcP 0x14.
//
#define IBT_HW_VARIANT_MIN  0x0B
#define IBT_HW_VARIANT_MAX  0x14

#define IBT_EVT_CMD_COMPLETE  0x0E
#define IBT_EVT_CMD_STATUS    0x0F
#define IBT_EVT_LE_META       0x3E

#define IBT_READ_VERSION_CMD_SIZE  3
#define IBT_RESET_CMD_SIZE         11

//
// struct intel_version in Linux btintel.h, after the Command Complete header.
//
typedef struct {
  UINT8    Status;
  UINT8    HwPlatform;
  UINT8    HwVariant;
  UINT8    HwRevision;
  UINT8    FwVariant;
  UINT8    FwRevision;
  UINT8    FwBuildNum;
  UINT8    FwBuildWw;
  UINT8    FwBuildYy;
  UINT8    FwPatchNum;
} IBT_VERSION;

typedef enum {
  IbtEvtIncomplete,   // need more bytes
  IbtEvtOther,        // a complete event that is not our reply; skip it
  IbtEvtVersion,      // Ver is filled
  IbtEvtFailed        // our command was rejected or the reply is malformed
} IBT_EVT;

/**
  Write the HCI Read Version command (opcode, plen 0). Returns its size, or 0 if
  Size is too small.
**/
UINTN
IbtBuildReadVersion (
  OUT UINT8  *Buf,
  IN  UINTN  Size
  );

/**
  Write the Intel Reset command that sends a legacy controller back to its
  bootloader, with Linux btintel_reset_to_bootloader's parameters:
  reset_type 1 (hard), patch_enable 1, ddc_reload 1, boot_option 0, boot_param 0.
  Returns its size, or 0 if Size is too small.
**/
UINTN
IbtBuildResetToBootloader (
  OUT UINT8  *Buf,
  IN  UINTN  Size
  );

/**
  Look at the first event in Evt[0..Len). The event is complete when
  Len >= 2 + Evt[1]. Fills Ver only for IbtEvtVersion.
**/
IBT_EVT
IbtParseVersionEvent (
  IN  CONST UINT8  *Evt,
  IN  UINTN        Len,
  OUT IBT_VERSION  *Ver
  );

/**
  TRUE only for a legacy Intel controller that reports operational firmware.
**/
BOOLEAN
IbtNeedsReset (
  IN CONST IBT_VERSION  *Ver
  );

#endif // INTEL_BT_HCI_H
