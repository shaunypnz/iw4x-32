#pragma once

// IW4x-32: the client side of server identity - the verify path of an "iw4x32IdentResponse",
// with nothing of the engine in it (the OobLimiterCore.hpp pattern: decisions here, sockets
// outside). The server answers "iw4x32Ident <nonce>" (Iw4x32Ident.cpp) with
//
//   iw4x32IdentResponse <chain> <sig>
//
// where <chain> is the wire chain token (intermediate "," leaf, Iw4x32Pki::JoinChainToken) and
// <sig> is base64url over ("iw4x32-ident-v1\n" + nonce + "\n" + <chain>) - only the holder of the
// leaf's private key can produce that for a nonce asked NOW, so an old (or trimmed) answer cannot
// be replayed. The format is iw4x32/reference/pki.md.
//
// Everything the answer must satisfy is an argument here - the pinned roots, the "now", the
// revocation list, the IPs the certificate's host name resolved to - so the whole path replays
// on a host without the game: iw4x32/tools/ident_client_selftest.cpp runs
// iw4x32/tools/fixtures/ident_client_vectors.json (good, wrong nonce, wrong address, expired,
// bad chain) against it, gated by iw4x32/tools/check_server_ident.py --client.

#include "Iw4x32PkiCore.hpp"

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Components
{
  namespace Iw4x32ClientIdent
  {
    // The reply's two tokens as the server sends them: "<chain> <sig>", one space, neither part
    // holds one (base64url and ","). Parsing only splits - every size rule lives in
    // VerifyIdentResponse (whose first line is the cap, run before any decode), so one refusal
    // answers both the packet handler that splits first and a direct caller, and the replay
    // exercises the cap through the verify path rather than around it.
    struct Answer
    {
      std::string ChainToken;
      std::string SigB64u;
    };

    bool ParseIdentResponse(std::string_view data, Answer& out);

    // A certificate's "addr" field ("host:port", pki.md). Split without resolving anything; a
    // host that is four dotted decimals needs no lookup (IsDottedQuad).
    struct CertAddr
    {
      std::string Host;
      int Port = 0; // 1..65535, 0 = malformed
    };

    bool SplitCertAddr(std::string_view addr, CertAddr& out);
    bool IsDottedQuad(std::string_view host);

    // Does the queried address match the certificate's binding? Exact: the port must equal, and
    // the IP must equal - either the cert's host IS the queried IP, or the queried IP is one of
    // the addresses the cert's host name resolved to (certHostIps: the one lookup's answers,
    // dotted-quad strings; empty when nothing resolved). A wildcard or empty side matches
    // nothing. No substring rules, no prefix rules: a mismatch is "unverified", full stop.
    bool IdentAddrMatches(const CertAddr& certAddr, std::string_view peerIp, int peerPort, const std::vector<std::string>& certHostIps);

    // How many ident requests one browser refresh may have in flight at once. The send loop
    // counts its outstanding asks and stops at this number - a browser page of servers is
    // served inside one refresh, not in one UDP burst (the same ceiling the task sets: 20).
    constexpr int MAX_OUTSTANDING = 20;

    // The whole client check of one answer, every input given so the host replay is byte-exact:
    // the answer's two tokens, the nonce THIS client asked, the queried address (IP as a dotted
    // string + port), the cert host's resolved IPs, the time to check validity at, the revoked
    // serials (empty = no list loaded = skip that check, the task's rule for a launcher that
    // never fetched one), and - last, defaulted - the roots: nullptr takes the roots THIS build
    // compiles in (CompiledInRoots below); only the host replay passes a list of its own, the
    // fixture's TEST ONLY root.
    //
    // In order: the chain cap (its first line, before any decode or allocation bigger than the
    // packet), then the chain itself (structure, canonical form, root -> intermediate -> leaf,
    // kind "server", the revocation list against both chain serials, validity - an empty list
    // checks nothing, the task's rule for a launcher that never fetched one), then the cert addr
    // against the queried address, then the signature over IdentMessage(nonce, chain) against
    // the leaf's key. On Ok, certName gets the certificate's display name (the browser
    // console line prints it).
    //
    // The connect-path promise, checked by check_server_ident.py --client: nothing in this
    // file resolves a name, opens a socket or waits. The DNS answer arrives in certHostIps,
    // gathered by the caller OUTSIDE any packet or connect path, so a slow lookup can never
    // stall a connect, and a refusal is a return value, never a block.
    //
    Iw4x32Pki::Error VerifyIdentResponse(std::string_view chainToken, std::string_view sigB64u, std::string_view askedNonce,
                                         std::string_view peerIp, int peerPort, const std::vector<std::string>& certHostIps,
                                         std::string_view now, const std::set<std::string>& revoked, std::string& certName,
                                         const std::vector<Iw4x32Pki::PublicKey>* roots = nullptr);

    // The roots the build pins, behind one call: the pinned-roots table is read here so the
    // verify path above takes every input as an argument (the host replay pins the fixture's
    // TEST root through the same decode path). A refusal is a return value; reading the table
    // opens nothing and resolves nothing, so this stays outside the connect-path promise above.
    const std::vector<Iw4x32Pki::PublicKey>& CompiledInRoots();
  }
}
