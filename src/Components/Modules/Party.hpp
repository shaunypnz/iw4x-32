#pragma once

#include <Utils/InfoString.hpp>

namespace Components
{
  class Party : public Component
  {
  public:
    Party();

    static Network::Address Target();
    static void Connect(Network::Address target, bool downloadOnly = false);
    static const char* GetLobbyInfo(SteamID lobby, const std::string& key);
    static void RemoveLobby(SteamID lobby);

    static bool PlaylistAwaiting();
    static void PlaylistContinue();
    static void PlaylistError(const std::string& error);

    static void ConnectError(const std::string& message);

    static bool IsInUserMapLobby();
    static bool IsInLobby();

    static bool IsEnabled();

    static std::string GetMotd();

    // IW4x-32: put the real slot and player counts back into a server's getinfo answer (see sv_listForEveryone).
    static void UseRealCounts(Utils::InfoString& info);
    static std::string GetHostName();
    static int GetMaxClients();

  private:
    static std::map<std::uint64_t, Network::Address> LobbyMap;

    static Dvar::Var PartyEnable;
    static Dvar::Var ListForEveryone;
    static Dvar::Var ServerVersion;
    static Dvar::Var IW4x32ConnectStatLog; // IW4x-32: the connectstat long form

    static SteamID GenerateLobbyId();

    static const Game::dvar_t* UIDvarIntStub(const char* dvar);
    static int PartyMigrate_HandlePacket();
  };
}
