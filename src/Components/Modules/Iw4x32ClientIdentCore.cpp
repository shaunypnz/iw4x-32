// IW4x-32: the client-side verify core for "iw4x32IdentResponse" (see Iw4x32ClientIdentCore.hpp).
// No engine symbols: iw4x32/tools/ident_client_selftest.cpp builds this same file on the host.

#include "Iw4x32ClientIdentCore.hpp"

#include "Iw4x32PkiRoots.hpp"

#include <cstring>

namespace Components
{
  namespace Iw4x32ClientIdent
  {
    namespace
    {
      // One token with no spaces in it: what a reply is split on, what a chain token must stay.
      bool NoSpaces(std::string_view s)
      {
        return s.find(' ') == std::string_view::npos;
      }

      bool AllDigits(std::string_view s)
      {
        for (const char c : s)
        {
          if (c < '0' || c > '9') return false;
        }
        return !s.empty();
      }
    }

    bool ParseIdentResponse(const std::string_view data, Answer& out)
    {
      const auto space = data.find(' ');
      if (space == std::string_view::npos || space == 0 || space + 1 >= data.size()) return false;
      const auto chain = data.substr(0, space);
      const auto sig = data.substr(space + 1);
      // exactly two tokens: the OOB command is "cmd <chain> <sig>", nothing trails it. Sizes are
      // VerifyIdentResponse's refusal (its cap line runs before any decode), so the replay
      // exercises that rule instead of an earlier copy of it
      if (!NoSpaces(chain) || !NoSpaces(sig)) return false;
      out.ChainToken = chain;
      out.SigB64u = sig;
      return true;
    }

    bool SplitCertAddr(const std::string_view addr, CertAddr& out)
    {
      const auto colon = addr.rfind(':');
      if (colon == std::string_view::npos) return false;
      const auto host = addr.substr(0, colon);
      const auto port = addr.substr(colon + 1);
      if (host.empty() || !AllDigits(port) || port.size() > 5) return false;
      const int value = std::stoi(std::string(port));
      if (value < 1 || value > 65535) return false;
      out.Host = host;
      out.Port = value;
      return true;
    }

    bool IsDottedQuad(const std::string_view host)
    {
      int parts = 0;
      std::size_t digits = 0;
      int value = 0;
      for (std::size_t i = 0; i <= host.size(); ++i)
      {
        const char c = i < host.size() ? host[i] : '.'; // the virtual dot closes the last part
        if (c == '.')
        {
          if (digits == 0 || value > 255) return false;
          ++parts;
          digits = 0;
          value = 0;
        }
        else if (c >= '0' && c <= '9')
        {
          value = value * 10 + (c - '0');
          if (++digits > 3) return false;
        }
        else
        {
          return false;
        }
      }
      if (parts != 4) return false;
      // no leading zeros: "203.0.113.07" is not the same TEXT as an address's canonical form,
      // and a match is TEXT equality - "07" resolving to the same peer would be a substring rule
      return host == [&host]
      {
        std::string canon;
        std::size_t at = 0;
        for (int part = 0; part < 4; ++part)
        {
          auto dot = host.find('.', at);
          canon += std::to_string(std::stoi(std::string(host.substr(at, dot - at))));
          if (part < 3) canon += '.';
          at = dot + 1;
        }
        return canon;
      }();
    }

    bool IdentAddrMatches(const CertAddr& certAddr, const std::string_view peerIp, const int peerPort,
                          const std::vector<std::string>& certHostIps)
    {
      if (certAddr.Port == 0 || certAddr.Port != peerPort) return false;
      if (certAddr.Host.empty() || peerIp.empty()) return false;
      if (IsDottedQuad(certAddr.Host))
      {
        // the cert names an IP: it must BE the queried IP, resolved names do not apply
        return certAddr.Host == peerIp;
      }
      // the cert names a host: the queried IP must be one of that host's one lookup's answers
      for (const auto& ip : certHostIps)
      {
        if (ip == peerIp) return true;
      }
      return false;
    }

    Iw4x32Pki::Error VerifyIdentResponse(const std::string_view chainToken, const std::string_view sigB64u,
                                         const std::string_view askedNonce, const std::string_view peerIp, const int peerPort,
                                         const std::vector<std::string>& certHostIps, const std::string_view now,
                                         const std::set<std::string>& revoked, std::string& certName,
                                         const std::vector<Iw4x32Pki::PublicKey>* roots)
    {
      certName.clear();

      // The cap first, above any decode (the one refusal a packet could buy oversized work with);
      // it is a line of this function, so no split can step around it. Then the chain
      // (structure, canonical form, root -> intermediate -> leaf, kind "server", validity) -
      // revocation is checked HERE only for serials the cached list holds (the task's rule: a
      // list the launcher never fetched is empty and checks nothing).
      if (chainToken.size() > 2 * Iw4x32Pki::MAX_CERT_WIRE + 1) return Iw4x32Pki::Error::Oversize;
      std::string intermediateWire, leafWire;
      if (!Iw4x32Pki::SplitChainToken(chainToken, intermediateWire, leafWire)) return Iw4x32Pki::Error::Format;

      // the chain to the roots THIS build compiles in unless the caller is the host replay
      const auto& pinned = roots != nullptr ? *roots : CompiledInRoots();
      Iw4x32Pki::Cert leaf;
      if (const auto e = Iw4x32Pki::VerifyChain(pinned, intermediateWire, leafWire, "server", now, revoked, &leaf);
          e != Iw4x32Pki::Error::Ok)
          return e;

      // the certificate must bind the address we actually queried (pki.md "addr")
      CertAddr certAddr;
      if (!SplitCertAddr(leaf.Addr, certAddr)) return Iw4x32Pki::Error::Format;
      if (!IdentAddrMatches(certAddr, peerIp, peerPort, certHostIps)) return Iw4x32Pki::Error::Format;

      // the signature: over ("iw4x32-ident-v1\n" + the nonce THIS client asked + "\n" + the chain
      // token as received), against the leaf's own key. A reply for another nonce, a trimmed or
      // swapped chain, or an answer not signed by the leaf's holder all die here.
      std::string sigRaw;
      if (!Iw4x32Pki::B64uDecode(sigB64u, sigRaw) || sigRaw.size() != 64) return Iw4x32Pki::Error::Format;
      Iw4x32Pki::Signature sig{};
      std::memcpy(sig.data(), sigRaw.data(), 64);
      if (!Iw4x32Pki::Ed25519Verify(leaf.Pub, Iw4x32Pki::IdentMessage(askedNonce, chainToken), sig))
        return Iw4x32Pki::Error::Signature;

      certName = leaf.Name;
      return Iw4x32Pki::Error::Ok;
    }

    const std::vector<Iw4x32Pki::PublicKey>& CompiledInRoots()
    {
      // The pinned-roots table of Iw4x32PkiRoots.hpp, decoded once through the same base64url
      // path every wire key takes (PinnedRoots). An empty table verifies nothing - VerifyChain
      // answers "root" for it - which is the safe failure until the owner pins a real root.
      static const std::vector<Iw4x32Pki::PublicKey> Roots = Iw4x32Pki::PinnedRoots();
      return Roots;
    }
  }
}
