#pragma once

// IW4x-32: this interface speaks Network::Address and Utils::InfoString, and STDInclude.hpp does
// not carry InfoString - include what we use so any translation unit can read this header.
#include "Network.hpp"

#include <Utils/InfoString.hpp>

namespace Components
{
  // IW4x-32: connect by hostname through the edge relay. The wire rules and every decision are in
  // GatewayCore.hpp (replayed by iw4x32/tools/gateway_route_selftest.cpp); this component is the
  // wiring: the typed hostname, the route request on the game's own client socket, and the peer
  // introductions the relay sends to our server side.
  class GatewayRoute : public Component
  {
  public:
    GatewayRoute();

    // Client side ------------------------------------------------------------

    // The name the player typed, next to the resolved address ("" for a bare address).
    static void TypedTarget(const std::string& raw);
    static const std::string& TypedHost();

    // `reconnect`: the target is the last one, so its name is offered to the next BeginProbe.
    static void RetainTyped();

    // A named connect is starting on `target`: ask the address who it is before Party's own
    // handshake settles. True = the probe is running and Party must hold its info answers (it
    // calls RouteHold for that); false = stock connect, nothing new on the wire.
    static bool BeginProbe(const Network::Address& target);

    // Should the getinfo answer that just arrived hold the join? True while a route is on its way;
    // a plain server's answer (no iw4x32gw) is never held - that is the stock-compat rule.
    static bool RouteHold(const Network::Address& address, const std::string& infoData, long long nowMs);

    // The answer RouteHold asked for has come and the route is done: this is the named server's
    // own answer (one-shot - it clears, and nothing about a stock answer reads routed).
    static bool TakeRouted();

    // Server side ------------------------------------------------------------

    // True when both sv_gatewayPeerSecret and sv_gatewayAddrs are set; with either empty the
    // server behaves exactly like stock IW4x and trusts nothing (the extras-off rule).
    static bool ExtrasEnabled();

    // True when a stamped getinfo answer should carry iw4x32gw=1 (sv_gatewayAdvertise).
    static bool ShouldAdvertise();

    // Stamp one info string the way Gateway::GatewayInfo does - never twice.
    static void StampInfo(Utils::InfoString& info);

    // The real player address behind a configured relay address, for identity only: bans, status
    // lines, logs and the status API. The transport keeps the relay address - that is what the
    // player's packets actually come from.
    static bool RealAddress(const Game::netadr_t& relay, Game::netadr_t& real);

    // How many peer introductions were accepted / dropped since start (console + the status API).
    static unsigned long long PeerAccepted();
    static unsigned long long PeerDropped();
  };
}
