#include "Iw4x32Ident.hpp"
#include "Iw4x32PkiCore.hpp"
#include "Iw4x32PkiRoots.hpp"

#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Network.hpp"
#include "Oob.hpp"

#include "Utils/IO.hpp"

#include <cstring>
#include <ctime>

// IW4x-32: server identity.
//
// A server that says it is IW4x-32 only says so with a name today - anyone can set sv_hostname
// to anything. With a certificate chain (sv_iw4x32Cert) and the private key of its leaf (sv_iw4x32Key)
// this server instead PROVES it: "iw4x32Ident <nonce>" is answered with the chain and an Ed25519
// signature over ("iw4x32-ident-v1\n" + nonce + "\n" + chain), which only the holder of that key
// can produce, over a fresh nonce so an old answer cannot be replayed. The format and the chain
// rules are iw4x32/reference/pki.md; the verifying side is the same core (Iw4x32PkiCore) the
// client task will use.
//
// The compatibility rule (owner 2026-12-20) decides the shape: with no certificate configured -
// the default, and the off switch - this module answers nothing and advertises nothing: every
// packet a stock-style server gets today gets the same answer from it, byte for byte, and a stock
// client cannot see the two dvars (DVAR_NONE). The extra getInfo key appears only once a chain is
// actually loaded, and it is the constant "iw4x32ident\1" - thirteen bytes, so the info string of
// a 32-player server stays well under the engine's limit (gate in iw4x32/tools/check_server_ident.py).
//
// The private key is read once at server start into memory that is zeroed on the way out and
// never written to a log line - the dvar holds a path, and the path is never printed either; the
// console message on a load failure names only the certificate file. Signing is one tweetnacl
// pass per answered ask, behind the OOB limiter's ident bucket (OobLimiterCore.hpp: burst 4,
// one per second per source, and the same challenge-freshness rule the open playlist uses - a
// spoofed source must have a live getchallenge first, or it gets nothing).

namespace Components
{
  namespace
  {
    Dvar::Var CertPath; // sv_iw4x32Cert
    Dvar::Var KeyPath; // sv_iw4x32Key

    // What the handler answers with, loaded once at server start. ChainToken is the verified
    // wire chain as one token (intermediate "," leaf); Seed is the leaf's private seed - the
    // one secret here, never printed, zeroed when replaced.
    std::string ChainToken;
    Iw4x32Pki::Seed Seed{};
    bool Ready = false;

    void SecureErase(std::string& text)
    {
      // volatile so the compiler cannot drop the zeroing of a buffer about to die
      volatile char* data = text.data();
      for (std::size_t i = 0; i < text.size(); ++i)
      {
        data[i] = 0;
      }
      text.clear();
    }

    void SecureErase(Iw4x32Pki::Seed& seed)
    {
      volatile std::uint8_t* data = seed.data();
      for (std::size_t i = 0; i < seed.size(); ++i)
      {
        data[i] = 0;
      }
    }

    // Read the chain file and the key file, check they belong together, and check the chain as
    // far as this build can: structure, the 600-byte cap, and validity now, always; the root
    // signature only if a root is pinned (Iw4x32PkiRoots.hpp - until the owner pins one, only a
    // CLIENT decides trust, so a missing pin is a warning here, not a refusal). A chain whose
    // signature does not verify against a PINNED root is refused: that server would answer every
    // client with a chain the clients reject.
    //
    bool LoadIdentity(const std::string& certFile, const std::string& keyFile)
    {
      std::string chainText = Utils::IO::ReadFile(certFile);
      if (chainText.empty())
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: cannot read the certificate chain from {}\n", certFile.c_str());
        return false;
      }

      std::string intermediateWire, leafWire;
      if (!Iw4x32Pki::SplitChainFile(chainText, intermediateWire, leafWire))
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: {} must hold the intermediate wire form, a newline, the leaf wire form\n",
                      certFile.c_str());
        return false;
      }

      std::string keyText = Utils::IO::ReadFile(keyFile);
      if (keyText.empty())
      {
        // Note what is missing without echoing the path further than this line, which names it
        // because the operator needs it to fix a typo - the KEY CONTENTS never appear anywhere.
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: cannot read the private key file\n");
        SecureErase(chainText);
        return false;
      }
      Iw4x32Pki::Seed seed{};
      if (!Iw4x32Pki::ParseKeyFile(keyText, seed))
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: the key file is not an iw4x32-ed25519-v1 key\n");
        SecureErase(keyText);
        SecureErase(chainText);
        return false;
      }
      SecureErase(keyText);

      const auto now = Iw4x32Pki::UtcTimestamp(static_cast<long long>(std::time(nullptr)));
      const auto roots = Iw4x32Pki::PinnedRoots();

      Iw4x32Pki::Cert leaf{};
      std::string leafJson;
      Iw4x32Pki::Signature leafSig{};
      if (const auto e = Iw4x32Pki::DecodeCert(leafWire, leaf, leafJson, leafSig); e != Iw4x32Pki::Error::Ok)
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: the leaf certificate is refused ({})\n", Iw4x32Pki::ErrorName(e));
        SecureErase(seed);
        SecureErase(chainText);
        return false;
      }

      // the key must be the key the leaf cert binds, or every signature would be meaningless
      Iw4x32Pki::PublicKey fromSeed{};
      if (!Iw4x32Pki::Ed25519PublicFromSeed(seed, fromSeed) || !leaf.HasPub || std::memcmp(fromSeed.data(), leaf.Pub.data(), 32) != 0)
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: the private key does not match the leaf certificate\n");
        SecureErase(seed);
        SecureErase(chainText);
        return false;
      }

      if (roots.empty())
      {
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: no root pinned in this build - the chain is served unverified, clients decide\n");
      }
      else
      {
        // empty revoked set: a server advertising its own revocation state is a later task; the
        // client-side verifier takes a list from wherever its owner configures one
        if (const auto e = Iw4x32Pki::VerifyChain(roots, intermediateWire, leafWire, "server", now, {}); e != Iw4x32Pki::Error::Ok)
        {
          Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: the chain does not verify against the pinned root ({})\n", Iw4x32Pki::ErrorName(e));
          SecureErase(seed);
          SecureErase(chainText);
          return false;
        }
      }

      SecureErase(chainText);
      ChainToken = Iw4x32Pki::JoinChainToken(intermediateWire, leafWire);
      Seed = seed;
      SecureErase(seed);
      return true;
    }

    void ForgetIdentity()
    {
      SecureErase(ChainToken);
      SecureErase(Seed);
      Ready = false;
    }
  }

  bool Iw4x32Ident::HasCert()
  {
    return Ready;
  }

  Iw4x32Ident::Iw4x32Ident()
  {
    Events::OnDvarInit([]
    {
      // DVAR_NONE (the compatibility rule): invisible to a stock client, never sent in any
      // infostring, never archived - a server that does not ask for identity is exactly the
      // server of yesterday. The values are PATHS; they are never logged beyond the two load
      // messages above, and only when the operator has to fix a typo.
      //
      CertPath = Dvar::Register<const char*>("sv_iw4x32Cert", "", Game::DVAR_NONE,
                                             "File holding this server's IW4x-32 certificate chain (intermediate, newline, leaf)");
      KeyPath = Dvar::Register<const char*>("sv_iw4x32Key", "", Game::DVAR_NONE,
                                            "File holding the Ed25519 key of the leaf certificate (read once at start, never logged)");
    });

    Events::OnSVInit([]
    {
      // Once per server start, after the command line and the config have set the paths. No
      // certificate is the off switch: with either dvar empty nothing loads, nothing answers,
      // nothing is advertised.
      //
      if (!Dedicated::IsEnabled())
      {
        return;
      }

      const std::string cert = CertPath.get<std::string>();
      const std::string key = KeyPath.get<std::string>();
      if (cert.empty() || key.empty())
      {
        ForgetIdentity();
        return;
      }

      ForgetIdentity();
      if (LoadIdentity(cert, key))
      {
        Ready = true;
        Logger::Print(Game::CON_CHANNEL_NETWORK, "Iw4x32Ident: answering iw4x32Ident\n");
      }
    });

    Network::OnClientPacket("iw4x32Ident", [](const Network::Address& address, const std::string& data)
    {
      // No certificate configured - or a client running this DLL without a server: exactly
      // today's behaviour, no answer at all, not even a refusal.
      //
      if (!Ready)
      {
        return;
      }

      // The ask is one token: data is the text after the command word (Network.cpp), so it must
      // be the nonce itself - 16..64 printable characters. Anything else is ignored like an
      // unknown command.
      //
      if (!Iw4x32Pki::ValidNonce(data))
      {
        return;
      }

      // Its own limiter row: burst 4, one per second per source, challenge-freshness rule and
      // the sv_oobRateLimit off switch included (Oob.cpp). A dropped ask sends nothing back.
      //
      if (!Oob::AllowIdent(address))
      {
        return;
      }

      const std::string message = Iw4x32Pki::IdentMessage(data, ChainToken);
      Iw4x32Pki::Signature sig{};
      if (!Iw4x32Pki::Ed25519Sign(Seed, message, sig))
      {
        return;
      }

      // "iw4x32IdentResponse <chain> <sig>": the chain token first, a space, the base64url
      // signature - the shape a client verifier reads without any escaping (neither part
      // holds a space).
      //
      Network::SendCommand(address, "iw4x32IdentResponse", ChainToken + " " + Iw4x32Pki::B64uEncode(sig.data(), sig.size()));
    });
  }
}
