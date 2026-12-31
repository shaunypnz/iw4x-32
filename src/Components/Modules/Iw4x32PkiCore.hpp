#pragma once

// IW4x-32: the certificate core of the IW4x-32 PKI, with nothing of the engine in it.
//
// iw4x32/reference/pki.md is the format; iw4x32/tools/iw4x32_pki.py is the offline tool that issues
// it. This file is the other side: read a wire certificate, re-check that its JSON is the canonical
// form the signature covers, and walk the chain root -> intermediate -> leaf against a list of
// pinned root public keys (a list, so a root can be rotated without a flag day). Ed25519 is the
// vendored libtomcrypt's (tweetnacl); no other third-party code is used.
//
// Everything here takes time as a "YYYY-MM-DDTHH:MM:SSZ" string and keys as bytes, so the whole
// core replays on a host without the game:
//
//   iw4x32/tools/check_server_ident.py builds iw4x32/tools/pki_core_selftest.cpp with g++ against
//   this file and the libtomcrypt sources it needs, and the selftest replays EVERY case of
//   iw4x32/tools/fixtures/pki_vectors.json (positives and negatives).

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Components
{
  namespace Iw4x32Pki
  {
    using PublicKey = std::array<std::uint8_t, 32>;
    using Seed = std::array<std::uint8_t, 32>;
    using Signature = std::array<std::uint8_t, 64>;

    // A wire certificate is refused above this many bytes: a server's chain travels in one UDP
    // reply (pki.md "Limits"). Every kind is held to it; none of them comes close when honest.
    constexpr std::size_t MAX_CERT_WIRE = 600;

    // The ident nonce a client sends: printable, no spaces (it is one token of an OOB command).
    constexpr std::size_t NONCE_MIN = 16;
    constexpr std::size_t NONCE_MAX = 64;

    // The context string a server's identity signature starts with (pki.md "Server identity").
    constexpr std::string_view IDENT_CONTEXT = "iw4x32-ident-v1\n";

    enum class Error
    {
      Ok = 0,
      Format,      // not base64url(json).base64url(sig), or a part does not decode
      Oversize,    // the wire form is over MAX_CERT_WIRE
      Json,        // the payload is not a flat JSON object of the expected value types
      Canonical,   // valid JSON, but not the canonical bytes the signature must cover
      Fields,      // a field is missing, unknown, malformed or does not belong to the kind
      Xuid,        // a player certificate's xuid is not 16 lower-case hex characters
      Kind,        // the chain is not intermediate -> leaf, or the leaf is not the kind asked for
      Issuer,      // a certificate's issuer is not its signer's serial
      Signature,   // an Ed25519 signature does not verify
      NoRoot,      // no pinned root key signed the intermediate
      Revoked,     // a serial in the chain is on the revocation list
      NotYetValid, // now < not_before
      Expired,     // now > not_after
      BadTime,     // the "now" given is not a UTC timestamp
      Crypto,      // the Ed25519 library refused a key (never expected)
    };

    // A short lower-case word per error ("signature", "expired", "issuer", ...): the reasons the
    // test vectors expect and the reason a log line prints.
    const char* ErrorName(Error error);

    struct Cert
    {
      int V = 0;
      std::string Kind;   // intermediate | server | player
      std::string Serial; // 16 lower-case hex
      std::string Issuer; // 16 lower-case hex, all zeros = the root
      bool HasPub = false;
      PublicKey Pub{};
      std::string Name;
      std::string Addr;   // server
      std::string Xuid;   // player
      std::string Role;   // player: admin | trusted
      std::string NotBefore;
      std::string NotAfter;
    };

    // base64url without padding (RFC 4648 section 5), as the PKI writes it. Decode refuses
    // padding, other alphabets and trailing bits that are not zero.
    std::string B64uEncode(const std::uint8_t* data, std::size_t size);
    bool B64uDecode(std::string_view text, std::string& out);

    // Ed25519 through libtomcrypt. Registers SHA-512 on first use.
    bool Ed25519Verify(const PublicKey& pub, std::string_view message, const Signature& sig);
    bool Ed25519Sign(const Seed& seed, std::string_view message, Signature& sig);
    bool Ed25519PublicFromSeed(const Seed& seed, PublicKey& pub);

    // One wire certificate: size cap, wire split, JSON, canonical form and the field rules of
    // pki.md. The signature is NOT checked here (that needs the signer: VerifyChain).
    Error DecodeCert(std::string_view wire, Cert& cert, std::string& json, Signature& sig);

    // A root-signed revocation list (pki.md "Revocation list"), verified against the pinned roots.
    Error DecodeRevocation(std::string_view wire, const std::vector<PublicKey>& roots, std::set<std::string>& serials);

    // root -> intermediate -> leaf. roots: the pinned root public keys (any one may have signed
    // the intermediate). wantLeafKind: "server", "player" or empty for either. now: the UTC time
    // the check is done at. revoked: serials no longer trusted (empty = no list). On Ok the
    // decoded certificates are written to leaf / intermediate when given.
    Error VerifyChain(const std::vector<PublicKey>& roots, std::string_view intermediateWire, std::string_view leafWire,
                      std::string_view wantLeafKind, std::string_view now, const std::set<std::string>& revoked,
                      Cert* leaf = nullptr, Cert* intermediate = nullptr);

    // A chain file (what sv_iw4x32Cert names): the intermediate's wire form, a newline, the leaf's
    // wire form; surrounding whitespace and a trailing newline are ignored.
    bool SplitChainFile(std::string_view text, std::string& intermediateWire, std::string& leafWire);

    // The chain as one token on the wire: intermediate "," leaf. Neither base64url nor "." holds a
    // comma, so the split is unambiguous.
    std::string JoinChainToken(std::string_view intermediateWire, std::string_view leafWire);
    bool SplitChainToken(std::string_view token, std::string& intermediateWire, std::string& leafWire);

    // A key file of the PKI tool: "iw4x32-ed25519-v1\n" + base64url(32 bytes).
    bool ParseKeyFile(std::string_view text, std::array<std::uint8_t, 32>& key);

    // 16..64 printable ASCII characters (0x21..0x7e) and no quote or backslash: one OOB token.
    bool ValidNonce(std::string_view nonce);

    // The bytes a server's identity signature covers: IDENT_CONTEXT + nonce + "\n" + chainToken.
    std::string IdentMessage(std::string_view nonce, std::string_view chainToken);

    // UTC "YYYY-MM-DDTHH:MM:SSZ" of a Unix time.
    std::string UtcTimestamp(long long unixSeconds);
    bool ValidTimestamp(std::string_view ts);
  }
}
