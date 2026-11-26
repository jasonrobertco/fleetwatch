#include "sil/scenario.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <stdexcept>

#include "sil/ini.hpp"

namespace sil {

namespace {
[[noreturn]] void bad(const std::string& section, const std::string& key, const std::string& why) {
  throw std::runtime_error("scenario [" + section + "] " + key + ": " + why);
}

double to_double(const std::string& s, const std::string& sec, const std::string& key) {
  char* end = nullptr;
  errno = 0;
  const double v = std::strtod(s.c_str(), &end);
  if (s.empty() || *end != '\0' || errno != 0) bad(sec, key, "not a number: '" + s + "'");
  return v;
}

std::uint64_t to_u64(const std::string& s, const std::string& sec, const std::string& key) {
  char* end = nullptr;
  errno = 0;
  const unsigned long long v = std::strtoull(s.c_str(), &end, 0);
  if (s.empty() || s[0] == '-' || *end != '\0' || errno != 0) bad(sec, key, "not an unsigned integer: '" + s + "'");
  return v;
}

std::int64_t to_i64(const std::string& s, const std::string& sec, const std::string& key) {
  char* end = nullptr;
  errno = 0;
  const long long v = std::strtoll(s.c_str(), &end, 0);
  if (s.empty() || *end != '\0' || errno != 0) bad(sec, key, "not an integer: '" + s + "'");
  return v;
}

std::vector<std::uint32_t> to_ids(const std::string& s, const std::string& sec, const std::string& key) {
  std::vector<std::uint32_t> ids;
  std::stringstream ss(s);
  std::string tok;
  while (std::getline(ss, tok, ',')) {
    const auto b = tok.find_first_not_of(" \t");
    const auto e = tok.find_last_not_of(" \t");
    if (b == std::string::npos) bad(sec, key, "empty id in list");
    const std::uint64_t v = to_u64(tok.substr(b, e - b + 1), sec, key);
    if (v > 0x7FF) bad(sec, key, "id exceeds 11 bits");
    ids.push_back(static_cast<std::uint32_t>(v));
  }
  return ids;
}

void window_key(FaultWindow& w, const std::string& sec, const std::string& k, const std::string& v, bool& used) {
  used = true;
  if (k == "start_s") w.start_s = to_double(v, sec, k);
  else if (k == "end_s") w.end_s = to_double(v, sec, k);
  else used = false;
}
}  // namespace

ScenarioConfig parse_scenario(const std::string& text, const std::string& name) {
  ScenarioConfig c;
  c.name = name;
  for (const IniSection& s : parse_ini(text)) {
    const std::string& sec = s.name;
    if (sec.rfind("fault.", 0) == 0) {
      FaultWindow* w = nullptr;
      if (sec == "fault.sensor_stuck") w = &c.sensor_stuck;
      else if (sec == "fault.bus_off") w = &c.bus_off;
      else if (sec == "fault.frame_loss") w = &c.frame_loss;
      else if (sec == "fault.latency_spike") w = &c.latency_spike;
      else throw std::runtime_error("scenario: unknown section [" + sec + "]");
      w->enabled = true;
      for (const auto& [k, v] : s.items) {
        bool used = false;
        window_key(*w, sec, k, v, used);
        if (used) continue;
        if (sec == "fault.bus_off" && k == "node") {
          if (v != "ecu" && v != "plant") bad(sec, k, "node must be ecu or plant");
          c.bus_off.node = v;
        } else if (sec == "fault.frame_loss" && k == "ids") {
          c.frame_loss.ids = to_ids(v, sec, k);
        } else if (sec == "fault.frame_loss" && k == "prob") {
          c.frame_loss.prob = to_double(v, sec, k);
          if (c.frame_loss.prob < 0.0 || c.frame_loss.prob > 1.0) bad(sec, k, "must be in [0, 1]");
        } else if (sec == "fault.frame_loss" && k == "burst") {
          c.frame_loss.burst = static_cast<unsigned>(to_u64(v, sec, k));
          if (c.frame_loss.burst == 0) bad(sec, k, "must be at least 1");
        } else if (sec == "fault.latency_spike" && k == "task") {
          c.latency_spike.task = v;
        } else if (sec == "fault.latency_spike" && k == "extra_us") {
          c.latency_spike.extra_us = to_double(v, sec, k);
          if (c.latency_spike.extra_us < 0) bad(sec, k, "must not be negative");
        } else if (sec == "fault.latency_spike" && k == "every") {
          c.latency_spike.every = static_cast<unsigned>(to_u64(v, sec, k));
          if (c.latency_spike.every == 0) bad(sec, k, "must be at least 1");
        } else {
          bad(sec, k, "unknown key");
        }
      }
      continue;
    }
    for (const auto& [k, v] : s.items) {
      if (sec == "scenario" && k == "seed") c.seed = to_u64(v, sec, k);
      else if (sec == "scenario" && k == "duration_s") c.duration_s = to_double(v, sec, k);
      else if (sec == "ecu" && k == "setpoint_c") c.setpoint_c = to_double(v, sec, k);
      else if (sec == "diag" && k == "poll_period_ms") c.poll_period_ms = to_double(v, sec, k);
      else if (sec == "clock" && k == "drift_ppm") c.clock_drift_ppm = to_double(v, sec, k);
      else if (sec == "clock" && k == "offset_ns") c.clock_offset_ns = to_i64(v, sec, k);
      else if (sec == "sync" && k == "period_ms") c.sync_period_ms = to_double(v, sec, k);
      else if (sec == "sync" && k == "servo_gain") c.sync_servo_gain = to_double(v, sec, k);
      else if (sec == "scenario" || sec == "sync" || sec == "ecu" || sec == "diag" || sec == "clock") bad(sec, k, "unknown key");
      else throw std::runtime_error("scenario: unknown section [" + sec + "]");
    }
  }
  if (c.duration_s <= 0) throw std::runtime_error("scenario: duration_s must be positive");
  if (c.sync_period_ms < 0) throw std::runtime_error("scenario: sync period_ms must not be negative");
  if (c.sync_servo_gain <= 0 || c.sync_servo_gain > 1) throw std::runtime_error("scenario: sync servo_gain must be in (0, 1]");
  if (c.poll_period_ms <= 0) throw std::runtime_error("scenario: poll_period_ms must be positive");
  return c;
}

std::string json_escape(const std::string& s) {
  std::string o;
  for (const char ch : s) {
    switch (ch) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\t': o += "\\t"; break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          char b[8];
          std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned>(ch));
          o += b;
        } else {
          o += ch;
        }
    }
  }
  return o;
}

namespace {
std::string num(double v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.9g", v);
  return b;
}
std::string window_json(const FaultWindow& w) {
  return "\"start_s\": " + num(w.start_s) + ", \"end_s\": " + num(w.end_s);
}
}  // namespace

std::string scenario_to_json(const ScenarioConfig& c) {
  std::ostringstream o;
  o << "{\n";
  o << "    \"name\": \"" << json_escape(c.name) << "\",\n";
  o << "    \"seed\": " << c.seed << ",\n";
  o << "    \"duration_s\": " << num(c.duration_s) << ",\n";
  o << "    \"setpoint_c\": " << num(c.setpoint_c) << ",\n";
  o << "    \"poll_period_ms\": " << num(c.poll_period_ms) << ",\n";
  o << "    \"clock_drift_ppm\": " << num(c.clock_drift_ppm) << ",\n";
  o << "    \"clock_offset_ns\": " << c.clock_offset_ns << ",\n";
  o << "    \"sync_period_ms\": " << num(c.sync_period_ms) << ",\n";
  o << "    \"sync_servo_gain\": " << num(c.sync_servo_gain) << ",\n";
  o << "    \"faults\": {\n";
  o << "      \"sensor_stuck\": " << (c.sensor_stuck.enabled ? "{" + window_json(c.sensor_stuck) + "}" : "null") << ",\n";
  o << "      \"bus_off\": "
    << (c.bus_off.enabled ? "{\"node\": \"" + c.bus_off.node + "\", " + window_json(c.bus_off) + "}" : "null") << ",\n";
  o << "      \"frame_loss\": ";
  if (c.frame_loss.enabled) {
    o << "{\"ids\": [";
    for (std::size_t i = 0; i < c.frame_loss.ids.size(); ++i) o << (i ? ", " : "") << c.frame_loss.ids[i];
    o << "], \"prob\": " << num(c.frame_loss.prob) << ", \"burst\": " << c.frame_loss.burst << ", "
      << window_json(c.frame_loss) << "}";
  } else {
    o << "null";
  }
  o << ",\n      \"latency_spike\": ";
  if (c.latency_spike.enabled) {
    o << "{\"task\": \"" << json_escape(c.latency_spike.task) << "\", \"extra_us\": " << num(c.latency_spike.extra_us)
      << ", \"every\": " << c.latency_spike.every << ", " << window_json(c.latency_spike) << "}";
  } else {
    o << "null";
  }
  o << "\n    }\n  }";
  return o.str();
}

}  // namespace sil
