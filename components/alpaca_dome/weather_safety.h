#pragma once

// Runtime-configurable weather (ASCOM ObservingConditions) and safety (ASCOM SafetyMonitor) engine.
//
// Configuration (edited from the web UI, stored in NVS as JSON):
//   params[]  - a measured quantity (e.g. wind speed). Each has one or more MQTT sources; every source
//               has its own JSON path, unit conversion, calibration offset and stale timeout. The
//               parameter value is the median / min / max of the sources that are currently fresh.
//               A parameter may be mapped to an ObservingConditions property.
//   rules[]   - "unsafe when <param> <cmp> <setpoint>", with a per-rule return-to-safe grace period
//               (or the global default).
//
// Threading: MQTT callbacks and evaluation run on the ESPHome main loop. The HTTP server (separate
// task) reads snapshots and submits new configurations under `mutex_`; configurations are applied
// (MQTT resubscribe, HA discovery) on the main loop.

#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace esphome::alpaca_dome {

enum class Aggregate : uint8_t { MEDIAN, MIN, MAX };
enum class Compare : uint8_t { GT, GE, LT, LE, EQ, NE };
// Home Assistant MQTT discovery of the weather/safety entities. CLEAN = off, and also delete the
// retained discovery messages published earlier, so Home Assistant removes the entities.
enum class DiscoveryMode : uint8_t { OFF, ON, CLEAN };
enum class RuleState : uint8_t { SAFE, UNSAFE, GRACE, PENDING, NO_DATA };

struct Source {
  std::string topic;
  std::string path;   // JSON path (a.b[0].c); empty = payload is the value
  std::string conv;   // conversion preset id ("none", "custom", "kmh_to_mph", ...)
  float mult{1.0f};   // custom conversion: value = raw * mult + add
  float add{0.0f};
  float cal{0.0f};    // calibration offset, added after conversion
  uint32_t stale_s{300};
  // runtime
  float value{NAN};
  uint32_t rx_ms{0};
  bool received{false};
};

struct Param {
  std::string id;
  std::string name;
  std::string unit;
  int decimals{1};
  Aggregate aggregate{Aggregate::MEDIAN};
  std::string oc;  // ObservingConditions property (lower case) or empty
  std::vector<Source> sources;
  // runtime
  float value{NAN};
  bool valid{false};
  bool pending{false};
  uint32_t newest_rx_ms{0};
  int fresh_count{0};
  // HA publish tracking
  float published_value{NAN};
  int published_avail{-1};
  uint32_t published_ms{0};
};

struct Rule {
  std::string id;
  std::string name;
  std::string param;
  Compare cmp{Compare::GT};
  float setpoint{0.0f};
  int32_t grace_s{-1};  // -1 = use default
  // runtime
  int param_index{-1};
  RuleState state{RuleState::PENDING};
  bool ever_unsafe{false};
  uint32_t last_unsafe_ms{0};
  uint32_t grace_remaining_s{0};
  // HA publish tracking
  int published_state{-1};
  uint32_t published_ms{0};
};

struct WeatherConfig {
  uint32_t default_grace_s{1800};
  std::vector<Param> params;
  std::vector<Rule> rules;
};

class WeatherSafety {
 public:
  void setup();
  void loop();

  bool is_safe() const { return this->safe_; }
  // Longest return-to-safe countdown currently running, 0 if none (main loop only)
  uint32_t grace_remaining_s() const { return this->grace_remaining_s_; }
  void set_discovery_mode(DiscoveryMode mode) { this->discovery_mode_ = mode; }

  // ---- HTTP-task API (thread-safe) ----
  std::string config_json();
  std::string status_json();
  // Tables for the web UI: conversions, ObservingConditions properties, units.
  static std::string meta_json();
  // Parse + validate; on success the config is applied on the main loop and saved to flash.
  bool submit_config(const std::string &json, std::string &error);

  // ObservingConditions. Returns false if the property isn't mapped (NotImplemented).
  // `valid` is false if mapped but no source is currently fresh.
  bool oc_value(const std::string &prop, float &value, bool &valid);
  bool oc_time_since_update(const std::string &prop, float &seconds, bool &valid);
  bool oc_description(const std::string &prop, std::string &desc);
  std::string oc_device_state_json();

  static bool is_oc_property(const std::string &prop);

 protected:
  bool parse_config_(const std::string &json, WeatherConfig &out, std::string &error);
  std::string serialize_config_(const WeatherConfig &cfg);
  void apply_config_(std::unique_ptr<WeatherConfig> cfg, bool save);
  void load_from_nvs_();
  void save_to_nvs_(const std::string &json);

  void on_message_(const std::string &topic, const std::string &payload);
  void evaluate_();
  void publish_discovery_(const WeatherConfig *previous);
  void publish_states_(bool force);

  std::string node_topic_(const std::string &suffix) const;
  std::string device_json_() const;

  std::mutex mutex_;
  WeatherConfig cfg_;
  std::unique_ptr<WeatherConfig> pending_cfg_;
  std::vector<std::string> subscribed_;
  uint32_t armed_ms_{0};  // when the current config started (for "pending" sources)
  uint32_t last_eval_ms_{0};
  bool mqtt_was_connected_{false};
  bool discovery_needed_{false};
  DiscoveryMode discovery_mode_{DiscoveryMode::ON};
  volatile bool safe_{false};
  uint32_t grace_remaining_s_{0};
  std::string reasons_;
  std::string published_reasons_{"\x01"};
  std::string node_name_;
  std::string mac_;
};

}  // namespace esphome::alpaca_dome
