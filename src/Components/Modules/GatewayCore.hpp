#pragma once

// IW4x-32: the edge relay's client and server decisions, with nothing of the engine in them.
//
// Seven servers share one public UDP port behind the edge relay (IW4x-32 `deploy/edge-relay/`, whose
// README.md and src/ are the wire contract this header mirrors). The player types a hostname; the name
// travels inside the game's own packets as `iw4x32Route`, the relay points that player's stream at the
// backend the name maps to, and it introduces the player's real ip:port to the backend with an HMAC'd
// `iw4x32Peer`. Everything that decides those steps lives here so it can be replayed anywhere:
//
//   g++ -std=c++20 -O0 -I src/Components/Modules
//       -o gw_selftest iw4x32/tools/gateway_route_selftest.cpp && ./gw_selftest
//
// iw4x32/tools/check_gateway_route.py re-checks the numbers below against its own model and plants
// bad copies of every rule, like check_oob_limits.py does for the limiter.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Components
{
  namespace Gateway
  {
    // The relay answers a route within a few milliseconds across the room; two seconds is a packet
    // lost on the home link, not a slow relay. Three tries ride out the loss; then the player gets a
    // named error, never the default server by surprise (the "do not fall through" rule).
    constexpr int INFO_TIMEOUT_MS = 2000;
    constexpr int ROUTE_TIMEOUT_MS = 2000;
    constexpr int ROUTE_TRIES = 3;

    // A peer introduction is valid for thirty seconds (README: "30 s validity window"). The compare
    // allows either clock to run ahead a little; sixty-second-old introductions are replay attempts.
    // IW4x-32: plain int on purpose - the check tool reads this line, and seconds fit here.
    constexpr int PEER_WINDOW_S = 30;

    // How many relay-side endpoints remember a real player address, and how long without a fresh
    // introduction one lives: relay sessions idle out at 120 s, so an older mapping could name a
    // player who is gone. The table is fixed-size on purpose - a flood of peer messages must not
    // grow it.
    constexpr int PEER_MAX = 512;
    constexpr std::int64_t PEER_TTL_S = 120;

    // The route message's fixed words (the relay's verbs, character for character).
    constexpr const char* ROUTE_VERB = "iw4x32Route";
    constexpr const char* ROUTE_OK = "iw4x32RouteOk";
    constexpr const char* ROUTE_ERR = "iw4x32RouteErr";
    constexpr const char* PEER_VERB = "iw4x32Peer";
    constexpr const char* GW_KEY = "iw4x32gw";

    // IW4x-32: the one stock ask this feature sends (before and after the route) - spelled once
    // here so the wiring in GatewayRoute.cpp carries exactly one copy of it.
    constexpr const char* GETINFO_VERB = "getinfo";

    // ---------------------------------------------------------- words and names

    // The relay splits every packet on whitespace and NULs ("both `iw4x32Route h n` and the game's
    // NUL-terminated verbs read the same way"); do the same so one parser serves both forms.
    inline std::vector<std::string> Words(const char* data, std::size_t len)
    {
      std::vector<std::string> out;
      std::size_t i = 0;
      while (i < len)
      {
        const char c = data[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\0' || static_cast<unsigned char>(c) == 0xFF)
        {
          ++i;
          continue;
        }
        const std::size_t start = i;
        while (i < len)
        {
          const char d = data[i];
          if (d == ' ' || d == '\t' || d == '\n' || d == '\r' || d == '\0' || static_cast<unsigned char>(d) == 0xFF)
            break;
          ++i;
        }
        out.emplace_back(data + start, i - start);
      }
      return out;
    }

    inline std::vector<std::string> Words(const std::string& text)
    {
      return Words(text.data(), text.size());
    }

    // The name as the player typed it, normalised the way the relay normalises it: lower case, no
    // trailing dot, no `:port` (the port everyone lands on is the relay's, never part of the name).
    inline std::string NormalizeHost(const std::string& raw)
    {
      std::string s;
      for (const char c : raw)
        s.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
      while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.erase(s.begin());
      while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
      if (!s.empty() && s.back() == '.')
        s.pop_back();
      const auto at = s.rfind(':');
      if (at != std::string::npos && at != 0 && at + 1 < s.size())
      {
        bool digits = true;
        for (std::size_t i = at + 1; i < s.size(); ++i)
          if (s[i] < '0' || s[i] > '9')
            digits = false;
        if (digits)
          s.erase(at);
      }
      return s;
    }

    // True when a player typed a name at all: "1.2.3.4" and "1.2.3.4:28960" need no route, a name
    // does. A host with any letter or an underscore is a name; a bare dotted quad is not.
    inline bool IsNamedTarget(const std::string& raw)
    {
      const auto host = NormalizeHost(raw);
      if (host.empty())
        return false;
      bool dottedQuad = !host.empty();
      for (const char c : host)
      {
        if ((c >= '0' && c <= '9') || c == '.')
          continue;
        dottedQuad = false;
        break;
      }
      return !dottedQuad;
    }

    // The relay appends `\iw4x32gw\1` to a getinfo reply from the default backend. Walk the
    // backslash-separated infostring the way the relay's own checker does (key then value). The
    // value must read exactly "1": iw4x32gw\0 or iw4x32gw\2 advertise nothing.
    inline bool HasGatewayKey(const std::string& infoString)
    {
      std::vector<std::string> toks{std::string()};
      for (const char c : infoString)
      {
        if (c == '\\')
        {
          toks.emplace_back();
          continue;
        }
        if (c != '\n' && c != '\r')
          toks.back().push_back(c);
      }
      for (std::size_t i = 0; i + 1 < toks.size(); ++i)
        if (toks[i] == GW_KEY && toks[i + 1] == "1")
          return true;
      return false;
    }

    // A server the operator declared to sit behind the relay (sv_gatewayAdvertise) stamps its own
    // getinfo answer, because the relay's matcher (README: "`\xff\xff\xff\xff\0response...") is a
    // byte shape no IW4x server has ever sent - ours answer `infoResponse\n`. The key's spelling is
    // the relay's: one more key/value pair at the end. Off means no byte of this ever appears.
    inline std::string GatewayInfo(const std::string& infoString)
    {
      if (HasGatewayKey(infoString))
        return infoString; // already advertised - never stamp it twice
      std::string out = infoString;
      if (!out.empty() && out.back() != '\\')
        out += '\\';
      out += GW_KEY;
      out += "\\1";
      return out;
    }

    // ---------------------------------------------------------- route packets

    // `iw4x32Route <hostname> <nonce>` - header included; the client sends it through the game's
    // own client socket so the relay binds exactly the stream the connect will use. The relay's
    // own packets (README) and the game's NET_OutOfBandPrint both spell the header with a space,
    // and its word-splitter reads that space; a NUL or no separator would stick the header onto
    // the verb.
    inline std::string BuildRoutePacket(const std::string& host, const std::string& nonce)
    {
      std::string out("\xFF\xFF\xFF\xFF ", 5);
      out += ROUTE_VERB;
      out += ' ';
      out += NormalizeHost(host);
      out += ' ';
      out += nonce;
      return out;
    }

    enum class RouteReply
    {
      None, // not one of the relay's route answers (or not for our nonce)
      Ok, // `iw4x32RouteOk <nonce> <backend>`
      ErrUnknown, // the relay knows no such name
      ErrLimit, // `session-limit` or `rate-limited`
      ErrOther,
    };

    inline RouteReply ClassifyRouteReply(const std::vector<std::string>& words, const std::string& nonce)
    {
      if (words.size() >= 3 && words[0] == ROUTE_OK && words[1] == nonce)
        return RouteReply::Ok;
      if (words.size() >= 2 && words[0] == ROUTE_ERR && words[1] == nonce)
      {
        const std::string reason = words.size() >= 3 ? words[2] : "";
        if (reason == "unknown-host")
          return RouteReply::ErrUnknown;
        if (reason == "session-limit" || reason == "rate-limited")
          return RouteReply::ErrLimit;
        return RouteReply::ErrOther;
      }
      return RouteReply::None;
    }

    // ---------------------------------------------------------- the client probe

    // One connect's route decision, driven only by (event, nowMs). The component feeds it the
    // getinfo replies and route answers of the player's connect and performs the Action it returns.
    class Probe
    {
    public:
      enum class Phase
      {
        Idle, // nothing running
        Info, // waiting for the getinfo reply that shows (or hides) the gateway key
        Route, // iw4x32gw seen: waiting for RouteOk
        Go, // continue the connect (routed when Routed())
        Fail, // no route - the connect must not happen
      };

      enum class Action
      {
        None,
        SendGetinfo,
        SendRoute,
      };

      // Start a probe for `host` with `nonce`; the caller then performs the Action for phase Info.
      Action Begin(const std::string& host, const std::string& nonce, long long nowMs)
      {
        m_host = NormalizeHost(host);
        m_nonce = nonce;
        m_phase = Phase::Info;
        m_routed = false;
        m_tries = 0;
        m_deadline = nowMs + INFO_TIMEOUT_MS;
        m_final.clear();
        m_reason.clear();
        return Action::SendGetinfo;
      }

      // A getinfo answer came (its raw data, keys, values and separators as they arrived). No
      // gateway key means an ordinary server: continue without having sent anything new beyond
      // that getinfo, and hand the answer back for the connect - it IS the server's answer.
      // With the key the answer is the default backend's, not the named one's: route, and ask
      // again after the relay binds us.
      Action OnInfoReply(const std::string& data, long long nowMs)
      {
        if (m_phase != Phase::Info)
          return Action::None;
        if (!HasGatewayKey(data))
        {
          m_phase = Phase::Go;
          m_routed = false;
          m_final = data;
          return Action::None;
        }
        m_phase = Phase::Route;
        ++m_tries;
        m_deadline = nowMs + ROUTE_TIMEOUT_MS;
        return Action::SendRoute;
      }

      // A packet from the target came; words are Gateway::Words of it with the verb first. Only
      // route answers are ours; a RouteOk for another nonce is not even that.
      Action OnPacket(const std::vector<std::string>& words, long long nowMs)
      {
        (void)nowMs;
        if (m_phase != Phase::Route)
          return Action::None;
        switch (ClassifyRouteReply(words, m_nonce))
        {
        case RouteReply::Ok:
          m_phase = Phase::Go;
          m_routed = true;
          return Action::None;
        case RouteReply::ErrUnknown:
          Fail("unknown-host");
          return Action::None;
        case RouteReply::ErrLimit:
          Fail(words.size() >= 3 ? words[2] : "rate-limited");
          return Action::None;
        case RouteReply::ErrOther:
          Fail("route-refused");
          return Action::None;
        default:
          return Action::None;
        }
      }

      // The clock moved: the info window closed (no key seen -> plain connect, a stock path the
      // engine would have attempted too) or a route try died (never silently the default server).
      Action Tick(long long nowMs)
      {
        if (nowMs < m_deadline)
          return Action::None;
        if (m_phase == Phase::Info)
        {
          m_phase = Phase::Go;
          m_routed = false;
          return Action::None;
        }
        if (m_phase == Phase::Route)
        {
          if (m_tries < ROUTE_TRIES)
          {
            ++m_tries;
            m_deadline = nowMs + ROUTE_TIMEOUT_MS;
            return Action::SendRoute;
          }
          Fail("timeout");
        }
        return Action::None;
      }

      // Stop whatever probe is running (a bare-address or switched-off connect replaces it): the
      // next Begin starts clean and nothing of the old name lingers.
      void Abort()
      {
        m_phase = Phase::Idle;
        m_routed = false;
        m_tries = 0;
        m_deadline = 0;
        m_final.clear();
        m_reason.clear();
      }

      // Test plants only: the NONCE bad copy completes the route on any RouteOk, and the ROUTEOK
      // bad copy treats a RouteOk it never processed as if it had. Production code reaches Go
      // only through OnPacket with a RouteReply::Ok for this probe's own nonce.
      void AcceptRouteNow()
      {
        if (m_phase == Phase::Route)
        {
          m_phase = Phase::Go;
          m_routed = true;
        }
      }

      // Test plants only: the SILENT bad copy continues a failed route anyway. Production code
      // never calls this - Phase::Fail is where the component shows the error and stops.
      void ContinueAnyway()
      {
        if (m_phase == Phase::Fail)
        {
          m_phase = Phase::Go;
          m_routed = false;
        }
      }

      Phase GetPhase() const { return m_phase; }
      bool Routed() const { return m_routed; }
      // The getinfo answer that let the connect through un-routed (empty when it came routed or
      // after a timeout - the component only redelivers a non-empty one).
      const std::string& Final() const { return m_final; }
      const std::string& Host() const { return m_host; }
      const std::string& Nonce() const { return m_nonce; }
      const std::string& Reason() const { return m_reason; }
      int Tries() const { return m_tries; }

    private:
      void Fail(const std::string& reason)
      {
        m_phase = Phase::Fail;
        m_reason = reason;
      }

      std::string m_host;
      std::string m_nonce;
      std::string m_reason;
      std::string m_final;
      Phase m_phase = Phase::Idle;
      bool m_routed = false;
      int m_tries = 0;
      long long m_deadline = 0;
    };

    // ---------------------------------------------------------- sha256 / hmac

    namespace detail
    {
      inline uint32_t Rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

      inline void Sha256Block(uint32_t h[8], const uint8_t block[64])
      {
        static const uint32_t K[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
          w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) | (uint32_t(block[i * 4 + 2]) << 8) |
                 uint32_t(block[i * 4 + 3]);
        for (int i = 16; i < 64; ++i)
        {
          const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
          const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
          w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i)
        {
          const uint32_t S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
          const uint32_t ch = (e & f) ^ (~e & g);
          const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
          const uint32_t S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
          const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
          const uint32_t t2 = S0 + maj;
          hh = g;
          g = f;
          f = e;
          e = d + t1;
          d = c;
          c = b;
          b = a;
          a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
      }
    }

    inline void Sha256(const uint8_t* data, std::size_t len, uint8_t out[32])
    {
      uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu,
                       0x5be0cd19u};
      std::size_t i = 0;
      for (; i + 64 <= len; i += 64)
        detail::Sha256Block(h, data + i);
      uint8_t tail[128]{};
      const std::size_t rem = len - i;
      std::memcpy(tail, data + i, rem);
      tail[rem] = 0x80;
      const std::size_t total = rem < 56 ? 64 : 128;
      const uint64_t bits = uint64_t(len) * 8u;
      for (int j = 0; j < 8; ++j)
        tail[total - 1 - j] = uint8_t((bits >> (8 * j)) & 0xFFu);
      for (std::size_t off = 0; off < total; off += 64)
        detail::Sha256Block(h, tail + off);
      for (int j = 0; j < 8; ++j)
      {
        out[j * 4] = uint8_t(h[j] >> 24);
        out[j * 4 + 1] = uint8_t(h[j] >> 16);
        out[j * 4 + 2] = uint8_t(h[j] >> 8);
        out[j * 4 + 3] = uint8_t(h[j]);
      }
    }

    // The relay's secret_key(): 64 hex characters decode to 32 bytes, anything else is used as its
    // own bytes. A server and the relay must derive the same key from the same config text.
    inline std::vector<uint8_t> ParseSecret(const std::string& text)
    {
      const auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9')
          return c - '0';
        if (c >= 'a' && c <= 'f')
          return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
          return c - 'A' + 10;
        return -1;
      };
      if (text.size() == 64)
      {
        std::vector<uint8_t> key;
        key.reserve(32);
        for (std::size_t i = 0; i < 64; i += 2)
        {
          const int hi = hexVal(text[i]), lo = hexVal(text[i + 1]);
          if (hi < 0 || lo < 0)
          {
            key.clear();
            break;
          }
          key.push_back(uint8_t((hi << 4) | lo));
        }
        if (key.size() == 32)
          return key;
      }
      return std::vector<uint8_t>(text.begin(), text.end());
    }

    inline std::string HmacSha256Hex(const std::vector<uint8_t>& key, const std::string& msg)
    {
      std::vector<uint8_t> k = key;
      if (k.size() > 64)
      {
        std::vector<uint8_t> dig(32);
        Sha256(k.data(), k.size(), dig.data());
        k = dig;
      }
      k.resize(64);
      std::vector<uint8_t> ipad(64), opad(64);
      for (std::size_t i = 0; i < 64; ++i)
      {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
      }
      std::vector<uint8_t> inner;
      inner.reserve(64 + msg.size());
      inner.insert(inner.end(), ipad.begin(), ipad.end());
      inner.insert(inner.end(), msg.begin(), msg.end());
      uint8_t innerDigest[32];
      Sha256(inner.data(), inner.size(), innerDigest);
      std::vector<uint8_t> outer;
      outer.reserve(64 + 32);
      outer.insert(outer.end(), opad.begin(), opad.end());
      outer.insert(outer.end(), innerDigest, innerDigest + 32);
      uint8_t digest[32];
      Sha256(outer.data(), outer.size(), digest);
      static const char* hexd = "0123456789abcdef";
      std::string out;
      out.reserve(64);
      for (const uint8_t b : digest)
      {
        out.push_back(hexd[b >> 4]);
        out.push_back(hexd[b & 0x0F]);
      }
      return out;
    }

    // Compare without timing away the prefix that matched (the answer is a whole-datagram decision,
    // but a hex compare that stops at byte one invites the probe-one-byte-per-request game).
    inline bool ConstantTimeEquals(const std::string& a, const std::string& b)
    {
      if (a.size() != b.size())
        return false;
      unsigned diff = 0;
      for (std::size_t i = 0; i < a.size(); ++i)
        diff |= unsigned(uint8_t(a[i]) ^ uint8_t(b[i]));
      return diff == 0;
    }

    // ---------------------------------------------------------- addresses

    // "192.0.2.7:28960" - the relay's SocketAddr spelling. Only IPv4 parses: the game's netadr_t has
    // no home for an IPv6 player and an address it cannot name is not a player identity.
    inline bool ParseIp4Port(const std::string& text, uint32_t& ipHostOrder, uint16_t& port)
    {
      const auto at = text.rfind(':');
      if (at == std::string::npos || at == 0 || at + 1 >= text.size() || text.find('[') != std::string::npos)
        return false;
      unsigned a, b, c, d, p;
      if (std::sscanf(text.c_str(), "%3u.%3u.%3u.%3u:%5u", &a, &b, &c, &d, &p) != 5)
        return false;
      if (a > 255 || b > 255 || c > 255 || d > 255 || p > 65535)
        return false;
      // exact spellings only: "1.2.3.04" or "1.2.3.4:01234" are someone testing the parser
      char probe[32];
      if (std::snprintf(probe, sizeof(probe), "%u.%u.%u.%u:%u", a, b, c, d, p) != int(text.size()) ||
          std::strcmp(probe, text.c_str()) != 0)
        return false;
      ipHostOrder = (a << 24) | (b << 16) | (c << 8) | d;
      port = uint16_t(p);
      return true;
    }

    // sv_gatewayAddrs: allowed relay endpoints - `ip`, `ip:port` or `ip port` entries separated by
    // spaces, commas or semicolons; a bare ip allows every port of it.
    inline bool AddrAllowed(uint32_t ipHostOrder, uint16_t port, const std::string& list)
    {
      std::string s;
      for (const char c : list)
        s.push_back(c == ',' || c == ';' ? ' ' : c);
      std::size_t i = 0;
      while (i < s.size())
      {
        while (i < s.size() && s[i] == ' ')
          ++i;
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ')
          ++j;
        if (j > i)
        {
          const std::string entry = s.substr(i, j - i);
          uint32_t wantIp;
          uint16_t wantPort;
          if (ParseIp4Port(entry, wantIp, wantPort))
          {
            if (wantIp == ipHostOrder && wantPort == port)
              return true;
          }
          else
          {
            unsigned a, b, c, d;
            if (std::sscanf(entry.c_str(), "%3u.%3u.%3u.%3u", &a, &b, &c, &d) == 4 && a <= 255 && b <= 255 &&
                c <= 255 && d <= 255)
            {
              char probe[24];
              if (std::snprintf(probe, sizeof(probe), "%u.%u.%u.%u", a, b, c, d) == int(entry.size()) &&
                  std::strcmp(probe, entry.c_str()) == 0 && (a << 24 | b << 16 | c << 8 | d) == ipHostOrder)
                return true;
            }
          }
        }
        i = j;
      }
      return false;
    }

    // ---------------------------------------------------------- peer introductions

    // The text the relay signs - README, exactly:
    //   "iw4x32Peer <relay port> <real ip:port> <unix time> <backend ip:port>"
    // with the receiving backend's own address signed but never sent, so one backend cannot replay
    // an introduction to another.
    inline std::string PeerMessage(unsigned relayPort, const std::string& real, long long unixTime,
                                   const std::string& backendAddr)
    {
      std::string msg(PEER_VERB);
      msg += ' ';
      msg += std::to_string(relayPort);
      msg += ' ';
      msg += real;
      msg += ' ';
      msg += std::to_string(unixTime);
      msg += ' ';
      msg += backendAddr;
      return msg;
    }

    // The full datagram (test fixture and cross-check against the relay's own packets). The
    // backend address is signed but never sent - README: "it is signed but not sent, so one
    // backend cannot replay an introduction to another".
    inline std::string BuildPeerPacket(const std::vector<uint8_t>& secret, unsigned relayPort,
                                       const std::string& real, long long unixTime, const std::string& backendAddr)
    {
      const std::string msg = PeerMessage(relayPort, real, unixTime, backendAddr);
      std::string out("\xFF\xFF\xFF\xFF ", 5);
      out += PEER_VERB;
      out += ' ';
      out += std::to_string(relayPort);
      out += ' ';
      out += real;
      out += ' ';
      out += std::to_string(unixTime);
      out += ' ';
      out += HmacSha256Hex(secret, msg);
      return out;
    }

    // Test plants only: a receiver that forgot to fold the receiving backend's own address into
    // the HMAC. Its mac is valid for "no backend" and would let one backend replay another's
    // introduction. Production code always passes backendAddr through VerifyPeer.
    inline std::string PeerMacWithoutBackend(const std::vector<uint8_t>& secret, unsigned relayPort,
                                             const std::string& real, long long unixTime)
    {
      return HmacSha256Hex(secret, std::string(PEER_VERB) + ' ' + std::to_string(relayPort) + ' ' + real + ' ' +
                                      std::to_string(unixTime));
    }

    struct PeerVerdict
    {
      bool ok = false;
      uint32_t ip = 0; // host byte order
      uint16_t port = 0;
      const char* reason = ""; // "" when ok; else why it was dropped (for the counter)
    };

    // Decide one `iw4x32Peer <relay port> <real ip:port> <unix time> <hmac hex>` from an address the
    // caller already checked against sv_gatewayAddrs. The secret must be non-empty (extras off means
    // no trust); the time must be inside the window; the HMAC must be exactly right for THIS
    // backend's address. A bad one is dropped and counted, never trusted.
    inline PeerVerdict VerifyPeer(const std::vector<std::string>& words, const std::vector<uint8_t>& secret,
                                  const std::string& backendAddr, long long nowUnix)
    {
      PeerVerdict v;
      if (secret.empty())
      {
        v.reason = "no-secret";
        return v;
      }
      if (words.size() != 5)
      {
        v.reason = "fields";
        return v;
      }
      long long ts = -1;
      {
        char* end = nullptr;
        ts = std::strtoll(words[3].c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || words[3].empty())
        {
          v.reason = "time-format";
          return v;
        }
      }
      if (nowUnix - ts > PEER_WINDOW_S || ts - nowUnix > PEER_WINDOW_S)
      {
        v.reason = "stale";
        return v;
      }
      if (!ParseIp4Port(words[2], v.ip, v.port))
      {
        v.reason = "real-format";
        return v;
      }
      unsigned relayPort = 0;
      {
        char* end = nullptr;
        relayPort = uint32_t(std::strtoul(words[1].c_str(), &end, 10));
        if (end == nullptr || *end != '\0' || words[1].empty() || relayPort == 0 || relayPort > 65535)
        {
          v.reason = "port-format";
          return v;
        }
      }
      const std::string want = HmacSha256Hex(secret, PeerMessage(relayPort, words[2], ts, backendAddr));
      if (!ConstantTimeEquals(want, words[4]))
      {
        v.reason = "bad-mac";
        v.ip = 0;
        v.port = 0;
        return v;
      }
      v.ok = true;
      return v;
    }

    // relay ip:port -> real player ip:port, fixed size, aged out after PEER_TTL_S. The relay re-
    // introduces on every bind (and re-binds on every map vote / hop), so a live player's entry
    // stays fresh without any other traffic touching it.
    class PeerMap
    {
    public:
      struct Entry
      {
        bool used = false;
        uint32_t relayIp = 0; // host byte order
        uint16_t relayPort = 0;
        uint32_t realIp = 0;
        uint16_t realPort = 0;
        long long seen = 0;
      };

      void Put(uint32_t relayIp, uint16_t relayPort, uint32_t realIp, uint16_t realPort, long long nowUnix)
      {
        for (auto& e : m_entries)
          if (e.used && e.relayIp == relayIp && e.relayPort == relayPort)
          {
            e.realIp = realIp;
            e.realPort = realPort;
            e.seen = nowUnix;
            return;
          }
        int slot = -1; // first free one
        int expired = -1; // oldest expired one
        int oldestSlot = 0; // oldest entry, when none expired
        for (int i = 0; i < PEER_MAX; ++i)
        {
          const auto& e = m_entries[i];
          if (!e.used)
          {
            slot = i;
            break;
          }
          if (nowUnix - e.seen > PEER_TTL_S && (expired < 0 || e.seen < m_entries[expired].seen))
            expired = i;
          if (i == 0 || e.seen < m_entries[oldestSlot].seen)
            oldestSlot = i;
        }
        if (slot < 0)
          slot = expired >= 0 ? expired : oldestSlot; // full: an expired slot first, else the oldest
        auto& e = m_entries[slot];
        e.used = true;
        e.relayIp = relayIp;
        e.relayPort = relayPort;
        e.realIp = realIp;
        e.realPort = realPort;
        e.seen = nowUnix;
      }

      bool Get(uint32_t relayIp, uint16_t relayPort, long long nowUnix, uint32_t& realIp, uint16_t& realPort) const
      {
        for (const auto& e : m_entries)
          if (e.used && e.relayIp == relayIp && e.relayPort == relayPort && nowUnix - e.seen <= PEER_TTL_S)
          {
            realIp = e.realIp;
            realPort = e.realPort;
            return true;
          }
        return false;
      }

      int Count() const
      {
        int n = 0;
        for (const auto& e : m_entries)
          if (e.used)
            ++n;
        return n;
      }

      const Entry& At(int i) const { return m_entries[i]; }

    private:
      Entry m_entries[PEER_MAX]{};
    };

    // The server's one relay -> real-address table (GatewayRoute.cpp): introductions land here and
    // RealAddress reads it back. Self-contained, like the limiter's single state object.
    inline PeerMap& PeerStore()
    {
      static PeerMap store;
      return store;
    }

    // ---------------------------------------------------------- connect rewrite

    // `connect\n<challenge>\n<guid...>`: append one more line with the player's real address so the
    // server's status lines, bans and logs name the player instead of the relay. Only ever applied
    // to a connect that came from a configured relay address with a fresh, verified introduction -
    // a stock conversation is byte-identical.
    inline bool BuildRewrittenConnect(const std::string& connectData, uint32_t realIp, uint16_t realPort,
                                      std::string& out)
    {
      if (connectData.empty() || connectData.size() > 1024)
        return false;
      // the engine's own connect line must not be doubled or truncated
      if (connectData.back() == '\n')
        return false;
      char addr[24];
      const int n = std::snprintf(addr, sizeof(addr), "\n%u.%u.%u.%u:%u", (realIp >> 24) & 0xFFu,
                                  (realIp >> 16) & 0xFFu, (realIp >> 8) & 0xFFu, realIp & 0xFFu, unsigned(realPort));
      if (n <= 0 || n >= int(sizeof(addr)))
        return false;
      out = connectData + addr;
      return true;
    }
  }
}
