#include "NetModelFields.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "ModelCache.hpp"

namespace Components
{
  namespace
  {
    // The image the netfield tables live in. Everything the walk touches has to be
    // inside it, because most of the window it steps over is not a record at all.
    // Base and size are the pinned x64 image's own (the sha256 in
    // iw4x32/reference/x64_engine_tables.json).
    //
    constexpr uintptr_t ImageBase = 0x140000000;
    constexpr uintptr_t ImageSize = 0x94C0000;

    // The window that holds the netfield tables of all three states, measured off
    // that image: it takes in the clientState table ModelCache patches (0x140394940,
    // 30 records) and every record whose name carries a model index. The walk never
    // reads outside it, which is the whole reason it is not a span over the region -
    // the region also holds the tables' own counts and unrelated data, and a span
    // hands the string compare the small integers it reads there.
    //
    constexpr uintptr_t TableRegionLo = 0x14038F000;
    constexpr uintptr_t TableRegionHi = 0x140396C00;

    // A candidate counts as a record only when its name points into the image and
    // ends inside it (a bare strcmp would follow an integer as a pointer), its offset
    // fits one of the three states, and its width is a width.
    //
    constexpr size_t MaxNameLength = 48;
    constexpr int MaxFieldOffset = 0x2000; // playerState_s is the largest of the three

    // The width the model limit takes (12 for G_MODELINDEX_LIMIT, see ModelCache.hpp),
    // and the width the entity union index needs: its tables already disagree between
    // 10, 11 and 15 per entity type, and the widest of them is what every type gets.
    //
    constexpr int ModelBits = static_cast<int>(std::bit_width(static_cast<unsigned int>(ModelCache::G_MODELINDEX_LIMIT - 1)));
    constexpr int EntityIndexBits = std::max(15, ModelBits);

    // A model-index field, and what it should send. The offset and the width the game
    // ships with are part of the match on purpose: the name alone could hit a field
    // that only looks like ours, and these are the widths the pinned image carries.
    //
    //   264  playerState_s::viewmodelIndex, the same 264 as Structs.hpp:1817 (right
    //        after clientNum at 260) - the view model of the weapon in hand, from the
    //        same G_ModelIndex cache we grew
    //   88   the script mover's model member of entityState_s::lerp's union
    //   144  entityState_s::index, the union brushModel / triggerModel / item / xmodel
    //        / primaryLight, one table per entity type
    //
    struct Wanted
    {
      std::string_view name;
      int offset;
      int bits;
    };

    constexpr std::array<Wanted, 3> WANTED
    {
      Wanted{"viewmodelIndex", 264, ModelBits},
      Wanted{"lerp.u.scriptMover.xModelIndex", 88, ModelBits},
      Wanted{"index.item", 144, EntityIndexBits},
    };

    // entityState's own "index" carries the same union under a plain name; it is kept
    // out of the list above because it is matched on offset + width instead, the one
    // thing that tells it from a clientState field of the same width.
    //
    constexpr std::array<std::string_view, 3> CLIENT_MODEL_FIELDS
    {
      "modelindex",
      "attachModelIndex",
      "viewmodelIndex",
    };

    const char* FieldName(const Game::NetField* field, char* buffer)
    {
      // The name of a record we have not validated yet, or "" when it has none. The
      // copy is bounded by MaxNameLength, so a non-name never runs the walk off the
      // end of the image.
      //
      const auto name = reinterpret_cast<uintptr_t>(field->name);

      if (name < ImageBase || name >= ImageBase + ImageSize)
      {
        buffer[0] = '\0';
        return buffer;
      }

      size_t i = 0;

      while (i < MaxNameLength - 1 && reinterpret_cast<const char*>(name)[i] != '\0')
      {
        buffer[i] = reinterpret_cast<const char*>(name)[i];
        i++;
      }

      buffer[i] = '\0';
      return buffer;
    }

    bool ReadField(const Game::NetField* field, char* name)
    {
      FieldName(field, name);

      if (name[0] == '\0')
      {
        return false;
      }

      const auto offset = static_cast<long long>(field->offset);
      return offset >= 0 && offset < MaxFieldOffset && field->bits >= 1 && field->bits <= 32;
    }

    bool IsClientModelField(const std::string_view& name)
    {
      for (const auto& wanted: CLIENT_MODEL_FIELDS)
      {
        if (name == wanted || (name.size() > wanted.size() && name.compare(0, wanted.size(), wanted) == 0
            && name[wanted.size()] == '[')) // attachModelIndex[0] ... [5]
        {
          return true;
        }
      }

      return false;
    }

    const Wanted* FindWanted(const std::string_view& name, const long long offset)
    {
      for (const auto& wanted: WANTED)
      {
        if (name == wanted.name && offset == wanted.offset)
        {
          return &wanted;
        }
      }

      // entityState's index union, under its plain name, in every per-type table.
      //
      if (name == "index" && offset == 144)
      {
        static constexpr Wanted entityIndex{"index", 144, EntityIndexBits};
        return &entityIndex;
      }

      return nullptr;
    }
  }

  Dvar::Var NetModelFields::IW4x32NetModelBits;

  namespace
  {
    // One line of the report: a field name, its offset, the width it sends today, how
    // many records that is (entityState has one table per type, so the same field is
    // in twelve of them), and what it would take.
    //
    struct Row
    {
      std::string name;
      long long offset;
      int bits;
      int want;
      int count;
      bool ours; // in the clientState table ModelCache already re-bits
    };

    std::vector<Row> Rows;

    void AddRow(const std::string_view& name, const long long offset, const int bits, const int want, const bool ours)
    {
      for (auto& row: Rows)
      {
        if (row.name == name && row.offset == offset && row.bits == bits && row.ours == ours)
        {
          row.count++;
          return;
        }
      }

      Rows.push_back({std::string(name), offset, bits, want, 1, ours});
    }

    // Walk the window a record at a time and collect what it found into Rows. A record
    // is 0x18 bytes, but the tables are only 4-byte aligned against each other and
    // there is other data between them, so a rejected candidate moves on by 4 and an
    // accepted one by a whole record. Returns how many records it read.
    //
    int Walk(const bool apply)
    {
      Rows.clear();
      char name[MaxNameLength];
      int read = 0;

      for (auto address = TableRegionLo; address + sizeof(Game::NetField) <= TableRegionHi;)
      {
        const auto field = reinterpret_cast<Game::NetField*>(address);

        if (!ReadField(field, name))
        {
          address += 4;
          continue;
        }

        read++;

        const std::string_view what(name);
        const auto wanted = FindWanted(what, static_cast<long long>(field->offset));

        if (wanted != nullptr)
        {
          AddRow(what, static_cast<long long>(field->offset), field->bits, wanted->bits, false);

          if (apply && field->bits < wanted->bits)
          {
            Utils::Hook::Set(&field->bits, wanted->bits);
          }
        }
        else if (IsClientModelField(what))
        {
          // The clientState fields ModelCache re-bits itself: report them here too, so
          // one command shows every model index the wire carries.
          //
          AddRow(what, static_cast<long long>(field->offset), field->bits, ModelBits, true);
        }

        address += sizeof(Game::NetField);
      }

      return read;
    }
  }

  void NetModelFields::PrintFields()
  {
    const auto read = Walk(false);

    // The window above is a measured range, not a symbol: a game update moves it, and a
    // report of nothing would read as "nothing to widen". The client-state table is the
    // one netfield table this fork names by address (Game.cpp), so it is what says
    // whether these addresses still belong to the running image.
    //
    const auto clientStateTable = reinterpret_cast<uintptr_t>(Game::clientStateFields);

    if (clientStateTable < TableRegionLo ||
        clientStateTable + static_cast<size_t>(Game::clientStateFieldsCount) * sizeof(Game::NetField) > TableRegionHi)
    {
      Logger::Warning(Game::CON_CHANNEL_ERROR,
                      "netfields: the client-state table (rva {:x}, {} records) is outside the walked window - this is not the image the window was measured off, the report is incomplete\n",
                      clientStateTable - ImageBase, Game::clientStateFieldsCount);
    }

    int total = 0;
    for (const auto& row: Rows)
    {
      total += row.count;
    }

    Logger::Print("netfields: {} model-index fields in {} records read, window rva {:x}..{:x}\n",
                  total, read, TableRegionLo - ImageBase, TableRegionHi - ImageBase);

    for (const auto& row: Rows)
    {
      Logger::Print("  {:28} off {:4} {:2} bits -> {:2} {}{}\n",
                    row.name,
                    row.offset,
                    row.bits,
                    row.want,
                    row.count > 1 ? Utils::String::VA("x%d", row.count) : "",
                    row.ours ? " (clientState: ModelCache)" : (row.bits < row.want ? " (off: iw4x32_net_model_bits)" : ""));
    }

    Logger::Print("netfields: iw4x32_net_model_bits {} - {}\n", IW4x32NetModelBits.get<int>(),
                  IW4x32NetModelBits.get<int>() != 0 ? "widened at load, both ends need it" : "stock widths");
  }

  void NetModelFields::RegisterDvars()
  {
    // IW4x-32: off by default, and not a system or userinfo dvar: nothing here may
    // reach the connect string. A server and a client that disagree on it cannot read
    // each other's snapshots, which is the same rule every model-limit build already
    // lives by (a wider entity layout is its own build, see sv_iw4x32n).
    //
    IW4x32NetModelBits = Dvar::Register<int>("iw4x32_net_model_bits", 0, 0, 1, Game::DVAR_NONE,
                                             "Send model indices in the model limit's width everywhere, not only in the client state (server and client both need it)");

    // Applied once, here: a width that changed between two snapshots of one game only
    // garbles that game, so this is not a live toggle. The command line's +set does land
    // before it - Events::Com_InitDvars_Hk() runs the command line's dvars first, the way
    // x86 does - while a config file exec'd later only changes a number nobody reads
    // again, so the switch is set on the command line, on both ends.
    //
    if (IW4x32NetModelBits.get<int>() != 0)
    {
      Walk(true);

      int widened = 0;
      for (const auto& row: Rows)
      {
        if (row.bits < row.want)
        {
          widened += row.count;
        }
      }

      if (widened != 0)
      {
        Logger::Print("netfields: iw4x32_net_model_bits widened {} model-index records\n", widened);
      }
      else
      {
        // On and nothing moved: either the widths already take the model limit, or these
        // addresses are not the running image's and the widening silently did nothing.
        //
        Logger::Warning(Game::CON_CHANNEL_ERROR,
                        "netfields: iw4x32_net_model_bits is on but no model-index record was widened - run iw4x32_net_model_fields\n");
      }
    }
  }

  NetModelFields::NetModelFields()
  {
    // Dvars only exist after the engine's own dvar init (see the same note in
    // NetStats.cpp), and the patch reads one, so both wait for it.
    //
    Events::OnDvarInit(RegisterDvars);

    // The report reads the tables as they stand, so it answers with or without the
    // switch, and with ModelCache's own patch already applied.
    //
    Command::Add("iw4x32_net_model_fields", PrintFields);
  }
}
