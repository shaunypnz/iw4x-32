// IW4x-32: what the look stick actually does. See AimResponse.hpp.

#include "AimResponse.hpp"

#include "Command.hpp"
#include "Controller.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"

#include "../../Controller/Aim/Curve.hpp"
#include "../../Controller/Aim/Deadzone.hpp"
#include "../../Controller/Runtime.hpp"

#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Components
{
  namespace
  {
    using ::Controller::aim::apply;
    using ::Controller::aim::gain;
    using ::Controller::aim::validate;
    using aim_graph = ::Controller::aim::aim_graph;
    using curve = ::Controller::aim::response_curve;
    using curve_mode = ::Controller::aim::curve_mode;
    using curve_shape = ::Controller::aim::curve_shape;
    using deadzone_mode = ::Controller::aim::deadzone_mode;
    using deadzone_params = ::Controller::aim::deadzone_params;
    using knot = ::Controller::aim::knot;
    using magnitude = ::Controller::aim::magnitude;
    using stick_vector = ::Controller::stick_vector;

    // The deflections to sample, as the game reads them: 0 sits inside the deadzone
    // for any inner deadzone above 0, and 1 is the edge of the stick.
    //
    constexpr float Samples[] = {0.00f, 0.10f, 0.25f, 0.40f, 0.50f, 0.75f, 1.00f};

    // aim_curve's fourteen values in the order the dvar lists them, which upstream
    // keeps append-only because the setting is archived as an index. The pairs are
    // what aim_curve() resolves an index to, and this is the one table here that is
    // a copy of something rather than a read of something, so the report checks it:
    // the selected index is resolved through upstream's own function and the pair it
    // answers must appear at that index. Nothing here writes a dvar, so a reorder
    // upstream cannot be probed by setting values - it shows up as the one line that
    // says the dvar and this table disagree, which is the honest limit of that.
    //
    struct CurveValue
    {
      curve_shape shape;
      curve_mode mode;
    };

    constexpr CurveValue CurveValues[] =
    {
      {curve_shape::graph, curve_mode::gain},
      {curve_shape::graph, curve_mode::magnitude},
      {curve_shape::linear, curve_mode::gain},
      {curve_shape::linear, curve_mode::magnitude},
      {curve_shape::enhanced_precision, curve_mode::gain},
      {curve_shape::enhanced_precision, curve_mode::magnitude},
      {curve_shape::quadratic, curve_mode::gain},
      {curve_shape::quadratic, curve_mode::magnitude},
      {curve_shape::cubic, curve_mode::gain},
      {curve_shape::cubic, curve_mode::magnitude},
      {curve_shape::ease_out_quadratic, curve_mode::gain},
      {curve_shape::ease_out_quadratic, curve_mode::magnitude},
      {curve_shape::ease_out_cubic, curve_mode::gain},
      {curve_shape::ease_out_cubic, curve_mode::magnitude},
    };

    const char* ShapeName(const curve_shape shape)
    {
      switch (shape)
      {
      case curve_shape::linear:
        return "linear";
      case curve_shape::enhanced_precision:
        return "enhanced precision";
      case curve_shape::quadratic:
        return "quadratic";
      case curve_shape::cubic:
        return "cubic";
      case curve_shape::ease_out_quadratic:
        return "ease-out quadratic";
      case curve_shape::ease_out_cubic:
        return "ease-out cubic";
      case curve_shape::graph:
        break;
      }

      return "engine graph";
    }

    const char* ModeName(const curve_mode mode)
    {
      return mode == curve_mode::magnitude ? "magnitude (ds4)" : "gain (iw4x)";
    }

    const char* DeadzoneModeName(const deadzone_mode mode)
    {
      return mode == deadzone_mode::per_axis ? "ds4 (per-axis)" : "iw4x (radial)";
    }

    // A graph's name is 64 bytes with no promise of a terminator in them.
    //
    std::string GraphName(const Game::GraphFloat& graph)
    {
      std::string name;

      for (size_t i = 0; i < sizeof(graph.name) && graph.name[i] != '\0'; i++)
      {
        name.push_back(graph.name[i]);
      }

      return name.empty() ? "(unnamed)" : name;
    }

    // The engine graph the view shapes the stick with, read the way view_driver
    // reads it (read_engine_graph() in Engine/View.cpp): the graph's own knots, each
    // output scaled by the graph's own scale. Mirrored here rather than reached for,
    // so that every file PR-453 touched stays byte-identical to upstream.
    //
    std::optional<std::vector<knot>> EngineGraphKnots(const int index)
    {
      if (Game::aaInputGraph == nullptr || index < 0 ||
          static_cast<unsigned>(index) >= Game::AIM_ASSIST_GRAPH_COUNT)
      {
        return std::nullopt;
      }

      const Game::GraphFloat& graph = Game::aaInputGraph[index];
      const size_t count = static_cast<size_t>(graph.knotCount);

      if (count < 2 || count > ::Controller::aim::max_graph_knots)
      {
        return std::nullopt;
      }

      std::vector<knot> knots;
      knots.reserve(count);

      for (size_t i = 0; i < count; i++)
      {
        knots.push_back({graph.knots[i][0], graph.knots[i][1] * graph.scale});
      }

      return knots;
    }

    // What one stick position produces on its way to the turn rate: the deadzone the
    // dispatcher applies, then the response the processor applies to what survives
    // it. The processor scales the stick vector by gain(), so a cardinal push ends
    // up at (magnitude after the deadzone) * (the response at that magnitude).
    //
    struct Shaped
    {
      float afterDeadzone;
      float response;
      float viewInput;
    };

    Shaped Shape(const deadzone_params& dz, const curve& c, const aim_graph* graph, const stick_vector& stick)
    {
      const stick_vector passed = apply(dz, stick);
      const float out = passed.magnitude();
      const float response = gain(c, graph, out);

      return {out, response, out * response};
    }

    void PrintEveryCurve(const deadzone_params& dz, const aim_graph* graph, const int curveIndex, const curve& selected)
    {
      Logger::Print("aimresponse:   every aim_curve value at this deadzone and graph - view input at "
                    "0.25 / 0.50 / 1.00 deflection\n");

      bool agrees = false;

      for (size_t i = 0; i < std::size(CurveValues); i++)
      {
        const curve c = {CurveValues[i].shape, CurveValues[i].mode};
        const Shaped quarter = Shape(dz, c, graph, {0.25f, 0.0f});
        const Shaped half = Shape(dz, c, graph, {0.50f, 0.0f});
        const Shaped edge = Shape(dz, c, graph, {1.00f, 0.0f});

        if (static_cast<int>(i) == curveIndex)
        {
          agrees = c.shape == selected.shape && c.mode == selected.mode;
        }

        Logger::Print("aimresponse:   #{:<3} {:<17} {:<16} {:.3f} / {:.3f} / {:.3f}{}\n", i, ShapeName(c.shape),
                      ModeName(c.mode), quarter.viewInput, half.viewInput, edge.viewInput,
                      static_cast<int>(i) == curveIndex ? "  <- selected" : "");
      }

      if (!agrees)
      {
        Logger::Warning(Game::CON_CHANNEL_SYSTEM,
                        "aimresponse:   aim_curve {} resolved to {} / {}, which this table does not list at that "
                        "index - upstream's value list moved, and the archived index means something else now\n",
                        curveIndex, ShapeName(selected.shape), ModeName(selected.mode));
      }
    }
  }

  Dvar::Var AimResponse::IW4x32AimResponseAll;

  void AimResponse::RegisterDvars()
  {
    // One switch and it is off: the current settings answer "what am I running", and
    // the fourteen-line comparison is what you want before you change them. It
    // changes what is printed and nothing else.
    //
    IW4x32AimResponseAll =
        Dvar::Register<bool>("iw4x32_aimresponse_all", false, Game::DVAR_NONE,
                             "The aimresponse command also tables all fourteen aim_curve values");
  }

  void AimResponse::Print()
  {
    const auto* runtime = Controller::Runtime();

    if (runtime == nullptr)
    {
      // A dedicated server has no controller, so there is no deadzone and no curve
      // to read. Say that rather than print a table of fallback values.
      //
      Logger::Print("aimresponse: no controller runtime - nothing shapes the view input here\n");
      return;
    }

    const auto& dvars = runtime->dvars();

    // The same reads, with the same fallbacks, that Engine/Key.cpp and
    // Engine/View.cpp make when they build a deadzone and pick a curve.
    //
    const int curveIndex = ::Controller::engine::read(dvars.curve, 0);
    const curve selected = ::Controller::engine::aim_curve(dvars);
    const bool graphEnabled = ::Controller::engine::read(dvars.graph_enabled, true);
    const int graphIndex = ::Controller::engine::read(dvars.graph_index, 3);

    deadzone_params dz
    {
      magnitude{::Controller::engine::read(dvars.stick_deadzone_min, 0.2f)},
      magnitude{::Controller::engine::read(dvars.stick_deadzone_max, 0.01f)},
      magnitude{::Controller::engine::read(dvars.stick_anti_deadzone, 0.0f)},
      ::Controller::engine::stick_deadzone_mode(dvars)
    };

    // An accepted deadzone is not a given: validate() rejects an inner deadzone at or
    // above (1 - outer), and the dispatcher then shapes the stick with 0.20 / 0.01 /
    // 0.00 instead. A table built on what the dvar holds would be a lie in that case,
    // so the report says which one it used.
    //
    std::string why;
    const bool accepted = validate(dz, why);

    if (!accepted)
    {
      dz = deadzone_params{magnitude{0.2f}, magnitude{0.01f}, magnitude{0.0f}, dz.mode};
    }

    // The graph only shapes the stick when aim_input_graph_enabled puts it in and its
    // knots build: gain() leaves the stick unshaped when there is none, in either
    // reading, so which of those the player is looking at belongs in the report.
    //
    std::optional<std::vector<knot>> knots;
    const char* graphState = "off - aim_input_graph_enabled is 0";

    if (graphEnabled)
    {
      knots = EngineGraphKnots(graphIndex);
      graphState = knots.has_value() ? "on" : "on, but unusable - the knots did not build";
    }

    std::string name = "(none)";
    size_t knotCount = 0;
    float firstOut = 0.0f;
    float lastOut = 0.0f;

    if (graphEnabled && Game::aaInputGraph != nullptr && graphIndex >= 0 &&
        static_cast<unsigned>(graphIndex) < Game::AIM_ASSIST_GRAPH_COUNT)
    {
      const Game::GraphFloat& g = Game::aaInputGraph[graphIndex];

      name = GraphName(g);
      knotCount = static_cast<size_t>(g.knotCount);

      if (knots.has_value() && !knots->empty())
      {
        firstOut = knots->front().output;
        lastOut = knots->back().output;
      }
    }

    std::string buildWhy;
    std::optional<aim_graph> graph;

    if (knots.has_value())
    {
      graph = aim_graph::make(*knots, false, buildWhy);
    }

    const aim_graph* curveGraph = graph.has_value() ? &*graph : nullptr;

    Logger::Print("aimresponse: how this client shapes the look stick right now\n");
    Logger::Print("aimresponse:   curve    aim_curve {} = {}, read as {} - {}\n", curveIndex, ShapeName(selected.shape),
                  ModeName(selected.mode),
                  selected.mode == curve_mode::gain
                      ? "the stick is scaled by f(m), so a deflection m becomes m * f(m)"
                      : "f(m) is the resulting magnitude and only the stick's direction is kept");
    Logger::Print("aimresponse:   graph    aim_input_graph_index {} \"{}\": {} knots, ends {:.3f} -> {:.3f} ({})\n",
                  graphIndex, name, knotCount, firstOut, lastOut, graphState);
    Logger::Print("aimresponse:   deadzone {} inner {:.3f} outer {:.3f} anti {:.3f}\n", DeadzoneModeName(dz.mode),
                  dz.inner.value, dz.outer.value, dz.anti.value);

    // Rejected values do two different things in two different places, and saying
    // only the first would be a wrong answer in the one case this tool exists to
    // catch. The pad keys fall back to the defaults (Engine/Key.cpp); the view does
    // not - aim_calibration::make validates these same values as the hip and ADS
    // deadzones, view_driver drops its processor when that fails, and its frame
    // returns before the stick is read (Engine/View.cpp), so the look stick turns
    // nothing at all until the dvars are corrected. The rows below are therefore the
    // fallback the keys use and the response the curve gives once the values are
    // valid, not a live view response.
    //
    if (!accepted)
    {
      Logger::Warning(Game::CON_CHANNEL_SYSTEM,
                      "aimresponse:   those deadzone values are rejected ({}) - the pad keys use 0.200 / 0.010 / "
                      "0.000 and so does this table, but the view builds no aim processor with them at all: the "
                      "look stick turns nothing until they are corrected\n",
                      why);
    }

    Logger::Print("aimresponse:   stick    after deadzone    response   view input\n");

    for (const float sample : Samples)
    {
      const Shaped s = Shape(dz, selected, curveGraph, {sample, 0.0f});

      Logger::Print("aimresponse:   {:.3f}        {:.3f}       {:.3f}       {:.3f}\n", sample, s.afterDeadzone,
                    s.response, s.viewInput);
    }

    // The number PR-453's deadzone comment predicts and nothing else in the game
    // shows: pushed to the edge on a diagonal, the per-axis deadzone stops short of
    // full output while the radial one reaches it. It is also the check that this
    // report is not stuck - flip gpad_stick_deadzone_mode and this line moves.
    //
    const float edge = 1.0f / std::sqrt(2.0f);
    const Shaped diagonal = Shape(dz, selected, curveGraph, {edge, edge});

    Logger::Print("aimresponse:   45 degrees at the edge: {:.3f} of full output{}\n", diagonal.viewInput,
                  dz.mode == deadzone_mode::per_axis
                      ? " - a diagonal never reaches the end with the per-axis deadzone"
                      : " - every direction reaches the end");

    if (!IW4x32AimResponseAll.get<bool>())
    {
      Logger::Print("aimresponse:   iw4x32_aimresponse_all 1 for all fourteen aim_curve values\n");
      return;
    }

    PrintEveryCurve(dz, curveGraph, curveIndex, selected);
  }

  AimResponse::AimResponse()
  {
    // Same shape as hookmap: the command is always there and costs nothing until
    // typed, and the dvar only widens the answer. The dvar lands on OnDvarInit -
    // registering one at load waits on an allocator the game has not built yet.
    //
    Command::Add("aimresponse", Print);

    Events::OnDvarInit(RegisterDvars);
  }
}
