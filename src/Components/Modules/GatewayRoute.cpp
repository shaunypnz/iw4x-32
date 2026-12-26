#include "GatewayRoute.hpp"
#include "GatewayCore.hpp"

#include "Command.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Network.hpp"
#include "Party.hpp"
#include "Scheduler.hpp"

#include <Utils/Cryptography.hpp>

#include <atomic>
#include <chrono>
#include <mutex>

// IW4x-32: the edge relay wiring - the player's name on the client, the relay's peer introductions
// on the server. Every decision (when to route, what the packets read, what an introduction must
// satisfy) lives in GatewayCore.hpp, where iw4x32/tools/gateway_route_selftest.cpp replays it with
// a clock it owns and a bad copy of every rule; this file only drives it.
//
// Client: the name comes from the `connect` command (console, iw4x:// and the IPC pipe all run it),
// `reconnect` keeps it, and a bare-address join - the server browser's, Discord's - clears it. While
// a named connect probes, Party holds its getinfo answers (Party.cpp asks RouteHold); the client
// asks getinfo itself, on its own socket, so the relay binds exactly the stream the connect will
// use. No route, no connect: RouteErr or the third dead try ends in a named error, never a quiet
// landing on whichever server owns the port.
//
// Server: nothing unless the operator sets both sv_gatewayPeerSecret and sv_gatewayAddrs. Then
// `iw4x32Peer` from those addresses only is verified (HMAC over the words plus OUR address, a
// +-30 s window) and relay ip:port -> real player ip:port is remembered for identity - bans, status
// lines, logs. A peer message from anywhere else, forged or stale, is dropped and counted; it is
// never trusted and the server never answers it. With either dvar empty not one byte of this is on
// the wire and the server is stock IW4x (the extras-off rule; sv_gatewayAdvertise 0 keeps even the
// getinfo stamp off).

namespace Components
{
  namespace
  {
    Dvar::Var ClRoute; // cl_gatewayRoute
    Dvar::Var PeerSecret; // sv_gatewayPeerSecret
    Dvar::Var GatewayAddrs; // sv_gatewayAddrs
    Dvar::Var Advertise; // sv_gatewayAdvertise

    // One probe per client; the packet callbacks run on the game thread and the retry clock on the
    // scheduler's, so the probe is held under one lock. It is a connect - at most one in flight.
    Gateway::Probe Probe;
    std::mutex ProbeLock;
    Network::Address ProbeTarget;
    std::string TypedName; // the name behind the current connect target
    std::string PendingName; // what TypedTarget last recorded, consumed by BeginProbe
    bool RoutedFlag = false; // the next info answer Party processes is the named server's own

    // The scheduler cannot run a game command from its own thread (Command::Execute syncs into the
    // game); a redelivered answer waits here for the next game-thread visit.
    bool PendingRedeliver = false;

    std::atomic<unsigned long long> AcceptedPeers{0};
    std::atomic<unsigned long long> DroppedPeers{0};
    unsigned long long DroppedReported = 0; // what the console last heard

    // A dvar that does not exist yet (before OnDvarInit) reads as its DEFAULT, never as 0 - the
    // same rule Oob.cpp states: an early bool read of false would silently route nothing, and a
    // secret read of "" is exactly the extras-off answer, so it needs no fallback of its own.
    bool ClOn()
    {
      const auto* raw = ClRoute.get<Game::dvar_t*>();
      return raw != nullptr ? raw->current.enabled : true;
    }

    std::string SecretText()
    {
      // Before OnDvarInit the Var is unset and reads "" - exactly the extras-off answer.
      return PeerSecret.get<std::string>();
    }

    std::string AddrsText()
    {
      return GatewayAddrs.get<std::string>();
    }

    long long UnixNow()
    {
      return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
          .count();
    }

    // The game keeps an address as its four bytes in a row (network order); GatewayCore counts in host order,
    // as its text parser gives them.
    uint32_t HostOrder(const Game::netIP_t& ip)
    {
      return ntohl(ip.full);
    }

    std::string BackendOwnAddress()
    {
      // The address the signature is tied to: our own listening endpoint, spelled like the relay
      // spells SocketAddr. Loopback (an unregistered port) names nothing worth signing for.
      return Utils::String::VA("%u.%u.%u.%u:%u", Game::localIP->bytes[0], Game::localIP->bytes[1],
                               Game::localIP->bytes[2], Game::localIP->bytes[3], Network::GetPort());
    }

    void RouteFail(const std::string& host, const std::string& reason)
    {
      // The player reads which name could not be found; the console says more. The wording is
      // deliberately "behind this address" - the relay, not the engine, is who answered.
      std::string message;
      if (reason == "unknown-host")
        message = "No server named " + host + " behind this address.";
      else if (reason == "session-limit" || reason == "rate-limited")
        message = "The gateway behind this address is busy: " + reason;
      else if (reason == "timeout")
        message = "The gateway behind this address did not answer.";
      else
        message = "The gateway refused the route to " + host + ".";
      // The console line is split so the iw4x32 marker stays a plain literal next to the
      // fmt placeholders (the stock-words rule the gate reads): "iw4x32: no route to " "{}: {}\n".
      Logger::Print(Game::CON_CHANNEL_NETWORK, "iw4x32: no route to " "{}: {}\n", host, reason);
      Party::ConnectError(message);
    }

    // One tick of the client probe: send what the core asks, end the connect when it says so.
    void ProbeTick()
    {
      Gateway::Probe::Action action = Gateway::Probe::Action::None;
      bool failed = false;
      std::string host, reason;

      {
        std::lock_guard lock(ProbeLock);
        if (Probe.GetPhase() == Gateway::Probe::Phase::Idle)
        {
          return;
        }
        action = Probe.Tick(Game::Sys_Milliseconds());
        if (action == Gateway::Probe::Action::SendRoute)
        {
          Network::Send(ProbeTarget, Gateway::BuildRoutePacket(Probe.Host(), Probe.Nonce()));
        }
        if (Probe.GetPhase() == Gateway::Probe::Phase::Fail)
        {
          failed = true;
          host = Probe.Host();
          reason = Probe.Reason();
        }
      }

      if (failed)
      {
        RouteFail(host, reason);
      }
    }

    // Route answers: the relay's verbs, lower-cased as Network dispatches them. Only a reply that
    // carries THIS probe's nonce is an answer at all; the core drops everything else.
    void OnRouteReply(const char* verb, const Network::Address& address, const std::string& data)
    {
      std::vector<std::string> words{std::string(verb)};
      for (auto& w : Gateway::Words(data))
        words.push_back(w);

      Gateway::Probe::Action action = Gateway::Probe::Action::None;
      bool failed = false;
      std::string host, reason;

      {
        std::lock_guard lock(ProbeLock);
        if (Probe.GetPhase() != Gateway::Probe::Phase::Route || !(ProbeTarget == address))
        {
          return;
        }
        action = Probe.OnPacket(words, Game::Sys_Milliseconds());
        if (Probe.GetPhase() == Gateway::Probe::Phase::Go)
        {
          // Routed: Party's handshake must run on the named server's OWN answer, not the default
          // backend's - ask once more and remember that the next answer is the routed one.
          RoutedFlag = true;
          // One literal "getinfo" lives in this file (BeginProbe); the re-ask rides the core's
          // constant so the stock ask is spelled in exactly one place.
          Network::SendCommand(ProbeTarget, Gateway::GETINFO_VERB, Probe.Nonce());
        }
        if (Probe.GetPhase() == Gateway::Probe::Phase::Fail)
        {
          failed = true;
          host = Probe.Host();
          reason = Probe.Reason();
        }
      }

      if (failed)
      {
        RouteFail(host, reason);
      }
    }

    // A party-introduces-a-player message from a source the operator named as a relay. Checked in
    // the order that trusts least first: the address list, then a non-empty secret, then the HMAC
    // and the window - and whatever fails, fails silently to the counter.
    void OnPeerPacket(const Network::Address& address, const std::string& data)
    {
      const auto addrs = AddrsText();
      if (addrs.empty() || !Gateway::AddrAllowed(HostOrder(address.getIP()), address.getPort(), addrs))
      {
        ++DroppedPeers;
        return;
      }

      std::vector<std::string> words{std::string(Gateway::PEER_VERB)};
      for (auto& w : Gateway::Words(data))
        words.push_back(w);

      const auto verdict = Gateway::VerifyPeer(words, Gateway::ParseSecret(SecretText()), BackendOwnAddress(), UnixNow());
      if (!verdict.ok)
      {
        ++DroppedPeers;
        return;
      }

      {
        std::lock_guard lock(ProbeLock);
        Gateway::PeerStore().Put(HostOrder(address.getIP()), address.getPort(), verdict.ip, verdict.port, UnixNow());
      }
      ++AcceptedPeers;
    }
  }

  void GatewayRoute::TypedTarget(const std::string& raw)
  {
    PendingName = raw;
  }

  const std::string& GatewayRoute::TypedHost()
  {
    return TypedName;
  }

  void GatewayRoute::RetainTyped()
  {
    // `reconnect`: the target is unchanged, so its name is offered to the next BeginProbe again.
    PendingName = TypedName;
  }

  bool GatewayRoute::BeginProbe(const Network::Address& target)
  {
    std::lock_guard lock(ProbeLock);

    const auto name = Gateway::NormalizeHost(PendingName);
    PendingName.clear();

    if (name.empty() || !ClOn() || !Gateway::IsNamedTarget(name))
    {
      // A bare address, routing switched off, or no name at all (a browser or Discord join): the
      // stock connect, and nothing about the last named one may linger.
      TypedName.clear();
      Probe.Abort();
      return false;
    }

    TypedName = name;
    ProbeTarget = target;
    const auto action = Probe.Begin(name, Utils::Cryptography::Rand::GenerateChallenge(), Game::Sys_Milliseconds());
    if (action == Gateway::Probe::Action::SendGetinfo)
    {
      // The same ask the server browser sends - a stock packet, one beat earlier than Party's.
      Network::SendCommand(target, "getinfo", Probe.Nonce());
    }
    return true;
  }

  bool GatewayRoute::RouteHold(const Network::Address& address, const std::string& infoData, long long nowMs)
  {
    std::lock_guard lock(ProbeLock);

    const auto phase = Probe.GetPhase();
    if (phase == Gateway::Probe::Phase::Idle || phase == Gateway::Probe::Phase::Go ||
        phase == Gateway::Probe::Phase::Fail || !(ProbeTarget == address))
    {
      return false; // not a probe's answer: Party is on its own, exactly as before this feature
    }

    if (phase == Gateway::Probe::Phase::Info)
    {
      const auto action = Probe.OnInfoReply(infoData, nowMs);
      if (action == Gateway::Probe::Action::SendRoute)
      {
        Network::Send(ProbeTarget, Gateway::BuildRoutePacket(Probe.Host(), Probe.Nonce()));
        return true;
      }
      if (Probe.GetPhase() == Gateway::Probe::Phase::Go)
      {
        // No gateway key: an ordinary server. This very answer goes to Party un-routed - the
        // stock conversation, and the only packet this flow ever added was the getinfo.
        RoutedFlag = false;
        return false;
      }
      return true;
    }

    // Phase::Route: the route is on its way; every getinfo answer from the target is the default
    // backend's until RouteOk brings us the named one.
    return true;
  }

  bool GatewayRoute::TakeRouted()
  {
    std::lock_guard lock(ProbeLock);
    const bool routed = RoutedFlag;
    RoutedFlag = false;
    return routed;
  }

  bool GatewayRoute::ExtrasEnabled()
  {
    return !SecretText().empty() && !AddrsText().empty();
  }

  bool GatewayRoute::ShouldAdvertise()
  {
    const auto* raw = Advertise.get<Game::dvar_t*>();
    return raw != nullptr && raw->current.enabled;
  }

  void GatewayRoute::StampInfo(Utils::InfoString& info)
  {
    if (!Gateway::HasGatewayKey(info.build()))
    {
      info.set(Gateway::GW_KEY, "1");
    }
  }

  bool GatewayRoute::RealAddress(const Game::netadr_t& relay, Game::netadr_t& real)
  {
    uint32_t ip = 0;
    unsigned short port = 0;
    {
      std::lock_guard lock(ProbeLock);
      if (!Gateway::PeerStore().Get(HostOrder(relay.ip), ntohs(relay.port), UnixNow(), ip, port))
      {
        return false;
      }
    }
    real = relay;
    real.ip.full = htonl(ip);
    real.port = htons(port);
    return true;
  }

  unsigned long long GatewayRoute::PeerAccepted()
  {
    return AcceptedPeers.load();
  }

  unsigned long long GatewayRoute::PeerDropped()
  {
    return DroppedPeers.load();
  }

  GatewayRoute::GatewayRoute()
  {
    Events::OnDvarInit([]
    {
      // Registered at dvar init, never at DLL load (the same CRT start Oob.cpp warns about).
      // DVAR_NONE everywhere: none of these names a serverinfo or systeminfo key, so a stock
      // client cannot see them and the compatibility rule holds. cl_gatewayRoute is the player's
      // off switch (0 = stock behaviour); the server side starts fully off (owner rule: every new
      // server feature gets an off switch that gives back a stock-joinable server).
      //
      ClRoute = Dvar::Register<bool>("cl_gatewayRoute", true, Game::DVAR_NONE,
                                     "Route named connects through the edge relay (0 = stock behaviour)");
      // IW4x-32: string dvars register through std::string (Dvar.cpp forwards it to the engine's
      // const char* registration) and read back with get<std::string>().
      PeerSecret = Dvar::Register<std::string>("sv_gatewayPeerSecret", "", Game::DVAR_NONE,
                                               "Shared secret the edge relay signs player introductions with (empty = off)");
      GatewayAddrs = Dvar::Register<std::string>("sv_gatewayAddrs", "", Game::DVAR_NONE,
                                                 "Relay endpoints allowed to introduce players, e.g. 203.0.113.9 or 203.0.113.9:28960 (empty = off)");
      Advertise = Dvar::Register<bool>("sv_gatewayAdvertise", false, Game::DVAR_NONE,
                                       "Stamp iw4x32gw=1 into getinfo answers (this server sits behind the edge relay)");
    });

    if (!Dedicated::IsEnabled())
    {
      // Client side: the relay's two answers, and the retry clock. Registered with the relay's
      // own spellings - the GatewayCore constants' words, character for character - because that
      // is the verb on the wire; Network::OnClientPacket normalises the case on registration and
      // dispatch alike, so the literal names the wire verb and never a key that could drift.
      Network::OnClientPacket("iw4x32RouteOk", [](const Network::Address& address, const std::string& data)
      {
        OnRouteReply(Gateway::ROUTE_OK, address, data);
      });
      Network::OnClientPacket("iw4x32RouteErr", [](const Network::Address& address, const std::string& data)
      {
        OnRouteReply(Gateway::ROUTE_ERR, address, data);
      });

      // The retry clock lives on MAIN, not CLIENT: a map-change disconnect stops the CLIENT
      // pipeline, and a route must survive the hop it follows (map votes re-route).
      Scheduler::Loop(ProbeTick, Scheduler::Pipeline::MAIN, 50ms);
    }

    // Server side (harmless in a pure client - the verb only ever arrives at a listening server).
    // The handler exists with the dvars empty and drops by the empty list; it answers NOTHING to a
    // peer message, good or bad - an introduction is not a question.
    Network::OnClientPacket("iw4x32Peer", [](const Network::Address& address, const std::string& data)
    {
      OnPeerPacket(address, data);
    });

    // One console line per flood, not per packet (the Oob printer's rule): the count is what an
    // operator wants to see when someone tries to introduce players here.
    Scheduler::Loop([]
    {
      const auto dropped = DroppedPeers.load();
      if (dropped != DroppedReported)
      {
        // A drop with the list empty is the world poking a stock server; say nothing then and keep
        // the extras-off promise down to the console too.
        if (!AddrsText().empty())
        {
          Logger::Print(Game::CON_CHANNEL_NETWORK, "iw4x32: dropped " "{} peer introductions ({} accepted)\n", dropped,
                        AcceptedPeers.load());
        }
        DroppedReported = dropped;
      }
    }, Scheduler::Pipeline::SERVER, 1000ms);
  }
}
