#pragma once

extern "C"
{
  void Dedicated_Com_ClampMsec_Stub();

  void Dedicated_Com_ClampMsec(int msec);
}

namespace Components
{
  class Dedicated : public Component
  {
  public:
    Dedicated();

    static SteamID PlayerGuids[Game::MAX_CLIENTS][2]; // IW4x-32: one per player slot, not one per stock slot
    static Dvar::Var SVLanOnly;
    static Dvar::Var SVMOTD;
    static Dvar::Var COMLogFilter;
    static Dvar::Var SnapFloor; // IW4x-32: our floor on the per-client snapshot interval

    static const Game::dvar_t* com_dedicated;

    static bool IsEnabled();
    static bool IsRunning();

    // Return true if the command, which starts a map, has to wait until we
    // have set up the session, in which case we run it then (see
    // PostInitialization()).
    //
    static bool DeferMapCommand(const Command::Params* params);

    static void Heartbeat();

    static void ApplySnapshotFloor(); // IW4x-32: hold every client's interval at the floor
    static void PrintSnapshotIntervals(); // IW4x-32: what each slot's interval is right now (snapstat)

  private:
    friend void (::Dedicated_Com_ClampMsec)(int msec);

    static void InitDedicatedServer();

    static void PostInitialization();
    static void PostInitialization_Hk();

    static bool RunningStartupCommands;
    static std::vector<std::string> DeferredMapCommands;

    static void Com_ClampMsec(int msec);

    static void TransmitGuids();

    static void TimeWrapStub(Game::errorParm_t code, const char* message);
  };
}
