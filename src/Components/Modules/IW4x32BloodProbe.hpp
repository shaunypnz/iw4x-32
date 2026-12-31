#pragma once

namespace Components
{
  // IW4x-32: why x64 shows little blood (owner, RX 9070, 2026-12-21). On the client, counts every
  // impact-effect lookup the bullet-hit handler makes (0x1400C1840 calls 0x1400C38E0 at 0x1400C18C9),
  // the flesh ones (surface 7), how many found an effect, which weapon/flesh-column found nothing
  // (with impactType and internal name), dumps the loaded FxImpactTable once, and counts the two
  // effect spawns the handler makes (0x1401586D0). Prints IW4X32_BLOOD every 30 s while anything
  // happened. Also fills empty flesh cells from the table's own flesh effects when cg_blood_fill is
  // on (the stock x64 impact table leaves several flesh columns empty - those hits showed no blood).
  class IW4x32BloodProbe : public Component
  {
  public:
    IW4x32BloodProbe();
  };
}
