#pragma once

// IW4x-32: what a dense kill feed does with a hundred kills a minute, decided without the engine in
// the room. Two things make a 32-player feed unreadable where an 18-player one is not: the same two
// people killing each other over and over (a bot round does it for a minute straight), and more
// distinct lines than there is room for above the scoreboard. Both are decided here, in a header
// that includes nothing from the game and nothing from Windows, so the decisions are testable off
// the test host: iw4x32/tools/check_density_hud.py compiles density_feed_selftest.cpp against this
// file and plants the bad cases - a repeat run, a crowd, a name that is the prefix of another, a
// clock that wraps. Feed.cpp is the engine half: read the notice, ask the policy, keep it or not.
//
// Nothing here knows what a kill is. It is handed a FeedKey, a name nobody gave, and a clock.

#include <cstddef>
#include <cstdint>

namespace Components::DensityLayout
{
  // Which pictures are the dots this feature is allowed to touch: the material's own name has to
  // carry a word the player chose. The word defaults to the game's own name for a teammate
  // ("friendly"), and the enemy blips do not carry it - that single test is the whole of the
  // "teammates only, no new enemy information" rule, so it lives here, where the self-test can plant
  // its failure (PLANT_KEY) and where the blip names of the pinned image can be run through it, and
  // not in the module that calls it.
  //
  // Case-insensitive, by hand: material names are lower case and a player typing Friendly means the
  // same thing, and this is asked on a draw path, where folding a name into a std::string would cost
  // an allocation per draw for nothing. `keyLength` is the needle's own length, so a mismatch at the
  // haystack's terminator ends the attempt and every byte read below is a byte of `name`.
  //
  // An empty key carries nothing, to any name: "no word" is "off", not "everything". A filter that
  // read an empty key as match-all would grow the enemy blips too, and it is the plant this file
  // refuses to let through.
  //
  [[nodiscard]] inline bool Carries(const char* name, const char* key, const std::size_t keyLength)
  {
    if (keyLength == 0 || name == nullptr)
    {
      return false;
    }

    for (const char* p = name; *p != '\0'; ++p)
    {
      std::size_t i = 0;

      while (i < keyLength)
      {
        const auto haystack = p[i];

        // The haystack ends inside the attempt: nothing past its terminator is this name.
        //
        if (haystack == '\0')
        {
          break;
        }

        const auto needle = key[i];

        // Fold the two ASCII cases without a locale call on a draw path.
        //
        const auto low = haystack >= 'A' && haystack <= 'Z'
          ? static_cast<char>(haystack + ('a' - 'A')) : haystack;
        const auto want = needle >= 'A' && needle <= 'Z'
          ? static_cast<char>(needle + ('a' - 'A')) : needle;

        if (low != want)
        {
          break;
        }

        ++i;
      }

      if (i == keyLength)
      {
        return true;
      }
    }

    return false;
  }

  // A name the game did not give. The obituary handler really does produce a name that is not a
  // player: it empties the attacker's name buffer for an attacker outside the client rows
  // (0x1400AF149) and again when the killer is the victim (0x1400AF155), and the printer downstream
  // turns an empty string into a null pointer on its way to the console. So "nobody" arrives in two
  // shapes at least, and it needs a value of its own: keying it as the hash of "" would collapse a
  // nameless kill against every other nameless one, and the null would then read as something else
  // again - three states where the feed has one.
  //
  inline constexpr std::uint64_t NO_NAME = 0;

  // FNV-1a over the name's bytes: cheap, and the only two properties this file needs of it - the
  // same name always keys the same, and two different names key apart. 0 is NO_NAME and the basis is
  // not 0; a hash that lands exactly on 0, one value in 2^64, moves to 1 so that "no name" stays a
  // thing the hash never produces instead of a coin flip.
  //
  [[nodiscard]] inline std::uint64_t NameKey(const char* name)
  {
    // Both shapes of "nobody" (see above): the null the printer uses and the emptied buffer the
    // obituary handler writes are the same killer, and one line, not two.
    //
    if (name == nullptr || name[0] == '\0')
    {
      return NO_NAME;
    }

    std::uint64_t hash = 0xcbf29ce484222325ULL;

    for (const char* p = name; *p != '\0'; ++p)
    {
      hash = (hash ^ static_cast<std::uint8_t>(*p)) * 0x100000001b3ULL;
    }

    return hash == NO_NAME ? 1 : hash;
  }

  // One feed line, reduced to what says "the same kill again": who hit, who fell, and the token the
  // game paints between the two names for the way it happened, so a grenade and a bullet from the
  // same person to the same victim are two different lines. The name colours are left out - they
  // follow the same two players, and a team change that repaints a name starts a new line rightly.
  //
  struct FeedKey
  {
    std::uint64_t attacker;
    std::uint64_t victim;
    std::uint64_t mark;

    [[nodiscard]] bool SameAs(const FeedKey& other) const
    {
      return attacker == other.attacker && victim == other.victim && mark == other.mark;
    }
  };

  [[nodiscard]] inline FeedKey MakeKey(const char* attacker, const char* victim, const std::uint64_t mark)
  {
    return {NameKey(attacker), NameKey(victim), mark};
  }

  // A line the feed is holding: the first notice of its run, the newest, and how many notices it
  // carries. The clock is the game's own notice time, never ours.
  //
  struct FeedRow
  {
    FeedKey key;
    int first;
    int last;
    int count;
  };

  struct FeedDecision
  {
    // True when there was nothing to decide because the cap is off: the caller hands the notice to
    // the game exactly as it came, and nothing here counted or held anything. This is what "costs
    // nothing when off" means in code - one integer test.
    //
    bool stock;

    // False = keep this notice out of the feed.
    //
    bool print;

    // How many notices the newest line carries. It is report material, not a printed marker: a
    // notice already on screen cannot be edited from the door, so a collapsed run shows its count
    // in `killfeedstat` and in the `iw4x32_killfeed_log` console line, not on the feed itself.
    //
    int count;

    int rows;
    int collapsed;
    int crowded;
  };

  // The feed as a list of lines, newest first, with both density rules applied to a notice as it
  // arrives - which is the only moment there is. On this engine a notice is one formatted string
  // handed straight to the feed, and the feed draws it for a while and forgets it: a line already
  // on screen can be neither edited nor removed from here. So the two rules work differently:
  //
  //   collapse - a notice whose key matches the newest line and lands inside the window is a repeat
  //              of a line already printed: it is refused, and the run's count grows. A burst of
  //              the same kill therefore costs the feed one line instead of twenty. What it refuses
  //              is not lost: `iw4x32_killfeed_log` prints every one of them.
  //
  //   cap      - at most `maxRows` lines may be inside their display window at one moment, so the
  //              feed never grows taller than that. The line that made room has already been
  //              printed and cannot be taken back, so it is the NEW notice that is refused: the
  //              feed stops growing at the cap instead of pushing the HUD up.
  //
  class FeedPolicy
  {
  public:
    // Rows tracked at once, and the highest cap worth offering: past this the feed is not dense, it
    // is a transcript, and the whole point is the space above the scoreboard.
    //
    static constexpr int MAX_ROWS = 24;

    // maxRows 0 = the stock feed: every notice printed, nothing held, nothing cost.
    //
    void Configure(const int maxRows, const int windowMs, const int ageMs)
    {
      m_maxRows = maxRows < 0 ? 0 : (maxRows > MAX_ROWS ? MAX_ROWS : maxRows);
      m_windowMs = windowMs;
      m_ageMs = ageMs;
    }

    void Reset()
    {
      m_rows = 0;
      m_collapsed = 0;
      m_crowded = 0;
    }

    // The newest line the feed holds, or nothing.
    //
    [[nodiscard]] const FeedRow* Newest() const
    {
      return m_rows > 0 ? &m_list[0] : nullptr;
    }

    [[nodiscard]] int Held() const { return m_rows; }
    [[nodiscard]] int Collapsed() const { return m_collapsed; }
    [[nodiscard]] int Crowded() const { return m_crowded; }
    [[nodiscard]] int MaxRows() const { return m_maxRows; }

    // A notice arrived at `now`, the game's own clock for it. That clock is an int that wraps after
    // an hour of level time; every age below is a subtraction, so a wrap ages the rows FORWARD once
    // (they leave, and the next notice refills the feed) instead of holding a row alive for the
    // next hour, which is what a reversed unsigned comparison would do.
    //
    [[nodiscard]] FeedDecision Offer(const FeedKey& key, const int now)
    {
      if (m_maxRows == 0)
      {
        return {true, true, 1, 0, m_collapsed, m_crowded};
      }

      // Leave the rows the feed has stopped drawing. The clock only ever moves forward between two
      // notices of one level, so the tail is the oldest and one test per row is enough.
      //
      while (m_rows > 0 && now - m_list[m_rows - 1].last > m_ageMs)
      {
        --m_rows;
      }

      if (m_rows > 0 && m_list[0].key.SameAs(key) && InsideWindow(m_list[0].last, now))
      {
        m_list[0].last = now;
        ++m_list[0].count;
        ++m_collapsed;

        return {false, false, m_list[0].count, m_rows, m_collapsed, m_crowded};
      }

      if (m_rows >= m_maxRows)
      {
        ++m_crowded;

        return {false, false, 0, m_rows, m_collapsed, m_crowded};
      }

      // A new line, at the top. The cap is what gets us here and the cap never exceeds MAX_ROWS, so
      // there is always a free slot; the shift cannot run off the end.
      //
      for (int i = m_rows; i > 0; --i)
      {
        m_list[i] = m_list[i - 1];
      }

      m_list[0] = {key, now, now, 1};
      ++m_rows;

      return {false, true, 1, m_rows, m_collapsed, m_crowded};
    }

  private:
    [[nodiscard]] bool InsideWindow(const int since, const int now) const
    {
      // The window defaults to the cap's own length: a feed capped to R lines can call a kill a
      // repeat for as long as those R lines can still be on screen, which is the only span in which
      // collapsing it changes what the player sees. Outside it the same pair killing again is a
      // fresh line, because by then the old one is gone.
      //
      const int window = m_windowMs > 0 ? m_windowMs : m_maxRows * m_ageMs;
      const int age = now - since;

      return age >= 0 && age <= window;
    }

    int m_maxRows = 0;
    int m_windowMs = 0;
    int m_ageMs = 0;
    int m_rows = 0;
    int m_collapsed = 0;
    int m_crowded = 0;
    FeedRow m_list[MAX_ROWS]{};
  };

  // One 2D picture of the HUD, in device pixels: top-left corner and size, the same four numbers
  // R_AddCmdDrawStretchPic is handed and the same numbers the run's screenshot is measured in (the
  // `iw4x32: rect` lines of Wide.cpp print exactly these). It lives here, and not as Game::rectDef_s,
  // so the rules below can be decided and tested with no engine in the room.
  //
  struct DrawRect
  {
    float x, y, w, h;
  };

  // What happens to one teammate dot at 32 players, and the only two things this can do to a picture
  // without knowing what the picture is:
  //
  //   grow    - a dot whose smaller edge is under `minSide` is scaled about its own centre until
  //             that edge reaches `minSide`, unless that would stretch its longer edge past
  //             `maxSide`, in which case it is left the size the game drew it. About the centre is
  //             the whole point: growing right and down moves the player it stands for, growing about
  //             the centre keeps the dot where the map put them.
  //
  //   cluster - a dot whose centre lands within `cluster` px of a dot already drawn this frame from
  //             the same material is the same crowd drawn twice, and is kept out. Same material
  //             only: an objective marker or a ping standing at that exact place is a different
  //             thing and stays on the map.
  //
  // Both are off at 0, and off is one test (`Off`): the caller draws what the game asked for, with
  // nothing measured, counted or remembered.
  //
  class DotField
  {
    // One dot the field drew this frame: its centre, and the kind of picture it was (the caller's
    // identity - the game's material pointer), which is what decides "the same crowd".
    //
    struct Placed
    {
      const void* identity;
      float x, y;
    };

  public:
    // Dots kept for one frame's clustering. Past this the field stops clustering and lets a dot
    // through: 96 teammate blips in one frame is past anything 32 slots can draw, and a dot the
    // field merged by accident is a teammate missing from the map, which is worse than two dots
    // sitting on each other.
    //
    static constexpr int MAX_DOTS = 96;

    void Configure(const int minSide, const int maxSide, const int cluster)
    {
      m_minSide = minSide < 0 ? 0 : minSide;

      // A max under the min is a typo, not a request to shrink the map, so the pair swaps.
      //
      m_maxSide = maxSide < m_minSide ? m_minSide : maxSide;
      m_cluster = cluster < 0 ? 0 : cluster;
    }

    // A dot arrived. `identity` is whatever the caller calls this kind of picture (the game's
    // material pointer will do) and only ever decides what counts as the same crowd; `grown` is the
    // rectangle to draw, which is `in` untouched unless the dot was too small. False = the field
    // already covers that spot.
    //
    [[nodiscard]] bool Offer(const DrawRect& in, const void* identity, DrawRect& grown)
    {
      if (Off())
      {
        grown = in;
        return true;
      }

      ++m_seen;

      DrawRect r = in;

      if (m_minSide > 0)
      {
        const auto shorter = r.w < r.h ? r.w : r.h;
        const auto longer = r.w < r.h ? r.h : r.w;

        // A dot with no width or no height is not a dot too small but a dot the game did not lay
        // out (a rectDef_s with a zero scale): growing it from nothing would invent a picture, so it
        // goes by as it came.
        //
        if (shorter > 0.0f && shorter < static_cast<float>(m_minSide))
        {
          auto factor = static_cast<float>(m_minSide) / shorter;

          // The ceiling is on the LONG edge, which is the only one it can bind: the floor already
          // decides how far the short edge goes, and a max below the floor would be a request to
          // shrink the map, so Configure leaves the pair pointing the same way. What it stops is a
          // thin picture - a radar line, an objective arrow - stretched off the compass by its own
          // short edge, and when it binds the dot simply keeps the size the game drew it.
          //
          if (longer * factor > static_cast<float>(m_maxSide))
          {
            factor = static_cast<float>(m_maxSide) / longer;

            if (factor <= 1.0f)
            {
              ++m_ceilingBlocked;
            }
          }

          if (factor > 1.0f)
          {
            // About the centre, in both axes, by the same factor - the aspect the artist chose, and
            // the player the dot stands for, still under the middle of it.
            //
            r.x += (r.w - r.w * factor) * 0.5f;
            r.y += (r.h - r.h * factor) * 0.5f;
            r.w *= factor;
            r.h *= factor;
            ++m_grown;
          }
        }
      }

      if (m_cluster > 0 && m_count > 0)
      {
        const auto centreX = r.x + r.w * 0.5f;
        const auto centreY = r.y + r.h * 0.5f;

        for (int i = 0; i < m_count; ++i)
        {
          const auto dx = m_dot[i].x - centreX;
          const auto dy = m_dot[i].y - centreY;

          if (m_dot[i].identity == identity && dx * dx + dy * dy <= m_cluster * m_cluster)
          {
            ++m_merged;
            return false;
          }
        }
      }

      if (m_count < MAX_DOTS)
      {
        m_dot[m_count++] = {identity, r.x + r.w * 0.5f, r.y + r.h * 0.5f};
      }

      grown = r;
      return true;
    }

    // The frame boundary: last frame's dots say nothing about this one's crowds.
    //
    void BeginFrame()
    {
      m_count = 0;
    }

    [[nodiscard]] bool Off() const
    {
      return m_minSide == 0 && m_cluster == 0;
    }

    [[nodiscard]] int Seen() const { return m_seen; }
    [[nodiscard]] int Grown() const { return m_grown; }
    [[nodiscard]] int Merged() const { return m_merged; }
    [[nodiscard]] int Kept() const { return m_count; }
    [[nodiscard]] int MinSide() const { return m_minSide; }
    [[nodiscard]] int MaxSide() const { return m_maxSide; }
    [[nodiscard]] int Cluster() const { return m_cluster; }

    // What the size rule really did, once a level has run: how many dots it grew, the narrowest and
    // widest edge that went to the screen, and the biggest dot it refused to grow because the ceiling
    // was in the way. Report material for `hudmapstat`: a run that cannot tell "the floor did
    // nothing" from "the dots were already big enough" has measured nothing, and the two are one line
    // apart here. It counts what was asked to draw while the rule was on, whether this one was
    // rewritten or not - clustering is counted by Merged, not here.
    //
    void Note(const DrawRect& asked, const DrawRect& drawn)
    {
      if (Off())
      {
        return;
      }

      ++m_counted;

      const auto shorter = drawn.w < drawn.h ? drawn.w : drawn.h;

      if (shorter > 0.0f)
      {
        if (m_wide == 0.0f || shorter > m_wide)
        {
          m_wide = shorter;
        }

        if (m_narrow == 0.0f || shorter < m_narrow)
        {
          m_narrow = shorter;
        }
      }

      if (asked.w != drawn.w || asked.h != drawn.h)
      {
        ++m_resized;
      }
    }

    [[nodiscard]] int Counted() const { return m_counted; }

    // Dots the ceiling kept at the game's own size: a floor that does nothing because of these is a
    // floor a player set past what the picture can take, and this is the number that says so.
    //
    [[nodiscard]] int CeilingBlocks() const { return m_ceilingBlocked; }
    [[nodiscard]] int Resized() const { return m_resized; }
    [[nodiscard]] float Widest() const { return m_wide; }
    [[nodiscard]] float Narrowest() const { return m_narrow; }

  private:
    int m_minSide = 0;
    int m_maxSide = 0;
    int m_cluster = 0;
    int m_count = 0;
    int m_seen = 0;
    int m_counted = 0;
    int m_resized = 0;
    int m_ceilingBlocked = 0;
    int m_grown = 0;
    int m_merged = 0;
    float m_wide = 0.0f;
    float m_narrow = 0.0f;
    Placed m_dot[MAX_DOTS]{};
  };
}
