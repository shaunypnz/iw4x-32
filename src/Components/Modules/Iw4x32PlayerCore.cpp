#include "Iw4x32PlayerCore.hpp"

// IW4x-32: the player-role and reserved-slot core. Pure: strings and plain numbers in, an answer
// out - no engine symbol, no time() call, no file. check_server_ident.py --player builds
// iw4x32/tools/player_join_selftest.cpp against this file and replays
// iw4x32/tools/fixtures/player_join_vectors.json on the host, so every rule below is proven
// before a server ever runs it. The engine side (the sv_iw4x32ReservedSlots dvar and the free-slot
// count) is the small glue in Auth.cpp; it calls nothing but RoleFromConnectInfo and MayOccupy.

#include <cctype>

namespace Components
{
  namespace Iw4x32Player
  {
    const char* RoleName(const Role role)
    {
      switch (role)
      {
      case Role::Trusted:
        return "trusted";
      case Role::Admin:
        return "admin";
      default:
        return "public";
      }
    }

    namespace
    {
      // case-insensitive compare of one info token against the key, as Info_ValueForKey does
      bool KeyMatches(const std::string_view token, const std::string_view key)
      {
        if (token.size() != key.size())
        {
          return false;
        }
        for (std::size_t i = 0; i < token.size(); ++i)
        {
          if (std::tolower(static_cast<unsigned char>(token[i])) != std::tolower(static_cast<unsigned char>(key[i])))
          {
            return false;
          }
        }
        return true;
      }

      bool IsHexChar(const char c)
      {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      }

      std::string ToLowerHex(const std::string_view text)
      {
        std::string out(text);
        for (char& c : out)
        {
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
      }
    }

    bool InfoValue(const std::string_view info, const std::string_view key, std::string& out)
    {
      // The engine's reader over "\key\value\key\value": the key runs to the next backslash or
      // an '=' (either delimiter is accepted), the value runs to the next backslash. The FIRST
      // case-insensitive key match wins - Auth.cpp rejects userinfo with duplicate keys before
      // this runs, so first-match and only-match agree on a well-formed string. A key with no
      // value after it never matches (the engine stops the same way).
      std::size_t pos = (!info.empty() && info[0] == '\\') ? 1 : 0;
      while (pos < info.size())
      {
        std::size_t keyEnd = info.find('\\', pos);
        if (keyEnd == std::string_view::npos)
        {
          break; // a dangling key: the engine never matches it
        }

        const std::size_t eq = info.find('=', pos);
        char delim = '\\';
        if (eq != std::string_view::npos && eq < keyEnd)
        {
          keyEnd = eq; // "key=value": the key ends at the '=', not at a backslash
          delim = '=';
        }

        const std::size_t valueStart = keyEnd + 1; // past the delimiter
        std::size_t valueEnd = info.find('\\', valueStart);
        if (valueEnd == std::string_view::npos)
        {
          // "...\key\value" at the very end: the value runs to the end of the string, but the
          // engine only pairs a key with a value when a closing backslash or the end follows -
          // accept the tail and stop the scan either way.
          valueEnd = info.size();
          const bool tail = keyEnd + 1 < delim + info.size() || true;
          (void)tail;
          if (KeyMatches(info.substr(pos, keyEnd - pos), key))
          {
            out.assign(info.substr(valueStart, valueEnd - valueStart));
            return true;
          }
          break;
        }

        if (KeyMatches(info.substr(pos, keyEnd - pos), key))
        {
          out.assign(info.substr(valueStart, valueEnd - valueStart));
          return true;
        }

        // step over the value to the next key
        pos = valueEnd + 1;
      }
      return false;
    }

    Join RoleFromConnectInfo(const std::string_view connectInfo, const std::string_view now,
                             const std::vector<Iw4x32Pki::PublicKey>& roots,
                             const std::set<std::string>& revoked)
    {
      Join join; // {Public, "missing"}: an ordinary join until a certificate says otherwise

      std::string token;
      if (!InfoValue(connectInfo, CERT_INFO_KEY, token) || token.empty())
      {
        return join; // no certificate presented - not an error, just public
      }

      std::string intermediateWire, leafWire;
      if (!Iw4x32Pki::SplitChainToken(token, intermediateWire, leafWire))
      {
        join.Why = "format"; // not "intermediate,leaf"
        return join;
      }

      Iw4x32Pki::Cert leaf{};
      const auto err = Iw4x32Pki::VerifyChain(roots, intermediateWire, leafWire, "player", now, revoked, &leaf);
      if (err != Iw4x32Pki::Error::Ok)
      {
        join.Why = Iw4x32Pki::ErrorName(err); // expired / revoked / signature / root / kind / ...
        return join;
      }

      // The certificate must bind the very xuid the client claims. The client writes its SteamID
      // with %llX (upper case) and the certificate stores 16 lower-case hex (pki.md), so the
      // compare is case aside - but nothing else: a certificate for another player, or a claim
      // that is not an id at all, joins public, never as a stranger's identity.
      std::string claimed;
      if (!InfoValue(connectInfo, "xuid", claimed) || claimed.size() != 16)
      {
        join.Why = "xuid";
        return join;
      }
      for (const char c : claimed)
      {
        if (!IsHexChar(c))
        {
          join.Why = "xuid";
          return join;
        }
      }

      if (ToLowerHex(claimed) != leaf.Xuid)
      {
        join.Why = "xuid";
        return join;
      }

      if (leaf.Role == "admin")
      {
        join.Value = Role::Admin;
      }
      else if (leaf.Role == "trusted")
      {
        join.Value = Role::Trusted;
      }
      else
      {
        // VerifyChain only accepts issued certificates, whose role is admin or trusted
        // (Iw4x32PkiCore). Reaching this line means a certificate the issuing tool never writes;
        // treat it as no role at all rather than trusting an unknown word.
        join.Why = "role";
        return join;
      }

      join.Why = "ok";
      return join;
    }

    bool MayOccupy(const int reservedSlots, const int freeSlots, const Role role)
    {
      // sv_iw4x32ReservedSlots semantics: with N reserved and MORE than N slots free, this join
      // cannot be touching the reserved band, so it may occupy. At N or fewer free the last N
      // slots are certificate holders only. N == 0 (the default) takes the first branch always:
      // nothing changes about any join. freeSlots <= 0 is the engine's own "server is full"
      // answer, not this decision - Allow there just says the role is not what would stop it.
      if (reservedSlots <= 0 || freeSlots > reservedSlots)
      {
        return true;
      }
      return role != Role::Public;
    }
  }
}
