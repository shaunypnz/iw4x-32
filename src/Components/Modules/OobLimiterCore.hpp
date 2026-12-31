#pragma once

// IW4x-32: the out-of-band query limiter, with nothing of the engine in it.
//
// A getStatus ask costs a client about fifteen bytes and buys this server its whole info string
// plus a line per player; a getPlaylist ask buys the entire playlist buffer. The source of a UDP
// packet can be anyone's, so an answer we give without a limit is amplification aimed at whoever
// the header names, and a flood of them costs frame time on top. ioquake3 solved this class with
// SVC_RateLimit; this is ours, and it is the same shape: two token buckets have to agree before a
// query is answered.
//
//   - one bucket per source, so one host cannot spend the server,
//   - one bucket per command (getStatus and getInfo share theirs), so ten thousand sources cannot
//     spend it either - the case a per-source limit alone cannot see, because every address in it
//     is on its very first ask.
//
// The source table is bounded and the least recently heard-of source is the one it forgets: a
// flood must not be able to grow a server's memory the way it grows a reply. A source the table
// forgot simply starts again with a full bucket, which is what a fresh source is entitled to.
//
// Everything that decides an answer is here and it takes time as a number, so it can be replayed
// anywhere without an engine:
//
//   g++ -std=c++20 -O0 -I src/Components/Modules
//       -o oob_selftest iw4x32/tools/oob_limiter_selftest.cpp && ./oob_selftest
//
// iw4x32/tools/check_oob_limits.py re-checks that the numbers in Defaults below are the ones its
// own model replays, and that the three handlers really ask this before they answer. The answers
// take their numbers as a parameter (Limits), exactly like PerfGovernorPolicy::OnFrame takes its
// Settings, so the replay - and a server owner's sv_oobRateLimit* dvars - can drive the same code
// with other numbers.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>

namespace Components
{
  namespace OobLimiterPolicy
  {
    // getStatus and getInfo are one browser ask - a browser sends both and reads the answers
    // together - so they share their buckets and are modelled as ONE rule here; the two handlers
    // pass the same rule on purpose. getPlaylist carries a whole buffer and no honest client asks
    // for it more than once per connection, which is why it sits far below the other two.
    //
    constexpr int STATUS = 0;  // getStatus, and getInfo through the same buckets
    constexpr int PLAYLIST = 1;

    struct Limits
    {
      int SourceBurst[2];        // asks one source may spend at once
      double SourcePerSecond[2]; // ... and its steady refill
      double GlobalPerSecond[2]; // the whole server's refill; 0 = no global budget for that rule
      double GlobalBurstSeconds; // a global bank holds at most this many seconds of its rate: a
                                 // flood's first instant is served at the rate, while a server
                                 // idle overnight cannot bank the night and answer over it
      std::size_t MaxSources;    // sources remembered at once; past this the oldest is evicted
    };

    // The defaults the dvars start at and the checker's model replays. A browser polling one
    // server every 2 s spends 0.5 asks/s against a refill of 2/s, so it never sees a drop -
    // which is gate four of iw4x32/tools/oob_limiter_selftest.cpp, not an assumption.
    //
    inline constexpr Limits Defaults = {
        {10, 2},      // SourceBurst: getStatus+getInfo, getPlaylist
        {2.0, 0.2},   // SourcePerSecond
        {400.0, 0.0}, // GlobalPerSecond: 400/s for getStatus+getInfo together; playlist has none
        1.0,          // GlobalBurstSeconds
        4096          // MaxSources
    };

    // The challenge window the ident rule below uses. getPlaylist does NOT use it (fix/x64-
    // playlist-join, 2026-12-23): a client joining a dedicated server (matchtype 1, party_enable
    // defaults on there) asks for the playlist BEFORE its getchallenge, so a challenge rule
    // refused every join. The playlist answer is bounded by its bucket: 2 at once, then one per
    // 5 s per source - at most that reaches one forged-source victim.
    //
    constexpr long long CHALLENGE_WINDOW_MS = 30000;

    // IW4x-32: the iw4x32Ident ask (server identity) has its own bucket in the same bounded
    // source table: one source may spend four answers at once and refills one per second. An
    // ident answer is the largest unauthenticated reply this server can send - chain plus
    // signature - and an honest browser asks it once per server, so it sits far below status.
    // A reply that goes out with the source address forged answers the victim, not the
    // asker, so the same reflection rule as the open playlist applies to it: an address gets an
    // ident answer only if it completed a getchallenge recently (or set g_password, which is
    // the operator's own gate).
    //
    constexpr int IDENT_BURST = 4;
    constexpr double IDENT_PER_SECOND = 1.0;

    struct State
    {
      struct Source
      {
        double Tokens[2];
        double IdentTokens;  // the ident bucket of the same source (IDENT_BURST/IDENT_PER_SECOND)
        long long IdentLastMs;
        long long LastMs;
        long long ChallengeMs; // the last getchallenge we answered them, 0 = never
        std::list<std::uint32_t>::iterator Entry; // this source's place in Order
      };

      std::unordered_map<std::uint32_t, Source> Sources;
      std::list<std::uint32_t> Order; // front = least recent, back = most recent
      double Global[2];
      long long GlobalLastMs;

      State()
      {
        Sources.clear();
        Order.clear();
        Global[STATUS] = Defaults.GlobalPerSecond[STATUS] * Defaults.GlobalBurstSeconds;
        Global[PLAYLIST] = Defaults.GlobalPerSecond[PLAYLIST] * Defaults.GlobalBurstSeconds;
        GlobalLastMs = 0;
      }

      void Reset()
      {
        *this = State{};
      }
    };

    // This source's bucket, making room for it first if the table is full (evict the oldest) and
    // marking it as the newest one the table knows.
    //
    inline State::Source &SourceFor(State &state, const std::uint32_t ip, const std::size_t maxSources,
                                    const Limits &limits)
    {
      const auto found = state.Sources.find(ip);

      if (found != state.Sources.end())
      {
        state.Order.erase(found->second.Entry);
        state.Order.push_back(ip);
        found->second.Entry = std::prev(state.Order.end());
        return found->second;
      }

      while (state.Sources.size() >= maxSources)
      {
        state.Sources.erase(state.Order.front());
        state.Order.pop_front();
      }

      state.Order.push_back(ip);
      auto &source = state.Sources[ip];
      source.Tokens[STATUS] = static_cast<double>(limits.SourceBurst[STATUS]);
      source.Tokens[PLAYLIST] = static_cast<double>(limits.SourceBurst[PLAYLIST]);
      source.IdentTokens = static_cast<double>(IDENT_BURST);
      source.IdentLastMs = 0;
      source.LastMs = 0;
      source.ChallengeMs = 0;
      source.Entry = std::prev(state.Order.end());
      return source;
    }

    // Ask for a token for this source at this time (msec, Sys_Milliseconds() - it wraps, so
    // nothing here keeps a start time it subtracts from). Answer true only when the source AND
    // the command's global bank both have one; a rule without a global bank only checks the
    // source. The table of sources is only ever grown here, so a caller that answers without
    // asking - the loopback source and the rcon-whitelisted ones - leaves no trace in it.
    //
    inline bool Allow(State &state, const Limits &limits, const int rule, const std::uint32_t ip,
                      const long long nowMs)
    {
      State::Source &source = SourceFor(state, ip, limits.MaxSources, limits);

      if (source.LastMs == 0)
      {
        source.LastMs = nowMs; // a fresh bucket starts full, and its clock starts here
      }
      else if (nowMs > source.LastMs)
      {
        // msec arithmetic wraps every few weeks, so a reading that goes backwards is the clock,
        // not time: that one refill is skipped rather than banking a negative one, and nothing
        // here keeps a start time it subtracts from. A bank with no rate against it is one a
        // flood can save up, so each source's refill is capped at its own burst.
        //
        const auto elapsed = static_cast<double>(nowMs - source.LastMs) / 1000.0;
        source.LastMs = nowMs;
        source.Tokens[STATUS] =
            std::min(elapsed * limits.SourcePerSecond[STATUS] + source.Tokens[STATUS],
                     static_cast<double>(limits.SourceBurst[STATUS]));
        source.Tokens[PLAYLIST] =
            std::min(elapsed * limits.SourcePerSecond[PLAYLIST] + source.Tokens[PLAYLIST],
                     static_cast<double>(limits.SourceBurst[PLAYLIST]));
      }

      if (source.Tokens[rule] < 1.0)
      {
        return false; // this source has spent its bucket
      }

      if (limits.GlobalPerSecond[rule] > 0.0)
      {
        if (state.GlobalLastMs == 0)
        {
          state.GlobalLastMs = nowMs;
        }
        else if (nowMs > state.GlobalLastMs)
        {
          const auto elapsed = static_cast<double>(nowMs - state.GlobalLastMs) / 1000.0;
          state.GlobalLastMs = nowMs;
          for (auto bank = 0; bank < 2; ++bank)
          {
            state.Global[bank] =
                std::min(elapsed * limits.GlobalPerSecond[bank] + state.Global[bank],
                         limits.GlobalPerSecond[bank] * limits.GlobalBurstSeconds);
          }
        }
        if (state.Global[rule] < 1.0)
        {
          return false; // the server as a whole has spent this command's budget
        }
        state.Global[rule] -= 1.0;
      }

      source.Tokens[rule] -= 1.0;
      return true;
    }

    // The ident bucket of this source (see IDENT_BURST): the same bounded table, its own tokens.
    // A source the table evicted starts again with a full bucket, as a fresh source is entitled
    // to; the msec-wrap rule of Allow() applies here too.
    //
    inline bool AllowIdent(State &state, const Limits &limits, const std::uint32_t ip,
                           const long long nowMs)
    {
      State::Source &source = SourceFor(state, ip, limits.MaxSources, limits);

      if (source.IdentLastMs == 0)
      {
        source.IdentLastMs = nowMs; // a fresh bucket starts full, and its clock starts here
      }
      else if (nowMs > source.IdentLastMs)
      {
        const auto elapsed = static_cast<double>(nowMs - source.IdentLastMs) / 1000.0;
        source.IdentLastMs = nowMs;
        source.IdentTokens =
            std::min(elapsed * IDENT_PER_SECOND + source.IdentTokens,
                     static_cast<double>(IDENT_BURST));
      }

      if (source.IdentTokens < 1.0)
      {
        return false;
      }
      source.IdentTokens -= 1.0;
      return true;
    }

    // A getchallenge we answered: remember the address for the playlist rule above, and count the
    // ask against the status budget on the way - a connect handshake is a query like any other
    // and a flood of getchallenge must cost the flood something. It costs one entry of the same
    // bounded table the limiter already keeps.
    //
    inline void NoteChallenge(State &state, const Limits &limits, const std::uint32_t ip,
                              const long long nowMs)
    {
      Allow(state, limits, STATUS, ip, nowMs);
      SourceFor(state, ip, limits.MaxSources, limits).ChallengeMs = nowMs;
    }

    // Did this address complete a getchallenge inside the window? An address the table evicted
    // counts as "no", which is the conservative answer for a reflection path. The window is a
    // parameter so the replay can plant it open.
    //
    inline bool HasRecentChallenge(const State &state, const std::uint32_t ip,
                                   const long long nowMs,
                                   const long long windowMs = CHALLENGE_WINDOW_MS)
    {
      const auto found = state.Sources.find(ip);
      if (found == state.Sources.end() || found->second.ChallengeMs == 0)
      {
        return false;
      }
      return (nowMs - found->second.ChallengeMs) <= windowMs;
    }
  }
}
