#pragma once

namespace Components
{
  // IW4x-32: why x64 deaths show no ragdoll (owner, RX 9070, 2026-12-23). On the client, counts
  // the deaths the obituary handler is called for (0x1400AEF70, through its one call site
  // 0x1400AE896), the ragdolls the engine's own acquire call starts (0x14020A050, called once from
  // the corpse-placement function at 0x1400D3678), and the bodies simulating in the engine's body
  // pool right now (32 x 0xBA0 at 0x141DF3060: in-use +0, state +0x30, states 3/4 simulating -
  // the same form the engine's count function 0x140209E90 sums). Prints IW4X32_RAGDOLL per 30 s
  // once a death happened, and one IW4X32_RAGDOLL;watching line when the client first sits in a
  // live match - so a bots-never-score run reads as deaths=0, not as a probe that never armed. Read-only: every site byte-guarded, no dvar of
  // the engine's is written, ragdoll_enable 0 leaves the stock path exactly as it is.
  class IW4x32RagdollProbe : public Component
  {
  public:
    IW4x32RagdollProbe();
  };
}
