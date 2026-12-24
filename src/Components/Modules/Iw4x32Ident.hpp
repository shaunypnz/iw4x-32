#pragma once

namespace Components
{
  // IW4x-32: server identity (see Iw4x32Ident.cpp, Iw4x32PkiCore.hpp and iw4x32/reference/pki.md).
  //
  // A dedicated server with a certificate chain (sv_iw4x32Cert) and its private key (sv_iw4x32Key)
  // answers "iw4x32Ident <nonce>" with its chain and an Ed25519 signature over the nonce, so a client
  // can tell a real IW4x-32 server from one that only calls itself that. With no certificate - the
  // default and the off switch - nothing is answered and getInfo carries nothing new: the server is
  // exactly the stock one to every client.
  class Iw4x32Ident : public Component
  {
  public:
    Iw4x32Ident();

    // A verified chain and a matching key are loaded: getInfo may advertise "iw4x32ident\1".
    static bool HasCert();
  };
}
