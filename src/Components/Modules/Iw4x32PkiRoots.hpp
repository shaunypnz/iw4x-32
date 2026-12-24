#pragma once

#include "Iw4x32PkiCore.hpp"

#include <cstring>

namespace Components
{
  namespace Iw4x32Pki
  {
    // IW4x-32: the pinned root PUBLIC keys (base64url, 32 bytes each) a chain must lead to. A list, so a
    // new root can ship next to the old one before the old one is retired (pki.md "Chain of trust").
    //
    // Empty until the owner pins the offline root (`iw4x32_pki.py init-root` prints its public key):
    // until then no chain verifies against a release build, which is the safe failure. Only public
    // keys ever go here. The TEST ONLY root of iw4x32/tools/fixtures/pki_vectors.json must never be
    // added: its private seed is public in the tool.
    inline constexpr const char* PINNED_ROOTS[] = {
      nullptr, // the list's end; real entries go above this line
    };

    inline std::vector<PublicKey> PinnedRoots()
    {
      std::vector<PublicKey> roots;
      for (const auto* entry : PINNED_ROOTS)
      {
        std::string raw;
        if (entry && B64uDecode(entry, raw) && raw.size() == 32)
        {
          PublicKey key{};
          std::memcpy(key.data(), raw.data(), 32);
          roots.push_back(key);
        }
      }
      return roots;
    }
  }
}
