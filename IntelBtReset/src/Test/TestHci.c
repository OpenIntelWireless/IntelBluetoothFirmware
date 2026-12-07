/** @file
  Host test for IntelBtHci.c. Build and run with Test/run.sh.
  SPDX-License-Identifier: BSD-3-Clause
**/

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../IntelBtHci.h"

int
main (void)
{
  //
  // Captured live on the NUC9 AX200 (operational IBF firmware, build 111 wk53 2019).
  //
  static const UINT8  Live[] = { 0x0e, 0x0d, 0x01, 0x05, 0xfc, 0x00, 0x37, 0x14, 0x00, 0x23, 0x00, 0x6f, 0x35, 0x13, 0x00 };
  UINT8               Evt[32];
  UINT8               Cmd[16];
  IBT_VERSION         Ver;
  UINTN               Len;

  // Commands, byte for byte (Linux btintel_read_version / btintel_reset_to_bootloader).
  static const UINT8  ReadCmd[]  = { 0x05, 0xfc, 0x00 };
  static const UINT8  ResetCmd[] = { 0x01, 0xfc, 0x08, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 };

  assert (IbtBuildReadVersion (Cmd, 2) == 0);
  assert (IbtBuildReadVersion (Cmd, sizeof (Cmd)) == sizeof (ReadCmd));
  assert (memcmp (Cmd, ReadCmd, sizeof (ReadCmd)) == 0);
  assert (IbtBuildResetToBootloader (Cmd, 10) == 0);
  assert (IbtBuildResetToBootloader (Cmd, sizeof (Cmd)) == sizeof (ResetCmd));
  assert (memcmp (Cmd, ResetCmd, sizeof (ResetCmd)) == 0);

  // Live reply: operational -> reset.
  assert (IbtParseVersionEvent (Live, sizeof (Live), &Ver) == IbtEvtVersion);
  assert (Ver.HwPlatform == 0x37 && Ver.HwVariant == 0x14 && Ver.FwVariant == 0x23);
  assert (Ver.FwBuildNum == 0x6f && Ver.FwBuildWw == 0x35 && Ver.FwBuildYy == 0x13);
  assert (IbtNeedsReset (&Ver));

  // Every truncation is incomplete, never a misparse.
  for (Len = 0; Len < sizeof (Live); ++Len) {
    assert (IbtParseVersionEvent (Live, Len, &Ver) == IbtEvtIncomplete);
  }

  // Bootloader -> no reset.
  memcpy (Evt, Live, sizeof (Live));
  Evt[9] = 0x06;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtVersion);
  assert (!IbtNeedsReset (&Ver));

  // Unknown fw variant, other platform, newer (TLV-era) hw variant -> no reset.
  Evt[9] = 0x01;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtVersion && !IbtNeedsReset (&Ver));
  memcpy (Evt, Live, sizeof (Live));
  Evt[6] = 0x36;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtVersion && !IbtNeedsReset (&Ver));
  memcpy (Evt, Live, sizeof (Live));
  Evt[7] = 0x17;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtVersion && !IbtNeedsReset (&Ver));

  // Non-zero status in the reply -> failed.
  memcpy (Evt, Live, sizeof (Live));
  Evt[5] = 0x01;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtFailed);

  // Wrong length for our opcode (a TLV reply) -> failed.
  memcpy (Evt, Live, sizeof (Live));
  Evt[1] = 0x0e;
  Evt[15] = 0;
  assert (IbtParseVersionEvent (Evt, 16, &Ver) == IbtEvtFailed);

  // Command Complete for another opcode -> other.
  memcpy (Evt, Live, sizeof (Live));
  Evt[3] = 0x03;
  Evt[4] = 0x0c;
  assert (IbtParseVersionEvent (Evt, sizeof (Live), &Ver) == IbtEvtOther);

  // Vendor event 0xFF -> other.
  {
    static const UINT8  LeAdv[] = { 0x3e, 0x02, 0x0d, 0x01 };
    // An LE Extended Advertising Report as captured on the NUC9 (operational fw, scan left on) is skipped.
    assert (IbtParseVersionEvent (LeAdv, sizeof (LeAdv), &Ver) == IbtEvtOther);
    static const UINT8  Vendor[] = { 0xff, 0x02, 0x06, 0x00 };
    assert (IbtParseVersionEvent (Vendor, sizeof (Vendor), &Ver) == IbtEvtOther);
  }

  // Command Status: error for our opcode -> failed; success or other opcode -> other.
  {
    UINT8  St[] = { 0x0f, 0x04, 0x01, 0x01, 0x05, 0xfc };
    assert (IbtParseVersionEvent (St, sizeof (St), &Ver) == IbtEvtFailed);
    St[2] = 0x00;
    assert (IbtParseVersionEvent (St, sizeof (St), &Ver) == IbtEvtOther);
    St[2] = 0x01;
    St[4] = 0x03;
    assert (IbtParseVersionEvent (St, sizeof (St), &Ver) == IbtEvtOther);
    St[1] = 0x02;
    assert (IbtParseVersionEvent (St, 4, &Ver) == IbtEvtOther);
  }

  // Command Complete too short to hold an opcode -> other.
  {
    static const UINT8  Short[] = { 0x0e, 0x01, 0x01 };
    assert (IbtParseVersionEvent (Short, sizeof (Short), &Ver) == IbtEvtOther);
  }

  printf ("IntelBtHci: all tests passed\n");
  return 0;
}
