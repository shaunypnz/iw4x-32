// IW4x-32: the build, read back. See BuildStat.hpp.

#include "BuildStat.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

#include <version.hpp>

// Every one of these is already on the client's include path through its target's export
// (see upstream/premake/), and every one but curses.h is included by a module of the client
// already too (Download.cpp, ServerList.cpp, Sentry/Types.hpp, Utils/Compression.cpp).
//
#include <google/protobuf/stubs/common.h>
#include <mongoose.h>
#include <rapidjson/rapidjson.h>
#include <sentry.h>
#include <upstream/sqlite3.h>
#include <zlib.h>

// curses.h last, and with the same guard Console.cpp needs: it defines a handful of short
// names (OK, ERROR, timeout) that a C++ header of the ones above could have plans of its
// own about, and Console.cpp - the only other source of the client that takes it - sits
// after everything else as well.
//
#ifdef MOUSE_MOVED
  #undef MOUSE_MOVED
#endif

#include <curses.h>

namespace Components
{
  namespace
  {
    // 3020003 the way someone reads it: 3.20.3.
    //
    std::string DotVersion(const unsigned long version)
    {
      return std::format("{}.{}.{}", version / 1000000UL, version / 1000UL % 1000UL, version % 1000UL);
    }

    // A library whose own code carries its version: what the header this build compiled
    // against says, and what the code that ended up linked answers when asked. The agreeing
    // line is the boring one, and it is still the line worth having: headers, objects and
    // checkout are one tree.
    //
    void PrintChecked(const char* name, const std::string& header, const std::string& library)
    {
      if (header == library)
      {
        Logger::Print("buildstat:   {:<10} {} - the library agrees\n", name, header);
        return;
      }

      // The reason this command exists. Two answers mean the build mixed two trees: an
      // object left over from before a sync, or a submodule that moved while the project
      // files listing its sources did not (build_iw4x_fork.sh carries a stamp against
      // exactly that, and a stamp is only as good as the last build that obeyed it).
      //
      Logger::Warning(Game::CON_CHANNEL_SYSTEM,
                      "buildstat:   {} - compiled against {}, but the code linked in answers {}\n",
                      name, header, library);
    }

    // What PDCurses reports about itself, which is the check its own header recommends: the
    // structure is there "in case it doesn't match the header".
    //
    std::string CursesVersion()
    {
      PDC_VERSION version;
      PDC_get_version(&version);

      return std::format("{}.{} (build {})", version.major, version.minor, version.build);
    }
  }

  Dvar::Var BuildStat::IW4x32BuildStatAll;

  void BuildStat::RegisterDvars()
  {
    // One switch and it is off: the summary answers "which build is this" on its own, and
    // the extra lines are for whoever wants the whole third-party set, blind spots named.
    // It changes what is printed and nothing else.
    //
    IW4x32BuildStatAll = Dvar::Register<bool>("iw4x32_buildstat_all", false, Game::DVAR_NONE,
                                              "The buildstat command also names the third-party libraries that carry no version to read");
  }

  void BuildStat::Print()
  {
    // The stamp, read out of this running binary rather than off a file: the header it came
    // from sits on the build machine and never travels with the DLL, which is why the only
    // honest answer to "what build is this" is the value the compiler baked. Our builds get
    // it from a tool instead of from premake (no git inside the Wine prefix, see
    // --no-buildinfo), and a tool that reads the wrong repository once stamped a fork DLL
    // with the revision of the tree it had been staged into.
    //
    // IW4x-32: name the matching IW4x release in one literal, not a runtime argument - the player
    // kit reads an "IW4x rNNNN" string from the dll's own bytes, and our fork's name alone
    // ("IW4x-32 rNNNN-B") does not say which release the dll was built for.
    Logger::Print("buildstat: this is IW4x " REVISION_STR " (" IW4X32_VERSION_STR ") on branch {}\n", GIT_BRANCH);

#ifdef EXPERIMENTAL_BUILD
    Logger::Print("buildstat:   an experimental build (premake stamped the develop branch)\n");
#endif

    // Debug is not only a slower DLL: it keeps RTTI, which a release build drops (see the
    // Release filter of premake5.lua), so the two do not agree about everything.
    //
#ifdef NDEBUG
    Logger::Print("buildstat:   release configuration\n");
#else
    Logger::Print("buildstat:   debug configuration - RTTI is in this one\n");
#endif

    // The slot count belongs to the build rather than to a server: the entity layout is
    // the player count, so a client built for another count leaves this server.
    //
    Logger::Print("buildstat:   built for {} players\n", Game::MAX_CLIENTS);

    // Crash reporting is compiled out without a DSN, so a build that reports to nobody and
    // a build whose reporter failed to start look alike from the outside; crashstat is the
    // command that tells those two apart, this line only says whether there is a DSN at all.
    //
#ifdef IW4X_SENTRY_DSN
    Logger::Print("buildstat:   a DSN is compiled in (crashstat says whether reporting runs)\n");
#else
    Logger::Print("buildstat:   no DSN compiled in, so no crash of this build is reported to anyone\n");
#endif

    // A --profile build links Tracy and takes zones at run time. Someone who ended up with
    // one of those by accident should be able to see it without asking how it was built.
    //
#ifdef TRACY_ENABLE
    Logger::Print("buildstat:   a profiler build (--profile, Tracy is linked in)\n");
#else
    Logger::Print("buildstat:   not a profiler build\n");
#endif

    // The libraries this build was compiled against. Every one that states its version in
    // its own code is asked at run time and compared, so these lines are a measurement and
    // not a restatement of the headers.
    //
    Logger::Print("buildstat: third-party libraries, as this build was compiled against them:\n");

    PrintChecked("zlib", ZLIB_VERSION, zlibVersion());
    PrintChecked("sqlite", SQLITE_VERSION, sqlite3_libversion());
    PrintChecked("pdcurses", std::format("{}.{} (build {})", PDC_VER_MAJOR, PDC_VER_MINOR, PDC_BUILD), CursesVersion());

    Logger::Print("buildstat:   {:<10} {} - nothing to ask it\n", "protobuf", DotVersion(GOOGLE_PROTOBUF_VERSION));
    Logger::Print("buildstat:   {:<10} {} - nothing to ask it\n", "mongoose", MG_VERSION);
    Logger::Print("buildstat:   {:<10} {} - nothing to ask it\n",
                  "rapidjson",
                  std::format("{}.{}.{}", RAPIDJSON_MAJOR_VERSION, RAPIDJSON_MINOR_VERSION, RAPIDJSON_PATCH_VERSION));
    Logger::Print("buildstat:   {:<10} {} - nothing to ask it\n", "sentry", SENTRY_SDK_VERSION);

    if (!IW4x32BuildStatAll.get<bool>())
    {
      Logger::Print("buildstat: iw4x32_buildstat_all names the libraries of this build that carry no version to read\n");
      return;
    }

    // The rest of the set the client imports (the libraries list of premake5.lua), each with
    // the reason it has nothing to print. All of them are in the build - which is the part
    // of "what was this DLL linked with" the lines above cannot say.
    //
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "companion",
                  "protocol headers only, and what they describe is a protocol number, not a release");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "discord-rpc",
                  "its headers name no version at all");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "dxsdk",
                  "DirectX SDK headers taken from the submodule; d3d9.h states no version");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "fonts",
                  "Terminus 4.49.1, embedded as a header: the version is in the file's name");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "gsl",
                  "header-only, and microsoft/GSL defines no version macro");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "json",
                  "nothing of the client includes it, so there is no version of it in this build");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "libtomcrypt",
                  "no version macro anywhere in its headers - the crypto library is a blind spot");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "libtommath",
                  "no version macro either (LibTomCrypt's math provider here)");
    Logger::Print("buildstat:   {:<10} no version to read: {}\n", "oat",
                  "OpenAssetTools states no version; what it does is versioned by the asset format");
    Logger::Print("buildstat:   {:<10} {}\n", "tracy",
#ifdef TRACY_ENABLE
                  "linked in, but it states no version of its own either"
#else
                  "not compiled in (a --profile build would say so above)"
#endif
    );
  }

  BuildStat::BuildStat()
  {
    // A dvar made at load time hangs the x64 game on the CopyString allocator the engine has
    // not initialised yet, so it lands on OnDvarInit (the same note as in CrashStat).
    //
    Events::OnDvarInit(RegisterDvars);

    // The command is the feature: nothing here runs until someone types it, so there is no
    // per-frame cost, nothing to keep fresh, and nothing to switch off by default.
    //
    Command::Add("buildstat", Print);
  }
}
