// IW4x-32: the crash reporter, read back. See CrashStat.hpp.

#include "CrashStat.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Sentry.hpp"

#include "../../Sentry/Attachment.hpp"

namespace Components
{
  namespace
  {
    // What a dump is made of, in words. The mode is one of three switches a player can pick on
    // the command line (-sentryfull, -sentrystack), and the line has to be readable without the
    // SDK's header open.
    //
    const char* MinidumpName(const sentry_minidump_mode_t mode)
    {
      switch (mode)
      {
        case SENTRY_MINIDUMP_MODE_STACK_ONLY: return "the stacks";
        case SENTRY_MINIDUMP_MODE_SMART: return "the stacks and what they point at";
        case SENTRY_MINIDUMP_MODE_FULL: return "all of memory";
      }

      return "an unknown amount of memory";
    }

    // Bytes the way someone reads them off a console.
    //
    std::string Size(const std::uint64_t bytes)
    {
      if (bytes < 1024)
      {
        return std::format("{} B", bytes);
      }

      if (bytes < 1024 * 1024)
      {
        return std::format("{:.1f} KiB", static_cast<double> (bytes) / 1024.0);
      }

      return std::format("{:.1f} MiB", static_cast<double> (bytes) / (1024.0 * 1024.0));
    }

    struct Probe
    {
      bool present;
      std::uint64_t bytes;
      std::string written; // "12 s ago", empty when the file carries no usable time
    };

    // Does this file exist, how big is it, when was it last written. Every answer here is one
    // the reporter itself would have given on a console line once, at start-up, and nobody read.
    //
    Probe ProbeFile(const std::filesystem::path& path)
    {
      std::error_code ec;
      const auto status = std::filesystem::status(path, ec);

      if (ec || !std::filesystem::is_regular_file(status))
      {
        return {false, 0, {}};
      }

      std::string written;

      // The modification time is on the filesystem's clock, which need not agree with the one
      // we run on. Shift the moment across instead of assuming they do.
      //
      std::error_code tec;
      const auto when = std::filesystem::last_write_time(path, tec);

      if (!tec)
      {
        const auto system = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            when - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());

        const auto ago = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now() - system).count();

        // A file written in the future (a clock that just moved) is not "0 s ago" many times
        // over; say what it is instead.
        //
        if (ago < 0)
        {
          written = "just now";
        }
        else if (ago < 60)
        {
          written = std::format("{} s ago", ago);
        }
        else if (ago < 3600)
        {
          written = std::format("{} min ago", ago / 60);
        }
        else if (ago < 86400)
        {
          written = std::format("{} h ago", ago / 3600);
        }
        else
        {
          written = std::format("{} d ago", ago / 86400);
        }
      }

      // A file_status carries no size (C++17 took file_status::size out), so the number comes
      // from the path itself; a size we could not read stays 0 rather than inventing one.
      //
      const auto known = std::filesystem::file_size(path, ec);

      return {true, ec ? 0ULL : static_cast<std::uint64_t>(known), written};
    }

    // One line per file a report carries: the name a player would recognise, then whether it is
    // there at all, and what is in it.
    //
    void PrintFile(const char* label, const std::filesystem::path& path, const bool listPath)
    {
      const auto probe = ProbeFile(path);

      if (!probe.present)
      {
        Logger::Print("crashstat:   {} - nothing there yet{}\n", label,
                      listPath ? std::format(" ({})", path.string()) : std::string());
        return;
      }

      Logger::Print("crashstat:   {} - {}{}\n", label, Size(probe.bytes),
                    probe.written.empty() ? std::string() : std::format(", {}", probe.written));

      if (listPath)
      {
        Logger::Print("crashstat:     {}\n", path.string());
      }
    }

    // The whole carry list: the files of the game folder taken as they are, the copies of the
    // files we follow, and the ones we write ourselves. All three live in one folder next to the
    // game, and a report that turns up without them is what this makes visible.
    //
    void PrintCarried(const ::Sentry::options& options, const bool listPath)
    {
      auto missing = 0;
      auto total = 0;

      auto carry = [&missing, &total, listPath](const char* name, const std::filesystem::path& folder)
      {
        const std::filesystem::path path(::Sentry::prepared_path(folder, name));

        ++total;

        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
        {
          ++missing;
        }

        PrintFile(name, path, listPath);
      };

      for (const auto& a: ::Sentry::attachments())
      {
        carry(a.relative_path, options.database);
      }

      for (const auto& s: ::Sentry::snapshots())
      {
        carry(s.name, options.database);
      }

      for (const auto& g: ::Sentry::generated_attachments())
      {
        carry(g.name, options.database);
      }

      Logger::Print("crashstat: a report carries {} file(s){}\n", total,
                    missing == 0
                      ? std::string()
                      : std::format(", {} of them nothing yet", missing));
    }
  }

  Dvar::Var CrashStat::IW4x32CrashStatFiles;

  void CrashStat::RegisterDvars()
  {
    // One switch, and it is off: the summary answers "will my crash get anywhere" on its own,
    // and nobody gets a directory walk of the reporter's folder they did not ask for. It changes
    // what is printed and nothing else - no file is created, refreshed or sent by this.
    //
    IW4x32CrashStatFiles = Dvar::Register<bool>("iw4x32_crashstat_files", false, Game::DVAR_NONE,
                                                "The crashstat command also names every file and lists what is in the reporter's folder");
  }

  void CrashStat::PrintFiles(const std::filesystem::path& database)
  {
    std::error_code ec;

    if (!std::filesystem::is_directory(database, ec))
    {
      Logger::Print("crashstat: {} is not there - nothing has been kept for a report\n", database.string());
      return;
    }

    // The folder holds what the reporter keeps between runs: the copies it attaches, and
    // anything a crash left behind. Cap the listing so a folder full of dumps from a long
    // session does not scroll the console away; the count and the total say what was hidden.
    //
    constexpr std::size_t LIST_LIMIT = 32;

    std::size_t files = 0;
    std::uint64_t bytes = 0;
    std::size_t shown = 0;

    // A directory_iterator has no begin()/end() - it is walked by incrementing it until it
    // equals the end iterator, and the error a failing read leaves in ec is what stops the
    // walk (the same shape as ZoneConvert's walk of a conversion folder).
    //
    std::filesystem::directory_iterator entry(database, ec), end;

    if (ec)
    {
      Logger::Warning(Game::CON_CHANNEL_SYSTEM, "crashstat: {} could not be read: {}\n", database.string(), ec.message());
      return;
    }

    for (; !ec && entry != end; entry.increment(ec))
    {
      std::error_code sec;

      if (!entry->is_regular_file(sec) || sec)
      {
        continue;
      }

      ++files;

      const std::uint64_t size = static_cast<std::uint64_t>(entry->file_size(sec));

      if (!sec)
      {
        bytes += size;
      }

      if (shown++ < LIST_LIMIT)
      {
        Logger::Print("crashstat:   {} - {}\n", entry->path().filename().string(),
                      sec ? std::string("size unknown") : Size(size));
      }
    }

    if (ec)
    {
      Logger::Warning(Game::CON_CHANNEL_SYSTEM, "crashstat: reading {} stopped: {}\n", database.string(), ec.message());
    }

    Logger::Print("crashstat: {} holds {} file(s), {}\n", database.string(), files, Size(bytes));

    if (files > LIST_LIMIT)
    {
      Logger::Print("crashstat:   {} more named by looking in that folder\n", files - LIST_LIMIT);
    }
  }

  void CrashStat::Print()
  {
    const auto* runtime = Sentry::Runtime();

    if (runtime == nullptr)
    {
      Logger::Print("crashstat: the reporter never read its configuration, so nothing is reported and nothing is kept\n");
      return;
    }

    const ::Sentry::options& options = runtime->configuration();
    const auto listFiles(IW4x32CrashStatFiles.get<bool>());

    // The one line that matters, first. Note that the DSN itself is never printed: it names the
    // project reports go to, and the console log we attach to a report would then carry the
    // address that report is sent to.
    //
    if (!options.configured())
    {
      Logger::Print("crashstat: reporting is off - this build carries no DSN, so no crash of it will ever reach anyone\n");
      Logger::Print("crashstat:   a build gets one from sentry.bash (see sentry.bash.example) or --sentry-dsn\n");
    }
    else if (!runtime->started())
    {
      Logger::Print("crashstat: reporting is off - a DSN is compiled in but the reporter did not start\n");
      Logger::Print("crashstat:   run with -sentrydebug to hear what it said while it started\n");
    }
    else
    {
      Logger::Print("crashstat: reporting is on\n");
    }

    // What a report says it is. Sentry sorts crashes by these three, so they are what to check
    // when one turns up under a build that cannot be the one that crashed.
    //
    Logger::Print("crashstat: a report says it is {} in the {} environment, {} build\n",
                  options.release, options.environment, options.dist);

    // The two out-of-process halves. A missing daemon only bites for a crash that ends the
    // process, and a missing reporter only bites for consent - so both are named apart.
    //
    const auto daemon = ProbeFile(options.daemon);

    Logger::Print("crashstat: daemon {} - {}\n", options.daemon.string(),
                  daemon.present
                    ? std::format("{}, {}", Size(daemon.bytes),
                                  daemon.written.empty() ? "no time on it" : daemon.written)
                    : std::string("nothing there: a crash that ends the game would go unreported"));

    const auto reporter = ProbeFile(options.reporter);

    Logger::Print("crashstat: reporter {} - {}\n", options.reporter.string(),
                  reporter.present
                    ? std::format("{}, {}", Size(reporter.bytes),
                                  reporter.written.empty() ? "no time on it" : reporter.written)
                    : std::string("nothing there: this is the half that asks the player before anything is sent"));

    Logger::Print("crashstat: a dump carries {}{}\n", MinidumpName(options.minidump),
                  options.minidump_flags ? std::format(", and the data segments too, so the game's own globals are in it")
                                         : std::string());

    PrintCarried(options, listFiles);

    if (!options.configured() || !runtime->started())
    {
      Logger::Print("crashstat: while reporting is off nothing is refreshed, so what is above is whatever a build that did report left behind\n");
    }

    if (listFiles)
    {
      PrintFiles(options.database);
    }
  }

  CrashStat::CrashStat()
  {
    // A dvar made at load time hangs the x64 game on the CopyString allocator the engine has not
    // initialised yet, so it lands on OnDvarInit (the same note as in ModelStat).
    //
    Events::OnDvarInit(RegisterDvars);

    // The command is the feature: nothing here runs until someone types it, so there is no
    // per-frame cost, nothing to keep fresh, and nothing to switch off by default.
    //
    Command::Add("crashstat", Print);
  }
}
