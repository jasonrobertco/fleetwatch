// sil_run --scenario sil/scenarios/<name>.ini --mode deterministic|realtime
//         [--duration <s>] --out <dir>
// Writes <dir>/<name>.candump.log and <dir>/<name>.run.json (<name> = scenario file stem).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "sil/simulation.hpp"

namespace fs = std::filesystem;

namespace {
int usage() {
  std::fprintf(stderr,
               "usage: sil_run --scenario <file.ini> --mode deterministic|realtime [--duration <s>] --out <dir>\n");
  return 2;
}
}  // namespace

int main(int argc, char** argv) {
  std::string scenario, mode = "deterministic", out_dir;
  double duration = -1.0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--scenario" && (v = value())) scenario = v;
    else if (a == "--mode" && (v = value())) mode = v;
    else if (a == "--duration" && (v = value())) duration = std::atof(v);
    else if (a == "--out" && (v = value())) out_dir = v;
    else return usage();
  }
  if (scenario.empty() || out_dir.empty() || (mode != "deterministic" && mode != "realtime")) return usage();

  try {
    std::ifstream in(scenario);
    if (!in) throw std::runtime_error("cannot read " + scenario);
    std::stringstream text;
    text << in.rdbuf();
    const std::string name = fs::path(scenario).stem().string();
    sil::ScenarioConfig cfg = sil::parse_scenario(text.str(), name);
    if (duration > 0) cfg.duration_s = duration;
    const auto run_mode = mode == "realtime" ? sil::RunMode::Realtime : sil::RunMode::Deterministic;

    fs::create_directories(out_dir);
    std::ofstream log(fs::path(out_dir) / (name + ".candump.log"), std::ios::binary);
    if (!log) throw std::runtime_error("cannot write the log");
    sil::Simulation sim(cfg, run_mode, log);
    sim.run();
    log.close();
    std::ofstream json(fs::path(out_dir) / (name + ".run.json"), std::ios::binary);
    sil::write_run_json(json, cfg, run_mode, sim.report());
    return json.good() ? 0 : 1;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "sil_run: %s\n", e.what());
    return 1;
  }
}
