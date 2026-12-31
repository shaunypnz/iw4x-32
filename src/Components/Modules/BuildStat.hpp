#pragma once

#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: the build, read back. Upstream's PR-434 put every third-party library into
  // one description (upstream/premake/*.lua, read by premake/target.lua), so the client's
  // build is now "these libraries, each with these exports" - and nothing at run time says
  // what that resolved to. Two failures come with that and no way to see them: the build
  // stamp, because a build that cannot run git - which is every build of ours under Wine,
  // see --no-buildinfo - gets version.hpp from something other than premake, and ours has
  // twice stamped itself with the revision of the repository it was staged into rather than
  // the one it came from; and a stale dependency, where the header the build compiled
  // against and the code that ended up linked are not the same checkout. This prints what
  // this DLL was compiled as - revision, branch, configuration, slots - and one line per
  // third-party library it carries, asking the libraries that state their version in their
  // own code whether they agree with the header that was compiled against.
  //
  // Read-only, and read from our own binary: nothing here is asked of a server, nothing
  // about any other player is printed, and the protocol, the connect string, the userinfo
  // and the checked files are untouched, so a client that runs it talks to a native server
  // exactly as one that never heard of it.
  //
  class BuildStat : public Component
  {
  public:
    BuildStat();

  private:
    static void RegisterDvars();

    // The command. The versions that cost a call into the library are part of the answer;
    // the dvar only adds the libraries that have nothing to print, so the whole set the
    // build describes is on screen when someone wants the whole set.
    //
    static void Print();

    static Dvar::Var IW4x32BuildStatAll;
  };
}
