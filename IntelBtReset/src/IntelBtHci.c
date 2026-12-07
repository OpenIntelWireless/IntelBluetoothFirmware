/** @file
  Pure Intel Bluetooth HCI helpers. See IntelBtHci.h.

  Copyright (c) 2026, d3vl0pr. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/

#include "IntelBtHci.h"

UINTN
IbtBuildReadVersion (
  OUT UINT8  *Buf,
  IN  UINTN  Size
  )
{
  if (Size < IBT_READ_VERSION_CMD_SIZE) {
    return 0;
  }

  Buf[0] = (UINT8)(IBT_OP_READ_VERSION & 0xFF);
  Buf[1] = (UINT8)(IBT_OP_READ_VERSION >> 8);
  Buf[2] = 0;
  return IBT_READ_VERSION_CMD_SIZE;
}

UINTN
IbtBuildResetToBootloader (
  OUT UINT8  *Buf,
  IN  UINTN  Size
  )
{
  if (Size < IBT_RESET_CMD_SIZE) {
    return 0;
  }

  Buf[0]  = (UINT8)(IBT_OP_RESET & 0xFF);
  Buf[1]  = (UINT8)(IBT_OP_RESET >> 8);
  Buf[2]  = 8;
  Buf[3]  = 0x01;   // reset_type: hard
  Buf[4]  = 0x01;   // patch_enable
  Buf[5]  = 0x01;   // ddc_reload
  Buf[6]  = 0x00;   // boot_option
  Buf[7]  = 0x00;   // boot_param, LE32
  Buf[8]  = 0x00;
  Buf[9]  = 0x00;
  Buf[10] = 0x00;
  return IBT_RESET_CMD_SIZE;
}

IBT_EVT
IbtParseVersionEvent (
  IN  CONST UINT8  *Evt,
  IN  UINTN        Len,
  OUT IBT_VERSION  *Ver
  )
{
  UINTN   Plen;
  UINT16  Opcode;

  if (Len < 2) {
    return IbtEvtIncomplete;
  }

  Plen = Evt[1];
  if (Len < 2 + Plen) {
    return IbtEvtIncomplete;
  }

  if (Evt[0] == IBT_EVT_CMD_STATUS) {
    //
    // status, ncmd, opcode. Only a non-zero status for our opcode ends the wait.
    //
    if (Plen < 4) {
      return IbtEvtOther;
    }

    Opcode = (UINT16)(Evt[4] | (Evt[5] << 8));
    return (Opcode == IBT_OP_READ_VERSION && Evt[2] != 0) ? IbtEvtFailed : IbtEvtOther;
  }

  if ((Evt[0] != IBT_EVT_CMD_COMPLETE) || (Plen < 3)) {
    return IbtEvtOther;
  }

  Opcode = (UINT16)(Evt[3] | (Evt[4] << 8));
  if (Opcode != IBT_OP_READ_VERSION) {
    return IbtEvtOther;
  }

  //
  // ncmd + opcode + the 10-byte legacy reply. A TLV controller answers longer.
  //
  if (Plen != 3 + sizeof (IBT_VERSION)) {
    return IbtEvtFailed;
  }

  Ver->Status     = Evt[5];
  Ver->HwPlatform = Evt[6];
  Ver->HwVariant  = Evt[7];
  Ver->HwRevision = Evt[8];
  Ver->FwVariant  = Evt[9];
  Ver->FwRevision = Evt[10];
  Ver->FwBuildNum = Evt[11];
  Ver->FwBuildWw  = Evt[12];
  Ver->FwBuildYy  = Evt[13];
  Ver->FwPatchNum = Evt[14];
  return (Ver->Status == 0) ? IbtEvtVersion : IbtEvtFailed;
}

BOOLEAN
IbtNeedsReset (
  IN CONST IBT_VERSION  *Ver
  )
{
  return Ver->Status == 0
         && Ver->HwPlatform == IBT_HW_PLATFORM
         && Ver->HwVariant >= IBT_HW_VARIANT_MIN
         && Ver->HwVariant <= IBT_HW_VARIANT_MAX
         && Ver->FwVariant == IBT_FW_OPERATIONAL;
}
