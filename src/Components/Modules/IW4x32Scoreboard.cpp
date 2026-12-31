#include "IW4x32Scoreboard.hpp"
#include "IW4x32ScriptPool.hpp"

namespace Components
{
  namespace
  {
    constexpr char SCORES = 'b';
    constexpr std::size_t PART_CHARS = 960;  // a server command holds 1023
    constexpr std::size_t PART_ROWS = 48;    // and the client splits it into at most 512 words
    constexpr int ROW_WORDS = 8;
    constexpr int HEAD_WORDS = 5;            // b <rows> <score limit> <team score> <team score>

    int Int(const std::uintptr_t at)
    {
      int v;
      std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof(v));
      return v;
    }

    std::uintptr_t Pointer(const std::uintptr_t at)
    {
      std::uintptr_t v;
      std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof(v));
      return v;
    }

    // The two places where the game sends the scores to one client; text is its own command, cut at 1023 characters.
    //
    // "b @<first row>/<rows> <limit> <score> <score>" and the rows, the best player first.
    void SendScores(const int clientNum, const Game::svscmd_type type, const char* text)
    {
      if ((*Game::sv_maxclients)->current.integer <= 32)
      {
        Game::SV_GameSendServerCommand(clientNum, type, text);
        return;
      }

      // level.sortedClients moved with the player tables: the game's own instruction knows where it is.
      constexpr std::uintptr_t LEA = 0x140199948;
      const auto* const sorted = reinterpret_cast<const int*>(LEA + 7 + Int(LEA + 3));
      const auto clients = Pointer(0x141864EA0); // level.clients
      const int rows = std::clamp(Int(0x14186529C), 0, static_cast<int>(Game::MAX_CLIENTS));

      auto third = Int(Pointer(0x141867998) + 0x10);
      if (third == 0) third = Int(Pointer(0x1418679A0) + 0x10);

      const auto head = [&](const int first)
      {
        return std::format("{} @{}/{} {} {} {}", SCORES, first, rows, Int(0x14186527C), Int(0x141865280), third);
      };

      auto part = head(0);
      std::size_t inPart = 0;
      for (int i = 0; i < rows; ++i)
      {
        const int n = sorted[i];
        const auto c = clients + static_cast<std::uintptr_t>(n) * 0x3678;
        const int ping = Int(c + 0x3148) == 1 ? -1 : (Game::SV_IsTestClient(n) ? -1 : Game::svs_clients[n].ping);
        const auto row = std::format(" {} {} {} {} {} {} {} {}", n, Int(c + 0x3134), ping, Int(c + 0x3138), Int(c + 0x312C),
                                     Int(c + 0x313C), Int(c + 0x3140), Utils::Hook::Call<int(int)>(0x140236CD0)(n));
        if (inPart == PART_ROWS || part.size() + row.size() > PART_CHARS)
        {
          Game::SV_GameSendServerCommand(clientNum, type, part.data());
          part = head(i);
          inPart = 0;
        }
        part += row;
        ++inPart;
      }
      Game::SV_GameSendServerCommand(clientNum, type, part.data());
    }

    // The server keeps one unsent score command per client: a new one takes the place of whichever starts with the
    // same letter. Of a list in parts only the last part would ever leave, and the client would show no scoreboard.
    // So a part only takes the place of the same part of an older list. client: the reliable commands, 0x408 bytes each
    // (the text, then its type at 0x404) from 0xA70, the last one written at 0x20E70, the last one sent at 0x20E78.
    int ReplaceableCommand(const char* const client, const char* const text)
    {
      if (text[0] != SCORES || text[1] != ' ' || text[2] != '@')
      {
        return Utils::Hook::Call<int(const char*, const char*)>(0x14023A530)(client, text);
      }

      const auto word = std::string_view(text).substr(0, std::string_view(text).find('/') + 1); // "b @<first row>/"
      const auto at = reinterpret_cast<std::uintptr_t>(client);
      for (int i = Int(at + 0x20E78) + 1; i <= Int(at + 0x20E70); ++i)
      {
        const auto* const command = client + 0xA70 + static_cast<std::size_t>(i & 0x7F) * 0x408;
        if (Int(reinterpret_cast<std::uintptr_t>(command) + 0x404) != 0 && std::strncmp(command, word.data(), word.size()) == 0) return i;
      }
      return -1;
    }

    // The client: CG_ParseScores reads the words of the current command.
    void ParseScores()
    {
      static std::vector<std::string> rowWords;

      const int nesting = Game::cmd_args->nesting;
      const int argc = Game::cmd_args->argc[nesting];
      const char** const argv = Game::cmd_args->argv[nesting];
      const auto stock = [] { Utils::Hook::Call<void()>(0x1400E82E0)(); };

      if (argc < HEAD_WORDS || argv[1][0] != '@')
      {
        stock();
        return;
      }

      int first = 0, rows = 0;
      if (sscanf_s(argv[1], "@%d/%d", &first, &rows) != 2 || rows < 0 || rows > static_cast<int>(Game::MAX_CLIENTS)) return;
      if (first == 0) rowWords.clear();
      if (rowWords.size() != static_cast<std::size_t>(first) * ROW_WORDS) return; // a part of a list we did not see begin

      for (int i = HEAD_WORDS; i < argc && rowWords.size() < static_cast<std::size_t>(rows) * ROW_WORDS; ++i) rowWords.emplace_back(argv[i]);
      if (rowWords.size() < static_cast<std::size_t>(rows) * ROW_WORDS) return;

      static int shown = 0;
      if (rows != shown)
      {
        shown = rows;
        Logger::Print("IW4X32_SCOREBOARD;rows={}\n", rows);
      }

      const auto count = std::to_string(rows);
      std::vector<const char*> words{argv[0], count.data(), argv[2], argv[3], argv[4]};
      for (const auto& w : rowWords) words.push_back(w.data());

      Game::cmd_args->argc[nesting] = static_cast<int>(words.size());
      Game::cmd_args->argv[nesting] = words.data();
      stock();
      Game::cmd_args->argc[nesting] = argc;
      Game::cmd_args->argv[nesting] = argv;
    }

    template <typename F>
    void Call(const std::uintptr_t at, const std::uintptr_t stock, F* ours)
    {
      if (*reinterpret_cast<const std::uint8_t*>(at) != 0xE8 || at + 5 + Int(at + 1) != stock)
      {
        IW4x32ScriptPool::Refuse(std::format("the call at {:#x} is not the stock one", at));
      }
      Utils::Hook(at, ours, HOOK_CALL).install()->quick();
    }
  }

  IW4x32Scoreboard::IW4x32Scoreboard()
  {
    Call(0x14019934F, 0x140231910, SendScores); // the client's "score" command
    Call(0x140199B06, 0x140231910, SendScores); // the same list, sent from elsewhere
    Call(0x14023A0FA, 0x14023A530, ReplaceableCommand); // SV_AddServerCommand: which unsent command does this one replace
    Call(0x1400E658E, 0x1400E82E0, ParseScores);
  }
}
