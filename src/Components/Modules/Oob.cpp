#include "Oob.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Game/Dvars.hpp"
#include "Logger.hpp"
#include "Network.hpp"
#include "RCon.hpp"

#include <mutex>

// IW4x-32: the out-of-band query limiter.
//
// getStatus, getInfo and getPlaylist are answered to anyone who asks - over UDP, where the source
// in the header is the sender's to choose. A ~15-byte ask buys this server its whole info string
// plus a line per player, or the entire playlist buffer: aimed at a third party that is
// amplification, aimed here it is frame time. Only rcon had a limiter. This is the rest of it,
// ioquake3's SVC_RateLimit in shape: a per-source token bucket AND a global one per command, both
// holding the numbers of OobLimiterCore.hpp, whose replay (iw4x32/tools/oob_limiter_selftest.cpp)
// is what proves the numbers - the burst a flood gets, the neighbour it must not starve, the
// browser polling every 2 s that must never see a drop.
//
// What a dropped query costs: nothing on the wire (we answer nothing - a refusal is still bytes
// at the victim) and, in total, at most one console line per second however hard the flood - not
// one line per packet, which is how the old playlist handler turned the log into the attack.
//
// What it must not break (owner, 2026-12-20): server browsers and IW4MAdmin. A source polling
// getStatus every 2 s spends 0.5 asks/s against a 2/s refill, and the burst absorbs the asks that
// land before it refilled - that is a gate in the replay, not a hope. Loopback (a tool on the
// box) and every RconWhitelistAdd address are exempt, and sv_oobRateLimit 0 gives back the
// server exactly as it was - the challenge rule below included, because that rule ships inside
// this switch and an owner turning it off gets the old server back, byte for byte. The dvars are
// DVAR_NONE: no stock client, browser or IW4MAdmin poll can see them, and nothing here touches
// the protocol, the connect string, a userinfo key or serverinfo - a stock-style server still
// answers a stock ask exactly as before, it just stops answering floods.
//
// The numbers stay in the core (Defaults); the dvars retune the two rates an owner might want to
// move - the global status budget and the playlist per-source rate - and nothing else. Burst
// shapes, the table bound and the challenge window are the limiter's own rules, not knobs.

namespace Components
{
  namespace
  {
    namespace Policy = OobLimiterPolicy;

    Dvar::Var RateLimitOn; // sv_oobRateLimit
    Dvar::Var StatusRate; // sv_oobRateLimitStatus  (getStatus+getInfo, answers/s for the server)
    Dvar::Var PlaylistRate; // sv_oobRateLimitPlaylist (getPlaylist answers/min per source)

    Policy::State LimiterState;
    std::mutex LimiterLock; // packet callbacks own one thread today; a flood fix must never
                            // become a data race tomorrow

    // Console lines: at most ONE per second from everything this module says, counting what it
    // skipped. The printer is the game's own, so the line goes out on whatever thread answers the
    // packet - the same the old handlers printed from, once per second in total, however hard the
    // flood. The playlist handler counts its answered asks through the same window
    // (Oob::NotePlaylistAnswer): a flood that the limiter lets through 12 per source per minute
    // would otherwise still be one console line per answer.
    //
    int NoteWindowStart;
    int DroppedInWindow;
    int AnsweredInWindow;

    void FlushNotes(const long long nowMs)
    {
      if (nowMs - NoteWindowStart < 1000)
      {
        return;
      }
      if (DroppedInWindow)
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Oob: dropped {} queries in the last second\n", DroppedInWindow);
      }
      if (AnsweredInWindow)
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Oob: answered {} playlist requests in the last second\n", AnsweredInWindow);
      }
      NoteWindowStart = static_cast<int>(nowMs);
      DroppedInWindow = 0;
      AnsweredInWindow = 0;
    }

    void CountDrop(const long long nowMs)
    {
      FlushNotes(nowMs);
      ++DroppedInWindow;
    }

    // A dvar that does not exist yet (before OnDvarInit) reads as its DEFAULT, never as 0: an
    // int read of 0 here would silently take away the global bank, and a bool read of false
    // would switch the limiter off during the startup window.
    //
    int ReadInt(Dvar::Var var, const int fallback)
    {
      const auto* raw = var.get<Game::dvar_t*>();
      return raw != nullptr ? raw->current.integer : fallback;
    }

    // The core's numbers with the owner's two dvars in them.
    //
    Policy::Limits CurrentLimits()
    {
      Policy::Limits limits = Policy::Defaults;
      limits.GlobalPerSecond[Policy::STATUS] = ReadInt(StatusRate, static_cast<int>(Policy::Defaults.GlobalPerSecond[Policy::STATUS]));
      limits.SourcePerSecond[Policy::PLAYLIST] = ReadInt(PlaylistRate, static_cast<int>(Policy::Defaults.SourcePerSecond[Policy::PLAYLIST] * 60.0)) / 60.0;
      return limits;
    }

    // Is a g_password set? The same read the playlist handler itself makes.
    //
    bool PlaylistHasPassword()
    {
      const char* password = *Game::g_password ? (*Game::g_password)->current.string : "";
      return password != nullptr && password[0] != '\0';
    }

    // The engine's own challenge table of the pinned x64 image (sha256
    // 76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde) - read off SV_GetChallenge
    // (FUN_140236AC0) and the connect handler (FUN_140235A10), and re-checked against the image
    // by iw4x32/tools/check_oob_limits.py, gate "evidence":
    //
    //   0x14023B15A  the dispatcher's getchallenge branch: LEA RDX,[rip+...] names the string
    //                "getchallenge" (0x14039DAC8) for the strcmp chain; it calls SV_GetChallenge
    //                with the source's netadr.
    //   0x1464EA290  the 1024-entry table (the walk CMP EBX,0x400 / ADD RDI,0x40 at
    //                0x140236B98/0x140236B85), stride 0x40 (the slot scale shl 6 at 0x140236C18
    //                and 0x140235DFB). Entry layout as SV_GetChallenge itself writes it:
    //                +0x00 netadr (its type, the 4 IPv4 bytes at +0x04), +0x14 the challenge
    //                (two rand()s XORed, 0x140236BDA), +0x1c the serverTime the challenge was
    //                handed out at - written on EVERY issue path, new slot and reused slot, at
    //                0x140236C3D - , +0x24 0 at issue (0x140236BF5) and the elapsed serverTime of
    //                the connect that consumed the slot (0x140235E18), +0x28 the in-use flag the
    //                connect sets to 1 (0x140235E20) and SV_GetChallenge's free-slot test reads
    //                (CMP dword [RDI+0x28],0 at 0x140236B20), +0x2c the guid[0x11]
    //                (LEA RAX,[0x1464ea2bc] at 0x140236C0E).
    //   0x14340CB00  the serverTime both timestamps come from.
    //
    // "netadr matches, a challenge is live (+0x28 still 0) and +0x1c is inside the window" is
    // the freshness rule the passwordless iw4x32Ident ask uses (AllowIdent below): a slot the
    // connect consumed (+0x28 = 1) cannot vouch for a later ask. The window is a signed
    // difference, so the weeks-apart msec wrap reads as "not recent" rather than answering for
    // 49 days. A scan of a table whose size the engine itself fixes, on one thread, only for an
    // ident ask - not a command a browser or a flood is ever pointed at.
    //
    // IW4x-32 (fix/x64-playlist-join, 2026-12-23): getPlaylist does NOT use this rule any more.
    // A dedicated server registers party_enable 1 (Party.cpp), so its getinfo says matchtype 1
    // and every client joining from the browser or an iw4x:// link - ours and stock IW4x alike -
    // sends getPlaylist straight after getinfo, BEFORE any getchallenge (Party.cpp, the
    // PARTY_LOBBY branch). Requiring a challenge first dropped every such ask: "Playlist request
    // timed out." on every join, which broke the stock-join compatibility rule. The playlist
    // answer stays bounded by its own bucket (2 at once, one per 5 s per source - so a forged
    // source aims at most that at one victim) and the source table's bound.
    //
    volatile const unsigned char* const ChallengeTable = reinterpret_cast<volatile const unsigned char*>(0x1464EA290);
    volatile const int* const ServerTime = reinterpret_cast<volatile const int*>(0x14340CB00);

    constexpr int ChallengeSlots = 1024;
    constexpr int ChallengeStride = 0x40;
  }

  bool Oob::Allow(const Network::Address& address, const int rule)
  {
    const auto* on = RateLimitOn.get<Game::dvar_t*>();
    if (on != nullptr && !on->current.enabled)
    {
      return true; // the owner asked for the server exactly as it was
    }

    if (address.isLoopback())
    {
      return true; // a tool on the box
    }

    if (RCon::IsAddressWhitelisted(address))
    {
      return true; // the operator's own list
    }

    const auto nowMs = static_cast<long long>(Game::Sys_Milliseconds());
    std::lock_guard lock(LimiterLock);
    const auto allowed = Policy::Allow(LimiterState, CurrentLimits(), rule, address.getIP().full, nowMs);
    if (!allowed)
    {
      CountDrop(nowMs);
    }
    return allowed;
  }

  bool Oob::Allow(const Network::Address& address, const int rule, [[maybe_unused]] const std::string& data)
  {
    if (!Allow(address, rule))
    {
      return false;
    }

    // getPlaylist is answered on the bucket alone - no challenge rule: the joining client asks
    // for it BEFORE its getchallenge (see the challenge-table comment above), so a challenge
    // rule here refuses every join from the browser or an iw4x:// link.
    //
    return true;
  }

  bool Oob::AllowIdent(const Network::Address& address)
  {
    const auto* on = RateLimitOn.get<Game::dvar_t*>();
    if (on != nullptr && !on->current.enabled)
    {
      return true; // the owner asked for the server exactly as it was
    }

    if (address.isLoopback())
    {
      return true; // a tool on the box
    }

    if (RCon::IsAddressWhitelisted(address))
    {
      return true; // the operator's own list
    }

    // The bucket first, so a flood of ident asks costs it tokens before it costs this server
    // the challenge-table scan below (the playlist handler keeps the same order).
    //
    const auto nowMs = static_cast<long long>(Game::Sys_Milliseconds());
    std::lock_guard lock(LimiterLock);
    if (!Policy::AllowIdent(LimiterState, CurrentLimits(), address.getIP().full, nowMs))
    {
      CountDrop(nowMs);
      return false;
    }

    // The ident reply is a whole chain and a signature to a source nobody proved they own -
    // the same reflection shape as the open playlist, so the same freshness rule: answer only
    // a source that completed a getchallenge recently, unless the server has a password
    // (the operator's own gate, as for the playlist).
    //
    if (!PlaylistHasPassword() && !HasRecentEngineChallenge(address))
    {
      return false;
    }

    return true;
  }

  void Oob::NotePlaylistAnswered()
  {
    const auto nowMs = static_cast<long long>(Game::Sys_Milliseconds());
    std::lock_guard lock(LimiterLock);
    FlushNotes(nowMs);
    ++AnsweredInWindow;
  }

  bool Oob::HasRecentEngineChallenge(const Network::Address& address)
  {
    const auto ip = address.getIP().full;
    if (ip == 0)
    {
      return false;
    }

    const auto now = *ServerTime;
    for (auto slot = 0; slot < ChallengeSlots; ++slot)
    {
      const auto* entry = ChallengeTable + static_cast<std::ptrdiff_t>(slot) * ChallengeStride;
      const auto entryIp = *reinterpret_cast<const volatile std::uint32_t*>(entry + 4); // netadr: type, then ip
      if (entryIp != ip)
      {
        continue;
      }
      const auto challenge = *reinterpret_cast<const volatile std::int32_t*>(entry + 0x14);
      const auto issueTime = *reinterpret_cast<const volatile std::int32_t*>(entry + 0x1c);
      const auto inUse = *reinterpret_cast<const volatile std::int32_t*>(entry + 0x28);
      if (challenge != 0 && inUse == 0 && (now - issueTime) >= 0 && (now - issueTime) <= Policy::CHALLENGE_WINDOW_MS)
      {
        return true;
      }
    }
    return false;
  }

  Oob::Oob()
  {
    Events::OnDvarInit([]
    {
      // Registered at dvar init, not at DLL load (see SceneUpscale's comment - the same CRT start
      // that deadlocks on a dvar made too early). DVAR_NONE: none of these names a serverinfo or
      // systeminfo key; a stock client cannot see any of them (the compatibility rule). The
      // handlers these guard answer on a client start too, so the dvars exist everywhere and
      // ReadInt keeps the defaults until they do.
      //
      RateLimitOn = Dvar::Register<bool>("sv_oobRateLimit", true, Game::DVAR_NONE,
                                         "Rate-limit unauthenticated getStatus/getInfo/getPlaylist queries (anti-amplification)");
      StatusRate = Dvar::Register<int>("sv_oobRateLimitStatus", 400, 1, 100000, Game::DVAR_NONE,
                                       "Answers per second for getStatus+getInfo across the whole server");
      PlaylistRate = Dvar::Register<int>("sv_oobRateLimitPlaylist", 12, 1, 600, Game::DVAR_NONE,
                                         "getPlaylist answers per minute per source");
    });
  }
}
