#pragma once

#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: the crash reporter, read back. Upstream's crash reporting (PR-406) is three
  // binaries, a database folder and a list of files, and every one of those can be missing
  // without anyone ever seeing a word about it: a build that carries no DSN runs none of it,
  // the out-of-process daemon has to sit next to the DLL, the reporter that asks the player
  // before anything leaves their machine is a separate install, and a file the report would
  // carry is only there once the reporter has had a chance to copy it. Each of those says so
  // exactly once, on a console line that is scrolled away by the time someone asks. This
  // answers the question they all leave behind - "would a crash of this build get to us at
  // all, and what would it carry" - out of the state the reporter is in right now.
  //
  // Read-only. It asks the reporter for its configuration and the filesystem for its files and
  // changes nothing: no hook, no switch that alters what is reported, nothing on the wire, so
  // it reads the same whether the server underneath it is ours or a native one.
  //
  class CrashStat : public Component
  {
  public:
    CrashStat();

  private:
    static void RegisterDvars();

    // The command. The walk of the reporter's database folder is the long form and only that
    // one part costs anything, so it is what the dvar switches on.
    //
    static void Print();
    static void PrintFiles(const std::filesystem::path& database);

    static Dvar::Var IW4x32CrashStatFiles;
  };
}
