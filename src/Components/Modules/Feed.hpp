#pragma once

namespace Components
{
  // IW4x-32: the kill feed at 32 players. One notice is one formatted string the game builds and
  // hands to the feed, and at 32 slots that string arrives far faster than the feed can be read: a
  // bot round spends a minute on the same two names, and the distinct kills after it are more lines
  // than there is room for above the scoreboard.
  //
  // This is the door. It reads a notice on its way to the feed, asks DensityLayout whether the line
  // it would make repeats the one already on top or is one line too many, and either hands it over
  // untouched or keeps it out - printing what it kept out when the player asks for that.
  //
  // Strictly client-side: nothing here reaches the server, the connect string, the userinfo or a
  // fastfile, and every switch below defaults to the stock feed. What it does not do is pull a line
  // back off the screen: a notice already printed is drawn by the game and is out of reach from
  // here, which is why the cap refuses the notice that would overflow rather than the line already
  // up (see FeedPolicy).
  class Feed final : public Component
  {
  public:
    Feed();

    // The four dvars below, from Events::OnDvarInit - a dvar registered while the DLL loads hangs
    // the x64 game on the CopyString allocator it has not initialised yet (the same note as in Wide).
    // Until they exist every one of them reads as 0 / off, which is the stock feed.
    //
    static void RegisterDvars();

    // iw4x32_killfeed_max: how many lines the feed may be made of at one moment. 0 (the default) is
    // the stock feed and costs one integer test; the most it will take is FeedPolicy::MAX_ROWS.
    //
    static Dvar::Var Max;

    // iw4x32_killfeed_window: how long a repeat stays a repeat, in ms. 0 = as long as the cap's own
    // lines can still be on screen (max x iw4x32_killfeed_age), the only span in which collapsing
    // one of them changes what the player sees.
    //
    static Dvar::Var Window;

    // iw4x32_killfeed_age: how long a line already printed counts as still being on screen.
    //
    static Dvar::Var LineAge;

    // iw4x32_killfeed_log (off): print what the door kept out, so a collapsed round loses nothing
    // a player cannot go and read.
    //
    static Dvar::Var Log;

    // "killfeedstat": what the feed did this level, what the switches are set to, and whether the
    // door is on at all.
    //
    static void PrintFeed();

    // The notice printer, as the image declares it: nine arguments, the last two of them floats.
    // The shape matters more than the names - x64 passes the first four in rcx/rdx/r8/r9 and the
    // rest on the stack, and the two floats come from the caller's shadow slots in xmm0/xmm1, so a
    // stub that spells one of them as an int forwards the wrong thing to the printer. Read off the
    // one call site in the image (0x1400AF242, the tail of the obituary handler at 0x1400AEF70):
    //
    //   ecx  localClientNum         rdx attacker name       r8 attacker colour code
    //   r9   victim name            [rsp+0x20] victim colour code
    //   [rsp+0x28] the kill token the game hashes out of the means of death ("killiconheadshot")
    //   xmm0 / xmm1  the two colours as floats, which the printer scales into ^ codes
    //   [rsp+0x40] a byte the handler always passes as 0
    //
    using NoticePrint = void (*)(int localClientNum, const char* attacker, std::uint8_t attackerColor,
                                 const char* victim, std::uint8_t victimColor, std::uint64_t mark,
                                 float attackerTint, float victimTint, std::uint8_t flags);

    // The site and the five bytes it holds in the pinned image: `mov [rsp+0x10],rbx` - one whole
    // instruction, writing the same slot wherever it is executed, which is what a trampoline may run
    // elsewhere. The bytes are checked before the hook goes in (InstallNoticeHook).
    //
    static constexpr std::uintptr_t NOTICE_PRINT = 0x1400EBDD0;
    static constexpr std::uint8_t NOTICE_PRINT_STOCK[5] = {0x48, 0x89, 0x5C, 0x24, 0x10};

  private:
    // The door itself: decide, then either forward every argument as it came or not.
    //
    static void ObituaryPrint_Hk(int localClientNum, const char* attacker, std::uint8_t attackerColor,
                                 const char* victim, std::uint8_t victimColor, std::uint64_t mark,
                                 float attackerTint, float victimTint, std::uint8_t flags);

    // The byte check above, then the detour. Off unless the bytes match, and it says so once.
    //
    static void InstallNoticeHook();

    static NoticePrint m_noticePrint;
  };
}
