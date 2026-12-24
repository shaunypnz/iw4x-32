#pragma once

#include "OobLimiterCore.hpp"

namespace Components
{
  // IW4x-32: the out-of-band query limiter (see Oob.cpp and OobLimiterCore.hpp). The decisions
  // live in the core, replayed by iw4x32/tools/oob_limiter_selftest.cpp; this carries the
  // component, the three sv_oobRateLimit* dvars, and the two questions a handler asks before it
  // answers: may this source be answered at all, and did it complete a getchallenge recently.
  class Oob : public Component
  {
  public:
    // Which of the limiter's rules an ask falls under - the same two the core's table spells.
    static constexpr int STATUS = OobLimiterPolicy::STATUS; // getStatus and getInfo, one budget
    static constexpr int PLAYLIST = OobLimiterPolicy::PLAYLIST;

    Oob();

    // Ask before answering an unauthenticated UDP query: false means send NOTHING back.
    // Loopback and RconWhitelistAdd sources are exempt; sv_oobRateLimit 0 disables the whole
    // thing. Dropped queries cost at most one console line per second in total, never one per
    // packet.
    //
    static bool Allow(const Network::Address& address, const int rule);

    // The iw4x32Ident ask (server identity): the core's own ident bucket (burst 4, 1/s per
    // source, OobLimiterCore.hpp) plus the reflection rule - with no g_password set, only an
    // address that completed a getchallenge recently is answered. Same exemptions and the same
    // sv_oobRateLimit off switch as Allow. False means send NOTHING back.
    //
    static bool AllowIdent(const Network::Address& address);

    // The same question for a PLAYLIST-rule ask, with the reflection rule of the task in it:
    // a getPlaylist to a server with no g_password set is answered only to an address that
    // completed a getchallenge in the last 30 s - the connecting client's own flow, which asks
    // for the playlist seconds after its challenge. A passworded ask is gated by the handler's
    // own password check, so it spends only its token. False means send NOTHING back.
    //
    static bool Allow(const Network::Address& address, const int rule, const std::string& data);

    // Count one ANSWERED getPlaylist into the same one-line-per-second window the drops use -
    // the old handler printed a line per request, which is half the reason a playlist flood
    // cost more than the bytes it sent.
    //
    static void NotePlaylistAnswered();

    // Does the engine's own challenge table (see Oob.cpp) hold an unconnected challenge it
    // handed this address in the last 30 s? No handler has to observe getchallenge for it.
    //
    static bool HasRecentEngineChallenge(const Network::Address& address);
  };
}
