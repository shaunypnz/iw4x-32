#include "StatusApi.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Scheduler.hpp"
#include "Command.hpp"
#include "Logger.hpp"
#include "Dedicated.hpp"

#include "Game/Server.hpp"

#include <version.hpp>

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// IW4x-32: inet_pton for sv_statusApiBind - it lives in ws2tcpip.h, which STDInclude's winsock2
// does not pull in; keep it AFTER that (winsock2 before ws2tcpip is the only order that builds).
#include <ws2tcpip.h>

// IW4x-32: sv_statusApi. Contract: iw4x32/reference/status_api.json. Everything a check has to
// agree with - the dvar row, the path, the rate-limit numbers, the JSON keys - is written down
// once there, and check_status_api.py compares the built DLL and a live dedicated server against it.
//
// Threading (the rule that keeps this safe): engine memory is touched ONLY on the server's own
// frame thread (the Scheduler SERVER pipeline). That thread builds a JSON string into g_Snapshot
// a few times a second; the listener thread only ever copies that string under its mutex. The
// socket thread never calls into the game, so an HTTP ask cannot re-enter the engine from the
// wrong thread - the one mistake a server of this age forgives least.
//
// Read-only by construction (the task's rule): no command is defined here except the console
// mirror `status_json`, and the HTTP side answers GET and nothing else - no set, no map, no rcon.

namespace Components
{
  namespace
  {
    // The dvar row: "min max default". The port a status ask lands on, 0 = off. No socket is
    // opened while it reads 0, and a dedicated server with the dvar unset behaves byte-for-byte
    // like every server before this module.
    const char* const SPEC_ROW = "sv_statusApi 0 65535 0";

    constexpr int RATE_BURST = 8;              // asks a source may spend at once
    constexpr int RATE_PER_SECOND = 4;         // ... and the steady refill, asks per second
    constexpr int RATE_MAP_MAX = 1024;         // remembered sources; past this the table is swept
    constexpr std::uint64_t SNAPSHOT_MS = 200; // the server thread rebuilds the reply this often
    constexpr int REQUEST_CAP = 8192;          // read no more of a request than this
    constexpr DWORD REQUEST_DEADLINE_MS = 2000; // TOTAL for reading one request, every recv
                                                // included: per-recv timeouts let a client dribble
                                                // bytes and hold this single serving thread for
                                                // minutes
    constexpr int BODY_CAP = 512 * 1024;       // refuse to answer a snapshot wider than this (a runaway name list cannot OOM a server)

    Dvar::Var g_Port;
    Dvar::Var g_Bind;

    std::mutex g_SnapshotLock;
    std::string g_Snapshot;              // built by the server thread, copied by the listener
    std::atomic<bool> g_Running{false};  // listener loop flag
    std::atomic<int> g_ActivePort{0};    // the port the listener thread was started for (0 = none)
    // Listener start/backoff bookkeeping (atomics: the thread that failed a bind is the one
    // that says when the next attempt may run). A refused bind costs one thread and one console
    // line, then backs off 2 s, 4 s, 8 s... to 30 s - never a spin, never a spam.
    std::atomic<std::uint64_t> g_NextRetryMs{0};
    std::atomic<std::uint64_t> g_RetryGapMs{2000};
    std::atomic<int> g_LastTriedPort{0}; // which port the console already spoke about

    std::uint64_t g_StartMs = 0;         // first server frame: the uptime clock
    std::uint64_t g_LastFrameMs = 0;
    std::uint64_t g_LastSnapshotMs = 0;

    // Console lines the listener thread wants said. It never calls the printer itself - the
    // printer reaches the game's console - so it parks its lines here and the SERVER frame says
    // them. A handful of lines per dvar change, not a stream.
    std::mutex g_NotesLock;
    std::vector<std::string> g_Notes;

    void Note(const std::string& line)
    {
      std::lock_guard lock(g_NotesLock);
      if (g_Notes.size() < 64)
        g_Notes.push_back(line);
    }

    // Server frame interval over the window since the last reply: three counters and no
    // allocation, written once per server frame on the game thread. The interval is what a
    // website means by "is the server keeping up": a dedicated server that cannot hold its
    // sv_fps sits in these numbers.
    std::mutex g_FrameLock;
    unsigned long long g_FrameCount = 0;
    unsigned long long g_FrameSum = 0;
    unsigned long long g_FrameMax = 0;
    std::uint64_t g_WindowStartMs = 0;

    void RecordFrame(std::uint64_t now, std::uint64_t last)
    {
      if (last == 0 || now <= last)
        return;
      const auto delta = now - last;
      std::lock_guard lock(g_FrameLock);
      if (g_WindowStartMs == 0)
        g_WindowStartMs = last;
      g_FrameCount++;
      g_FrameSum += delta;
      if (delta > g_FrameMax)
        g_FrameMax = delta;
    }

    // The window's numbers, and the window starts over: every reply covers the frames since the
    // last reply (a flat "since startup" average hides the hitch a bot is asking about).
    void TakeFrameWindow(double& avgMs, double& maxMs, double& fps, unsigned long long& frames)
    {
      std::lock_guard lock(g_FrameLock);
      avgMs = g_FrameCount ? static_cast<double>(g_FrameSum) / static_cast<double>(g_FrameCount) : 0.0;
      maxMs = static_cast<double>(g_FrameMax);
      const auto wall = g_WindowStartMs ? (GetTickCount64() - g_WindowStartMs) : 0ull;
      fps = g_FrameCount && wall ? static_cast<double>(g_FrameCount) * 1000.0 / static_cast<double>(wall) : 0.0;
      frames = g_FrameCount;
      g_FrameCount = 0;
      g_FrameSum = 0;
      g_FrameMax = 0;
      g_WindowStartMs = 0;
    }

    // The GSC script pool counters of the pinned x64 image (the exe every x64 engine address here
    // is for; sha256 in x64_game.py's pin table). Proven by reading the image, documented in the
    // 'pool' section of iw4x32/reference/status_api.json: the GScr reset (0x140226D30, at level
    // start) zeroes both dwords as ONE qword, and the child0 allocation path (0x140223FA0) INCs
    // the first. They count ALLOCATIONS since the level's GScr reset, not entries held - the
    // banks thread their free entries through the block with per-bank relative link fields we did
    // not fully read off the image, and a number a check cannot see go bad does not belong in a
    // contract. A first counter CLIMBING while the player list sits still is the script-memory
    // leak a match dies of, which is the thing worth watching on this pool today.
    volatile uint32_t* const GSCR_ALLOCS_FIRST = reinterpret_cast<volatile uint32_t*>(0x141F277B4);
    volatile uint32_t* const GSCR_ALLOCS_SECOND = reinterpret_cast<volatile uint32_t*>(0x141F277B8);

    void JsonEscape(const char* raw, std::string& out)
    {
      for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p)
      {
        switch (*p)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (*p < 0x20)
          {
            char u[8];
            std::snprintf(u, sizeof(u), "\\u%04x", *p);
            out += u;
          }
          else
          {
            out += static_cast<char>(*p); // bytes >= 0x20 (and any UTF-8 the name carries) pass through
          }
        }
      }
    }

    void AppendNumber(std::string& out, long long v)
    {
      char n[24];
      std::snprintf(n, sizeof(n), "%lld", v);
      out += n;
    }

    void AppendFixed(std::string& out, double v, int decimals)
    {
      char n[40];
      std::snprintf(n, sizeof(n), "%.*f", decimals, v);
      out += n;
    }

    void AppendJsonString(std::string& out, const char* s)
    {
      out += '"';
      JsonEscape(s ? s : "", out);
      out += '"';
    }

    // Built on the SERVER thread; reads engine state the frame loop owns.
    void BuildSnapshot()
    {
      std::string out;
      out.reserve(4096);

      const auto hostname = Dvar::Var("sv_hostname").get<std::string>();
      const auto mapname = Dvar::Var("mapname").get<std::string>();
      const auto gametype = Dvar::Var("g_gametype").get<std::string>();
      const auto maxclients = Dvar::Var("sv_maxclients").get<int>();

      out += "{\"schema\":1,";
      out += "\"name\":";
      AppendJsonString(out, hostname.c_str());
      out += ",\"map\":";
      AppendJsonString(out, mapname.c_str());
      out += ",\"gametype\":";
      AppendJsonString(out, gametype.c_str());
      out += ",\"maxclients\":";
      AppendNumber(out, maxclients);
      out += ",\"clients\":[";

      if (Game::svs_clients != nullptr && Game::svs_clientCount != nullptr)
      {
        const auto slots = *Game::svs_clientCount;
        bool first = true;
        for (int i = 0; i < slots && i < static_cast<int>(Game::MAX_CLIENTS); ++i)
        {
          auto& cl = Game::svs_clients[i];
          if (cl.header.state < Game::CS_CONNECTED || cl.header.state == Game::CS_ZOMBIE)
            continue;
          if (!first)
            out += ',';
          first = false;
          int score = 0;
          int team = -1;
          if (cl.gentity != nullptr && cl.gentity->client != nullptr)
          {
            score = cl.gentity->client->sess.score;
            // IW4x-32: the server's copy of the client state carries the team (clientSession_t
            // .cs, written by the gametype's team changes) - playerState_s has no team field.
            team = cl.gentity->client->sess.cs.team;
          }
          out += "{\"num\":";
          AppendNumber(out, i);
          out += ",\"name\":";
          AppendJsonString(out, cl.name);
          out += ",\"score\":";
          AppendNumber(out, score);
          out += ",\"ping\":";
          AppendNumber(out, cl.ping);
          out += ",\"bot\":";
          out += cl.bIsTestClient ? "true" : "false";
          out += ",\"team\":";
          AppendNumber(out, team);
          out += '}';
        }
      }
      out += "],";

      double avgMs = 0.0, maxMs = 0.0, fps = 0.0;
      unsigned long long frames = 0;
      TakeFrameWindow(avgMs, maxMs, fps, frames);
      out += "\"frame\":{\"avg_ms\":";
      AppendFixed(out, avgMs, 3);
      out += ",\"max_ms\":";
      AppendFixed(out, maxMs, 3);
      out += ",\"fps\":";
      AppendFixed(out, fps, 2);
      out += ",\"frames\":";
      AppendNumber(out, static_cast<long long>(frames));
      out += "},";

      // The script pool (see GSCR_ALLOCS_* above): allocations since this level's GScr reset, and
      // the bank caps as the reset's own arguments state them.
      out += "\"pool\":{\"gscr\":{\"allocs_child0\":";
      AppendNumber(out, *GSCR_ALLOCS_FIRST);
      out += ",\"allocs_second\":";
      AppendNumber(out, *GSCR_ALLOCS_SECOND);
      out += ",\"parent_cap\":36864,\"child_cap\":51201,\"counted\":\"allocations since level GScr reset\"}},";

      out += "\"uptime\":";
      AppendNumber(out, g_StartMs ? static_cast<long long>((GetTickCount64() - g_StartMs) / 1000) : 0);
      out += ",\"build\":";
      AppendJsonString(out, IW4X32_VERSION_STR);
      out += "}";

      if (out.size() > BODY_CAP)
        return; // keep the last good snapshot rather than a truncated one or an unbounded reply

      std::lock_guard lock(g_SnapshotLock);
      g_Snapshot.swap(out);
    }

    // One ask, one source: consume a token, false -> caller answers 429.
    bool AllowAsk(std::uint32_t ip)
    {
      static std::mutex lock;
      struct Bucket
      {
        double tokens;
        std::uint64_t lastMs;
      };
      static std::unordered_map<std::uint32_t, Bucket> buckets;

      std::lock_guard guard(lock);
      const auto now = GetTickCount64();
      if (buckets.size() >= RATE_MAP_MAX)
        buckets.clear(); // sources are cheap to relearn; a table a flood grew cannot grow further
      auto& b = buckets[ip];
      if (b.lastMs == 0)
      {
        b.tokens = RATE_BURST;
        b.lastMs = now;
      }
      b.tokens += static_cast<double>(now - b.lastMs) * (RATE_PER_SECOND / 1000.0);
      b.lastMs = now;
      if (b.tokens > RATE_BURST)
        b.tokens = RATE_BURST;
      if (b.tokens < 1.0)
        return false;
      b.tokens -= 1.0;
      return true;
    }

    void SendAll(SOCKET s, const char* data, int len)
    {
      int sent = 0;
      while (sent < len)
      {
        const auto n = ::send(s, data + sent, len - sent, 0);
        if (n == SOCKET_ERROR || n == 0)
          return;
        sent += n;
      }
    }

    void Reply(SOCKET s, const char* status, const char* contentType, const std::string& body, const char* extraHeader)
    {
      std::string head;
      head += "HTTP/1.1 ";
      head += status;
      head += "\r\nContent-Type: ";
      head += contentType;
      head += "\r\nContent-Length: ";
      char n[24];
      std::snprintf(n, sizeof(n), "%zu", body.size());
      head += n;
      if (extraHeader != nullptr)
      {
        head += "\r\n";
        head += extraHeader;
      }
      head += "\r\nConnection: close\r\n\r\n";
      head += body;
      if (head.size() <= 0x7FFFFFFF)
        SendAll(s, head.data(), static_cast<int>(head.size()));
    }

    // Serve one accepted connection: read the request line + headers (a body is never read),
    // answer, close. Nothing here calls the game.
    void ServeClient(SOCKET client, std::uint32_t peerIp)
    {
      DWORD tv = 3000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
      ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

      char buf[REQUEST_CAP];
      int total = 0;
      bool headersEnd = false;
      // The 2 s deadline is for the WHOLE read (contract: "request"), not per recv: the SO_RCVTIMEO
      // is re-set to the time left before every recv, so no client can spend it again by sending
      // one more byte. A request line that runs out of it or of its dribble budget is dropped
      // without an answer - feeding a silent timeout is not a service worth holding the thread.
      //
      const auto deadline = ::GetTickCount64() + REQUEST_DEADLINE_MS;
      while (total < REQUEST_CAP - 1)
      {
        const auto left = deadline - ::GetTickCount64();
        if (left <= 0)
          break;
        const auto leftMs = static_cast<DWORD>(left < REQUEST_DEADLINE_MS ? left : REQUEST_DEADLINE_MS);
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&leftMs), sizeof(leftMs));
        const auto n = ::recv(client, buf + total, REQUEST_CAP - 1 - total, 0);
        if (n <= 0)
          break;
        total += n;
        buf[total] = '\0';
        if (std::strstr(buf, "\r\n\r\n") != nullptr)
        {
          headersEnd = true;
          break;
        }
      }
      if (total <= 0)
      {
        ::closesocket(client);
        return; // a connection that says nothing gets nothing
      }
      if (!headersEnd)
      {
        if (total >= REQUEST_CAP - 1) // headers alone larger than the cap: not a client we serve
        {
          Reply(client, "400 Bad Request", "text/plain; charset=utf-8", "bad request\n", nullptr);
        }
        // ...and if the read deadline ran out first, the connection is dropped with nothing:
        // a 400 back at a dribbler is a byte at the attacker's chosen rate.
        ::closesocket(client);
        return;
      }

      // "GET /status.json HTTP/1.1" - split the request line by hand.
      std::string request(buf, static_cast<std::size_t>(total));
      const auto lineEnd = request.find("\r\n");
      const auto requestLine = lineEnd == std::string::npos ? request : request.substr(0, lineEnd);
      const auto sp1 = requestLine.find(' ');
      const auto sp2 = sp1 == std::string::npos ? std::string::npos : requestLine.find(' ', sp1 + 1);
      std::string method, path;
      if (sp1 != std::string::npos)
      {
        method = requestLine.substr(0, sp1);
        path = sp2 == std::string::npos ? requestLine.substr(sp1 + 1) : requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
      }
      const auto q = path.find('?');
      if (q != std::string::npos)
        path.erase(q);

      if (method.empty() || path.empty())
      {
        Reply(client, "400 Bad Request", "text/plain; charset=utf-8", "bad request\n", nullptr);
      }
      else if (method != "GET" && method != "HEAD")
      {
        // This server takes no POST and no command of any kind.
        Reply(client, "405 Method Not Allowed", "text/plain; charset=utf-8", "method not allowed\n", "Allow: GET");
      }
      else if (path != StatusApi::ENDPOINT_PATH)
      {
        Reply(client, "404 Not Found", "text/plain; charset=utf-8", "not found\n", nullptr);
      }
      else if (!AllowAsk(peerIp))
      {
        Reply(client, "429 Too Many Requests", "text/plain; charset=utf-8", "rate limited\n", "Retry-After: 1");
      }
      else
      {
        std::string body;
        {
          std::lock_guard lock(g_SnapshotLock);
          body = g_Snapshot;
        }
        if (body.empty())
          Reply(client, "503 Service Unavailable", "text/plain; charset=utf-8", "server not in level yet\n", nullptr);
        else if (method == "HEAD")
          Reply(client, "200 OK", "application/json; charset=utf-8", "", nullptr);
        else
          Reply(client, "200 OK", "application/json; charset=utf-8", body, nullptr);
      }
      ::closesocket(client);
    }

    // One failure: hand back the wait before the next attempt, doubling up to 30 s.
    std::uint64_t BackoffMs()
    {
      const auto gap = g_RetryGapMs.load();
      g_RetryGapMs = gap * 2 > 30000 ? 30000 : gap * 2;
      return gap;
    }

    void ListenerLoop(int port, const std::string& bind, bool announce)
    {
      WSADATA wsa;
      if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
      {
        if (announce)
        {
          Note("IW4x32: sv_statusApi cannot start Winsock - status API stays off");
          g_LastTriedPort = port;
        }
        g_NextRetryMs = GetTickCount64() + BackoffMs();
        g_ActivePort = 0;
        return;
      }

      // The bind address from sv_statusApiBind ("0.0.0.0" = every interface, which is what this
      // listener did before the dvar existed; "127.0.0.1" or a LAN address for a box serving it
      // through a reverse proxy). inet_pton takes ONLY the dotted-quad form - a hostname would
      // resolve wherever DNS says and that is the wrong kind of surprise for a security knob, so
      // anything else fails exactly like a refused bind: one console line, the backoff, shut.
      //
      sockaddr_in addr{};
      const bool bindOk = ::inet_pton(AF_INET, bind.c_str(), &addr.sin_addr) == 1;
      addr.sin_family = AF_INET;
      addr.sin_port = htons(static_cast<u_short>(port));

      if (!bindOk)
      {
        if (announce)
        {
          char msg[192];
          std::snprintf(msg, sizeof(msg), "IW4x32: sv_statusApiBind \"%s\" is not a dotted-quad IPv4 address - status API stays off", bind.c_str());
          Note(msg);
          g_LastTriedPort = port; // this port has had its say
        }
        g_NextRetryMs = GetTickCount64() + BackoffMs();
      }

      auto listenSocket = bindOk ? ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
      if (listenSocket != INVALID_SOCKET)
      {
        BOOL yes = TRUE;
        ::setsockopt(listenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
        if (::bind(listenSocket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
            ::listen(listenSocket, 16) == SOCKET_ERROR)
        {
          if (announce)
          {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "IW4x32: sv_statusApi cannot bind %s:%d - the port is in use or refused; status API stays off", bind.c_str(), port);
            Note(msg);
            g_LastTriedPort = port; // this port has had its say
          }
          g_NextRetryMs = GetTickCount64() + BackoffMs();
          ::closesocket(listenSocket);
          listenSocket = INVALID_SOCKET;
        }
      }
      else if (bindOk)
      {
        if (announce)
        {
          Note("IW4x32: sv_statusApi cannot open a socket - status API stays off");
          g_LastTriedPort = port;
        }
        g_NextRetryMs = GetTickCount64() + BackoffMs();
      }

      if (listenSocket != INVALID_SOCKET)
      {
        g_RetryGapMs = 2000; // bound: the next failure starts a fresh backoff
        if (announce)
        {
          char msg[160];
          std::snprintf(msg, sizeof(msg), "IW4x32: status API listening on %s:%d%s", bind.c_str(), port, StatusApi::ENDPOINT_PATH);
          Note(msg);
        }
        g_LastTriedPort = port; // this port has had its say
      }

      while (g_Running.load() && listenSocket != INVALID_SOCKET)
      {
        fd_set reads;
        FD_ZERO(&reads);
        FD_SET(listenSocket, &reads);
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 200000;
        const auto ready = ::select(0, &reads, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR)
        {
          if (!g_Running.load())
            break;
          continue; // a transient socket error never outlives the 200 ms timeout
        }
        if (ready <= 0)
          continue;
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        auto client = ::accept(listenSocket, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        if (client == INVALID_SOCKET)
          continue;
        ServeClient(client, peer.sin_addr.s_addr);
      }

      if (listenSocket != INVALID_SOCKET)
      {
        ::closesocket(listenSocket);
        char msg[160];
        std::snprintf(msg, sizeof(msg), "IW4x32: status API stopped (:%d - sv_statusApi is off)", port);
        Note(msg);
      }
      WSACleanup();
      g_ActivePort = 0;
    }

    std::thread g_ListenerThread; // always joined before being replaced - a detached listener outliving its dvar is a shutdown crash waiting to happen
    std::string g_AppliedBind; // the bind the listener g_ActivePort was started for (game thread only)

    void StartListener(int port, const std::string& bind)
    {
      g_Running = true;
      g_ActivePort = port;
      g_ListenerThread = std::thread(ListenerLoop, port, bind, port != g_LastTriedPort.load());
    }

    void StopListener()
    {
      g_Running = false;
      if (g_ListenerThread.joinable())
        g_ListenerThread.join();
    }

    // The server frame: keep the listener in step with sv_statusApi, take the frame's time, and
    // rebuild the reply a few times a second while somebody could ask.
    void ServerFrame()
    {
      if (!Game::SV_Loaded())
        return;

      const auto now = GetTickCount64();
      if (g_StartMs == 0)
        g_StartMs = now;
      RecordFrame(now, g_LastFrameMs);
      g_LastFrameMs = now;

      {
        // Say on the game thread what the listener thread could only park.
        std::vector<std::string> notes;
        {
          std::lock_guard lock(g_NotesLock);
          notes.swap(g_Notes);
        }
        for (const auto& line : notes)
          Logger::Print(Game::CON_CHANNEL_SERVER, "{}\n", line);
      }

      const int want = g_Port.get<int>();
      const std::string wantBind = g_Bind.get<std::string>();
      int have = g_ActivePort.load();
      if (want > 0 && have == 0)
      {
        // Off before, or a listener that ended (a refused bind says so and backs off). Reap
        // the dead thread, then start again once the backoff has passed - a port already
        // taken costs one console line per port, not one per frame: enabling this dvar must
        // never be able to stop a match or shout at the operator (the never-block rule).
        if (g_ListenerThread.joinable())
          g_ListenerThread.join();
        if (now >= g_NextRetryMs.load())
        {
          StartListener(want, wantBind);
          g_AppliedBind = wantBind;
          have = want;
        }
      }
      else if (want > 0 && (want != have || wantBind != g_AppliedBind))
      {
        // The port or the bind moved mid-match: stop, then start on the new pair - the bind
        // is as much the listener's address as the port is, and re-binding a live thread is
        // not a thing.
        StopListener();
        StartListener(want, wantBind);
        g_AppliedBind = wantBind;
        have = want;
      }
      else if (want == 0 && have != 0)
      {
        StopListener();
        g_LastTriedPort = 0; // off and back on: the next attempt announces again
        have = 0;
      }

      if (have != 0 && now - g_LastSnapshotMs >= SNAPSHOT_MS)
      {
        g_LastSnapshotMs = now;
        BuildSnapshot();
      }
    }

    // Console mirror for whoever sits at the server: the same bytes a bot gets, on one line.
    void AddCommand()
    {
      Command::AddSV("status_json", [](const Command::Params*)
      {
        std::string body;
        {
          std::lock_guard lock(g_SnapshotLock);
          body = g_Snapshot;
        }
        Logger::Print(Game::CON_CHANNEL_SERVER, "STATUS_JSON;{}\n", body.empty() ? "{}" : body);
      });
    }
  }

  const char* const StatusApi::CVAR_SPEC = SPEC_ROW;
  const char* const StatusApi::ENDPOINT_PATH = "/status.json";
  Dvar::Var StatusApi::Port;

  StatusApi::StatusApi()
  {
    if (!Dedicated::IsEnabled())
      return; // a client opens no status port, ever

    Events::OnDvarInit([]
    {
      // The dvar's range IS the row the check reads - one place writes these numbers. Registered
      // at dvar init, not at DLL load: a dvar registered before the CRT's dvar list exists
      // deadlocks the x64 start (measured 2026-12-03, Upscale's comment).
      Port = Dvar::Register<int>("sv_statusApi", 0, 0, 65535, Game::DVAR_NONE,
                                 "TCP port serving read-only GET /status.json (0 = off)");
      g_Port = Port;
      // Where to listen, not whether to: the port dvar stays the one switch ("never block a
      // start" applies to the listener too, so a bind nobody parses is a line + backoff, not a
      // fallback to every interface - an operator who typed 127.0.0.x and mistyped it must not
      // end up exposed). Default "0.0.0.0" = exactly the behaviour before this dvar.
      g_Bind = Dvar::Register<const char*>("sv_statusApiBind", "0.0.0.0", Game::DVAR_NONE,
                              "IPv4 address the status API binds (0.0.0.0 = all, 127.0.0.1 = local only)");
    });

    // Everything else waits for the first SERVER frame: the dvar exists by then (OnDvarInit), the
    // level exists (SV_Loaded), and until somebody sets the port this costs one dvar read a frame.
    Scheduler::Loop(ServerFrame, Scheduler::Pipeline::SERVER);
    // IW4x-32: a server command registered at DLL load is "illegal in pregame": Command::AddSV pops a
    // MessageBoxA nobody can click on a dedicated server, and the start hangs with no console (2026-12-19).
    Events::OnSVInit(AddCommand);
    // The port the listener should be on is decided once per SERVER frame in ServerFrame:
    // the thread that ends is reaped there, and the backoff decides when the next starts.
  }
}
