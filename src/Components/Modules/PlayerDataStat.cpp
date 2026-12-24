// IW4x-32: our own player data, read back. See PlayerDataStat.hpp.

#include "PlayerDataStat.hpp"

#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Stats.hpp"

#include <chrono>

namespace Components
{
  namespace
  {
    // One local controller's stats block: the player data at 4 (0x1ffc of it), whether we have it
    // at 0x2000, whether it changed since we last wrote it at 0x2001. The same block our own
    // setPlayerData command writes, and the one the menu script writes through the game's helper
    // at 0x1401f78f0, which hands it out with this stride per controller and refuses when that
    // first byte is 0.
    //
    constexpr std::uintptr_t LiveStorageStats = 0x141BD8BC0;
    constexpr std::uintptr_t ControllerStride = 0x4010;
    constexpr std::size_t PlayerDataSize = 0x1FFC;

    // The cgame connection state - the same global Stats::SendStats reads, and the one the menu
    // script's gate compared against before PR-441 took the check out (its predicate at
    // 0x1401f8770 is nothing but "state < CA_CONNECTING").
    //
    constexpr std::uintptr_t ConnectionState = 0x1406CCB78;

    // A field's text stops here however long the schema says it is: a card title is a few
    // characters and the console is not a hex editor.
    //
    constexpr std::size_t TextCap = 64;

    // Fields per printed run, for the same reason; the top level of playerdata.def fits well
    // inside it, and the line says what was not printed rather than lying by omission.
    //
    constexpr int FieldCap = 200;

    std::uint8_t* ControllerStats(const int controller)
    {
      return reinterpret_cast<std::uint8_t*> (LiveStorageStats)
          + static_cast<std::uintptr_t> (controller) * ControllerStride;
    }

    const char* StateName(const int state)
    {
      switch (state)
      {
        case Game::CA_DISCONNECTED: return "CA_DISCONNECTED";
        case Game::CA_CINEMATIC: return "CA_CINEMATIC";
        case Game::CA_LOGO: return "CA_LOGO";
        case Game::CA_CONNECTING: return "CA_CONNECTING";
        case Game::CA_CHALLENGING: return "CA_CHALLENGING";
        case Game::CA_CONNECTED: return "CA_CONNECTED";
        case Game::CA_SENDINGSTATS: return "CA_SENDINGSTATS";
        case Game::CA_LOADING: return "CA_LOADING";
        case Game::CA_PRIMED: return "CA_PRIMED";
        case Game::CA_ACTIVE: return "CA_ACTIVE";
      }

      return "a state we do not know";
    }

    const char* TypeName(const Game::StructuredDataType& type)
    {
      switch (type.type)
      {
        case Game::DATA_INT: return "int";
        case Game::DATA_BYTE: return "byte";
        case Game::DATA_BOOL: return "bool";
        case Game::DATA_STRING: return "string";
        case Game::DATA_ENUM: return "enum";
        case Game::DATA_STRUCT: return "struct";
        case Game::DATA_INDEXED_ARRAY: return "array";
        case Game::DATA_ENUM_ARRAY: return "enum array";
        case Game::DATA_FLOAT: return "float";
        case Game::DATA_SHORT: return "short";
      }

      return "unknown";
    }

    // Text the way it goes to a console: the game's own end of string, and a dot for anything
    // that would only mess up the line.
    //
    std::string Text(const std::uint8_t* bytes, const std::size_t length)
    {
      std::string out;

      for (std::size_t i (0); i < length && out.size () < TextCap; ++i)
      {
        const auto c (bytes[i]);

        if (c == '\0')
          break;

        out += c < 0x20 || c > 0x7E ? '.' : static_cast<char> (c);
      }

      return out;
    }

    std::string Hex(const std::uint8_t* bytes, const std::size_t count)
    {
      std::string out;

      for (std::size_t i (0); i < count; ++i)
      {
        if (i)
          out += ' ';

        out += std::format ("{:02X}", bytes[i]);
      }

      return out;
    }

    std::uint32_t Load32 (const std::uint8_t* bytes)
    {
      std::uint32_t value (0);
      std::memcpy (&value, bytes, sizeof (value));
      return value;
    }

    // What one field holds, in words. The widths come off the game's own setters, which is what
    // the setPlayerData menu script runs through: short writes two bytes (0x1402809F0), int four
    // (0x1402806C0 - it drops to one byte when the schema flags the field narrow, so the bytes go
    // on the line next to the number and a narrow field still reads), float four (0x140280460),
    // string the length the schema declares (0x140280B70).
    //
    // A bool is the exception: the game's setter writes one bit of one byte out of a bit offset
    // (0x1402802C0), and we cannot tell from the def alone whether a property's own offset is
    // that bit offset or the byte it lives in. So a bool prints the byte at its offset and, if
    // that is a bit offset, the bit - both, rather than a guess.
    //
    // A struct, an enum or an array is not read at all: their layout belongs to the schema, not
    // to us, and the line says what it is and where it starts.
    //
    std::string Value (const Game::StructuredDataType& type, const std::uint8_t* data, const unsigned int offset)
    {
      switch (type.type)
      {
        case Game::DATA_BOOL:
        {
          std::string out;

          if (offset < PlayerDataSize)
            out = std::format ("byte {:#04X} bit {} = {}", offset, offset % 8, (data[offset] >> (offset % 8)) & 1);

          if (offset / 8 < PlayerDataSize)
            out += std::format ("{} byte {:#04X} = {:02X}", out.empty () ? "" : ", or read as a byte:", offset / 8, data[offset / 8]);

          return out.empty () ? "out of range" : out;
        }

        case Game::DATA_BYTE:
        {
          if (offset >= PlayerDataSize)
            return "out of range";

          return std::format ("{}", data[offset]);
        }

        case Game::DATA_SHORT:
        {
          if (offset + 2 > PlayerDataSize)
            return "out of range";

          std::int16_t value (0);
          std::memcpy (&value, data + offset, sizeof (value));
          return std::format ("{} ({})", value, Hex (data + offset, 2));
        }

        case Game::DATA_INT:
        {
          if (offset + 4 > PlayerDataSize)
            return "out of range";

          return std::format ("{} ({})", static_cast<std::int32_t> (Load32 (data + offset)), Hex (data + offset, 4));
        }

        case Game::DATA_FLOAT:
        {
          if (offset + 4 > PlayerDataSize)
            return "out of range";

          float value (0.0f);
          std::memcpy (&value, data + offset, sizeof (value));
          return std::format ("{} ({})", value, Hex (data + offset, 4));
        }

        case Game::DATA_STRING:
        {
          const auto length (type.u.stringDataLength);

          if (offset >= PlayerDataSize || length > PlayerDataSize - offset)
            return "out of range";

          const auto text (Text (data + offset, length));

          return text.empty () ? "empty" : '"' + text + '"';
        }

        case Game::DATA_ENUM:
          return std::format ("enum {}", type.u.enumIndex);

        case Game::DATA_STRUCT:
          return std::format ("struct {}", type.u.structIndex);

        case Game::DATA_INDEXED_ARRAY:
          return std::format ("indexed array {}", type.u.indexedArrayIndex);

        case Game::DATA_ENUM_ARRAY:
          return std::format ("enumed array {}", type.u.enumedArrayIndex);
      }

      return {};
    }
  }

  Dvar::Var PlayerDataStat::IW4x32PlayerDataFields;

  void PlayerDataStat::RegisterDvars()
  {
    IW4x32PlayerDataFields = Dvar::Register<bool> ("iw4x32_playerdata_fields", false, Game::DVAR_NONE,
                                                   "playerdatastat also prints every top-level field of player data by name, with its value");
  }

  void PlayerDataStat::PrintFields (const std::uint8_t* data)
  {
    auto* def (Game::StructuredDataDef_GetAsset ("mp/playerdata.def", static_cast<std::uint32_t> (PlayerDataSize)));

    if (def == nullptr)
    {
      Logger::Print ("playerdatastat:   the schema (mp/playerdata.def) is not loaded - no fields to name\n");
      return;
    }

    if (def->rootType.type != Game::DATA_STRUCT || def->rootType.u.structIndex < 0
        || def->rootType.u.structIndex >= def->structCount)
    {
      Logger::Print ("playerdatastat:   the schema's root is not a struct we can walk ({} at {} of {})\n",
                     TypeName (def->rootType), def->rootType.u.structIndex, def->structCount);
      return;
    }

    const auto& root (def->structs[def->rootType.u.structIndex]);

    Logger::Print ("playerdatastat:   schema says version {}, format checksum {:08X}, {} bytes, root struct {} of {} with {} field(s)\n",
                   def->version, def->formatChecksum, def->size, def->rootType.u.structIndex, def->structCount, root.propertyCount);

    for (auto i (0); i < root.propertyCount; ++i)
    {
      if (i >= FieldCap)
      {
        Logger::Print ("playerdatastat:   {} field(s) more not printed\n", root.propertyCount - i);
        break;
      }

      const auto& property (root.properties[i]);

      Logger::Print ("playerdatastat:   {:<28} {:<10} @0x{:04X}  {}\n",
                     property.name ? property.name : "(unnamed)",
                     TypeName (property.type),
                     property.offset,
                     Value (property.type, data, property.offset));
    }
  }

  void PlayerDataStat::Print()
  {
    constexpr auto controller (0);
    const auto* stats (ControllerStats (controller));
    const auto state (*reinterpret_cast<const std::uint32_t*> (ConnectionState));

    // The gate PR-441 removed: the menu script asked the game this and dropped the write when it
    // said no. We force its answer, so the line says what the game would have said, not what we
    // now do with it.
    //
    const auto gate (state < Game::CA_CONNECTING);

    if (!stats[0x2000])
    {
      // Not an error: the write path needs the same byte, so a menu that sets player data right
      // now would do nothing at all, with or without that PR. The stats arrive after the connect.
      //
      Logger::Print ("playerdatastat: controller {} has no stats yet - a setPlayerData would be dropped (state {})\n",
                     controller, StateName (state));
      return;
    }

    Logger::Print ("playerdatastat: controller {}: player data at +4 is {} bytes, state {} - the game's own menu-script gate says {}\n",
                   controller, PlayerDataSize, StateName (state), gate ? "yes, write it" : "no, drop it (PR-441 makes us write anyway)");

    Logger::Print ("playerdatastat:   changed since it was last written: {}\n", stats[0x2001] ? "yes" : "no");

    char filename[32]{};
    Stats::SprintfLiveStorageFilename (filename, sizeof (filename));

    const std::filesystem::path file (std::string ((*Game::fs_basepath)->current.string) + "\\players\\" + filename);

    std::error_code ec;
    const auto present (std::filesystem::exists (file, ec));

    if (!present)
    {
      Logger::Print ("playerdatastat:   profile {} - not written yet{}\n", filename,
                     ec ? ", and the filesystem would not answer: " + ec.message () : "");
    }
    else
    {
      const auto bytes (std::filesystem::file_size (file, ec));
      const auto sizeText (ec ? std::string ("unreadable (") + ec.message () + ")" : std::to_string (bytes));

      // When it was last written, as an age against the file's own clock: the question this line
      // answers is "did the write land just now", and an age says that without a timezone, a
      // locale, or a call the engine has to have set up first.
      //
      std::error_code timeError;
      const auto written (std::filesystem::last_write_time (file, timeError));
      std::string ageText;

      if (!timeError)
      {
        const auto seconds (std::chrono::duration_cast<std::chrono::seconds> (
            std::filesystem::file_time_type::clock::now () - written).count ());
        ageText = ", written " + std::to_string (seconds) + " s ago";
      }

      Logger::Print ("playerdatastat:   profile {} - {} bytes{}\n", filename, sizeText, ageText);
    }

    if (IW4x32PlayerDataFields.get<bool> ())
      PrintFields (stats + 4);
    else
      Logger::Print ("playerdatastat:   iw4x32_playerdata_fields is off - it prints every field of the buffer by name\n");
  }

  PlayerDataStat::PlayerDataStat()
  {
    // Not here: a dvar made at load time hangs the x64 game on the CopyString allocator the engine
    // has not initialised yet (the same note BuildStat and CrashStat carry), and the game's own
    // Com_InitDvars runs after the components are built, so ours has to wait for OnDvarInit.
    //
    Events::OnDvarInit (RegisterDvars);

    Command::Add ("playerdatastat", [](const Command::Params*)
      {
        Print ();
      });
  }
}
