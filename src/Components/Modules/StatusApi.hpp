#pragma once

namespace Components
{
  // IW4x-32: sv_statusApi - the live server status as JSON over HTTP, for the website and Discord bots.
  //
  // One dvar, one port, one endpoint: `sv_statusApi <port>` on a dedicated server answers
  // GET /status.json with players, scores, map, mode, the server's frame time and the script pool's
  // counters, and nothing else. Off by default: with the dvar at 0 no socket exists at all, so a
  // server nobody configured answers nothing, exactly as before this module existed.
  //
  // Read-only by construction (the task's rule): the reply is a snapshot string the server frame
  // loop builds; the HTTP thread never touches engine memory and answers no command of any kind -
  // no set, no map, no rcon. Per-source token-bucket rate limiting keeps a bot army off the frame
  // loop's cost.
  //
  // The names, paths and numbers of this contract live in ONE document, iw4x32/reference/status_api.json;
  // iw4x32/tools/check_status_api.py reads that document and proves the built DLL and a live
  // dedicated server agree with it.
  class StatusApi : public Component
  {
  public:
    StatusApi();

    // The dvar row, in SceneUpscale's "min max default" shape: the bytes check_status_api.py looks for
    // in the built DLL, and the range the dvar is registered with.
    static const char* const CVAR_SPEC;
    // The one path that answers (contract: status_api.json "endpoint").
    static const char* const ENDPOINT_PATH;

    static Dvar::Var Port;
  };
}
