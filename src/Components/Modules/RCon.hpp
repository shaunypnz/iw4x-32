#pragma once

namespace Components
{
  class RCon : public Component
  {
  public:
    RCon();

    // IW4x-32: whether this source is on the RconWhitelistAdd list. The out-of-band query
    // limiter (Oob.cpp) exempts exactly these addresses; reading the list beats registering a
    // second RconWhitelistAdd, whose name the command map would hand to whoever ran last.
    //
    static bool IsAddressWhitelisted(const Network::Address& address);

  private:
    class Container
    {
    public:
      int timestamp{};
      std::string output{};
      std::string command{};
      std::string challenge{};
      Network::Address address{};
    };

    class CryptoKeyRSA
    {
    public:
      static bool HasPublicKey();

      static Utils::Cryptography::RSA::Key& GetPublicKey();
      static Utils::Cryptography::RSA::Key& GetPrivateKey();

    private:
      static Utils::Cryptography::RSA::Key GenerateKeyPair();

      static Utils::Cryptography::RSA::Key LoadPublicKey();
      static Utils::Cryptography::RSA::Key GetPublicKeyInternal();

      static bool LoadPrivateKey(Utils::Cryptography::RSA::Key& key);
      static Utils::Cryptography::RSA::Key LoadOrGeneratePrivateKey();
      static Utils::Cryptography::RSA::Key GetPrivateKeyInternal();
    };

    static std::vector<std::size_t> RConAddresses;

    static std::string Password;
    static Network::Address PasswordTarget;

    static std::string RConOutputBuffer;

    static Dvar::Var RConPassword;
    static Dvar::Var RConLogRequests;
    static Dvar::Var RConTimeout;

    static void AddCommands();

    static bool IsRateLimitCheckDisabled();

    static void RConExecutor(const Network::Address& address, std::string data);
    static void RConSafeExecutor(const Network::Address& address, std::string command);
  };
}
