#pragma once

#include <bitset>

// IW4x-32 anti-cheat part 2 (server-side, x64 only): sv_acCulling 1 leaves an enemy a player cannot see out of that
// player's own snapshot. Needs sv_antiCheat; with either at 0 (the default) nothing is changed.
//
// Where: the engine keeps one entity list per server frame, shared by every client, and SV_EmitPacketEntities
// (0x14023FB00) writes the difference between the list a client has and the new one. For both it asks 0x140240D70 "is
// this entity visible to this client?". Answering no there takes the entity out the way the engine itself does it (a
// stock client sees an entity leave and come back), and the shared list, the killcam and the server demo keep all of it.
//
// The one rule: the answer for a frame the client already has must be the answer given when that frame was sent, or the
// difference is written against something the client does not have. So every decision is kept with its frame.

namespace Components
{
  class IW4x32AcCulling : public Component
  {
  public:
    IW4x32AcCulling();

  private:
    static constexpr int MAX_PLAYERS = Game::MAX_CLIENTS;
    // the engine keeps 32 snapshots per client to write a difference against; twice that is never too short
    static constexpr int KEPT_FRAMES = 64;

    // one viewer x enemy pair: the last sight test and what the viewer was sent
    struct Pair
    {
      long long blockedMs;  // when every line was last found blocked (0: no such proof, so he is sent)
      long long visibleMs;  // when a line was last open
      long long sentSince;  // when a hidden enemy came back (0: he was never hidden)
      float viewerAt[3];    // where both stood in that test, and how far each may move before it proves nothing
      float enemyAt[3];
      float viewerRoom;
      float enemyRoom;
      bool hidden;          // left out of the newest snapshot
      bool jumped;          // he came back because someone spawned or was moved, not because he walked into view
    };

    struct Decision
    {
      int first;                 // the frame's first entity in the shared list: the engine's own name for the frame
      unsigned int serverFrame;
      std::bitset<MAX_PLAYERS> hidden;
    };

    using EmitPacketEntities_t = void(*)(int* context, int client, int oldClient, int oldCount, int oldFirst, int oldTime,
                                         int count, int first, int time, void* msg);
    using IsVisible_t = std::uint64_t(*)(int* entity, int client, int count, int first);

    static void SendClientMessages_Hk();
    static void EmitPacketEntities_Hk(int* context, int client, int oldClient, int oldCount, int oldFirst, int oldTime,
                                      int count, int first, int time, void* msg);
    static std::uint64_t IsVisible_Hk(int* entity, int client, int count, int first);

    static void(*SendClientMessages_Original)();
    static EmitPacketEntities_t EmitPacketEntities_Original;
    static IsVisible_t IsVisible_Original;

    static const Game::dvar_t* sv_acCulling;
    static const Game::dvar_t* sv_acCullingLoad;
    static const Game::dvar_t* sv_antiCheat;

    static Pair Pairs[MAX_PLAYERS][MAX_PLAYERS];
    static Decision Decisions[MAX_PLAYERS][KEPT_FRAMES];
    static int DecisionAt[MAX_PLAYERS];
    static long long FiredMs[MAX_PLAYERS];    // the last frame the player was firing
    static unsigned int ServerFrame;
    static long long NowMs;
    static std::size_t Cursor;
    static int EmittingTo;                    // the client a snapshot is written for right now, or -1

    static bool CullingOn();
    static bool IsViewer(int num);
    static void OnVMSwitch();
    static void ForgetPlayer(int num);
    static void Sweep();
    static int AlwaysSent(int viewer, int enemy);   // 0: no; else the rule that says so
    static bool ProofHolds(const Pair& pair, const Game::playerState_s& viewer, const Game::playerState_s& enemy);
    static bool AuditOpen(const Pair& pair);
    static void TestPair(int viewer, int enemy);
    static bool Hide(int viewer, int enemy);
    static void Report(bool force);
  };
}
