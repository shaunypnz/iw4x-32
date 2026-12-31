#pragma once

// IW4x-32: the player-role and reserved-slot core, with nothing of the engine in it.
//
// A player certificate (iw4x32/reference/pki.md, kind "player") binds an xuid to a role:
// "trusted" or "admin". The connecting client presents its chain in the connect info string
// under the key below; this file turns that string into a role, and the role plus the slot
// counts into "may this join take this slot". The chain rules themselves are Iw4x32PkiCore's -
// this adds the join-side reading, the xuid match, and sv_iw4x32ReservedSlots.
//
// Like Iw4x32PkiCore and OobLimiterCore it takes strings and plain numbers, so the whole thing
// replays on a host: iw4x32/tools/check_server_ident.py --player builds
// iw4x32/tools/player_join_selftest.cpp against this file and replays
// iw4x32/tools/fixtures/player_join_vectors.json (recorded connect info strings;
// iw4x32_pki.py --gen-player-vectors writes them).

#include "Iw4x32PkiCore.hpp"

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Components
{
  namespace Iw4x32Player
  {
    // The connect info key that carries the player's chain: "\iw4x32pc\" + the chain token
    // (intermediate "," leaf, Iw4x32Pki::JoinChainToken). Neither part holds a backslash, so
    // the info string's own delimiter never cuts a certificate. One key per connect; the engine
    // copies the userinfo to its 1024-byte buffer and truncates, so a chain longer than that
    // simply is not there for the engine - and for us it is a chain that does not verify.
    constexpr std::string_view CERT_INFO_KEY = "iw4x32pc";

    // What a join is worth. Public is the default: no certificate, or one that does not verify,
    // or a certificate for another xuid - all of them join as an ordinary player, never as a
    // stranger's identity. "trusted" and "admin" are the two roles pki.md issues, and for the
    // reserved-slot rule they are one class: a certificate holder.
    enum class Role
    {
      Public = 0,
      Trusted,
      Admin,
    };

    // A join as the core saw it. Why is the one-word reason: ErrorName of the refusal
    // ("expired", "revoked", "xuid", ...), "ok" when a chain verified, and "missing" when no
    // certificate was presented at all. Only "ok" earns a role; every other word leaves the
    // join public.
    struct Join
    {
      Role Value = Role::Public;
      const char* Why = "missing";
    };

    const char* RoleName(Role role);

    // Info_ValueForKey as the engine reads it: case-insensitive keys, the FIRST match wins, a
    // key ends at a backslash or an equals sign and a value at a backslash. Same contract, no
    // engine call - the host replay must see exactly what the server sees.
    bool InfoValue(std::string_view info, std::string_view key, std::string& out);

    // The role a connect info string proves. Reads the chain from CERT_INFO_KEY and the claimed
    // xuid from the "xuid" key, verifies root -> intermediate -> player against the pinned roots
    // at "now" with the revoked serials, and requires the certificate's xuid to BE the claimed
    // one (hex, case aside - the client writes its SteamID with %llX and the cert stores 16
    // lower-case hex). Every refusal says so in Join.Error and leaves the role public:
    //   missing   no "iw4x32pc" key - an ordinary join, not an error
    //   xuid      no claimed xuid to match, a malformed one, or the cert binds another
    //   format    the token is not two wire certificates
    //   signature / no-root / expired / revoked / ... what VerifyChain answered
    // roots empty (no root pinned in this build): no certificate is valid, everyone public.
    Join RoleFromConnectInfo(std::string_view connectInfo, std::string_view now,
                             const std::vector<Iw4x32Pki::PublicKey>& roots,
                             const std::set<std::string>& revoked);

    // sv_iw4x32ReservedSlots: with N reserved and freeSlots free (this join not counted yet),
    // the last N slots belong to certificate holders - N == 0 changes nothing; more free
    // slots than N means the join never touches the reserved band; inside it only a role
    // other than Public may occupy. freeSlots <= 0 is the engine's own "server is full" and is
    // not this decision (it denies by itself); Allow there only means "the role is not what
    // would stop it".
    bool MayOccupy(int reservedSlots, int freeSlots, Role role);
  }
}
