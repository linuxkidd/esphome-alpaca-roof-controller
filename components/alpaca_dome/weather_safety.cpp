#include "weather_safety.h"

#include "esphome/components/mqtt/mqtt_client.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <ArduinoJson.h>
#include <nvs.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace esphome::alpaca_dome {

static const char *const TAG = "weather_safety";

static constexpr const char *NVS_NAMESPACE = "alpaca_wx";
static constexpr const char *NVS_KEY = "config";
static constexpr uint32_t EVAL_INTERVAL_MS = 500;
static constexpr uint32_t REPUBLISH_MS = 60000;
static constexpr size_t MAX_PARAMS = 32;
static constexpr size_t MAX_RULES = 32;
static constexpr size_t MAX_SOURCES = 8;

// ---------------------------------------------------------------------------
// Static tables (also served to the web UI through meta_json())
// ---------------------------------------------------------------------------

struct ConvDef {
  const char *id;
  const char *label;
  float mult;
  float add;
};
static const ConvDef CONVERSIONS[] = {
    {"none", "None", 1.0f, 0.0f},
    {"custom", "Custom (value x mult + add)", 1.0f, 0.0f},
    {"kmh_to_mph", "km/h to mph", 0.621371f, 0.0f},
    {"ms_to_mph", "m/s to mph", 2.236936f, 0.0f},
    {"kn_to_mph", "knots to mph", 1.150779f, 0.0f},
    {"mph_to_kmh", "mph to km/h", 1.609344f, 0.0f},
    {"ms_to_kmh", "m/s to km/h", 3.6f, 0.0f},
    {"kn_to_kmh", "knots to km/h", 1.852f, 0.0f},
    {"mph_to_ms", "mph to m/s", 0.44704f, 0.0f},
    {"kmh_to_ms", "km/h to m/s", 0.2777778f, 0.0f},
    {"f_to_c", "°F to °C", 5.0f / 9.0f, -160.0f / 9.0f},
    {"c_to_f", "°C to °F", 1.8f, 32.0f},
    {"k_to_c", "K to °C", 1.0f, -273.15f},
    {"inhg_to_hpa", "inHg to hPa", 33.86389f, 0.0f},
    {"hpa_to_inhg", "hPa to inHg", 0.02952998f, 0.0f},
    {"in_to_mm", "in to mm", 25.4f, 0.0f},
    {"mm_to_in", "mm to in", 0.03937008f, 0.0f},
};

static const ConvDef *find_conv(const std::string &id) {
  for (const auto &c : CONVERSIONS)
    if (id == c.id)
      return &c;
  return nullptr;
}

struct OcDef {
  const char *name;  // lower-case Alpaca method name
  const char *ascom_unit;
};
static const OcDef OC_PROPS[] = {
    {"cloudcover", "%"},        {"dewpoint", "°C"},     {"humidity", "%"},
    {"pressure", "hPa"},        {"rainrate", "mm/h"},        {"skybrightness", "lux"},
    {"skyquality", "mag/arcsec²"}, {"skytemperature", "°C"}, {"starfwhm", "arcsec"},
    {"temperature", "°C"}, {"winddirection", "°"}, {"windgust", "m/s"},
    {"windspeed", "m/s"},
};
// Display names (ASCOM SensorName casing)
static const char *const OC_NAMES[] = {"CloudCover",     "DewPoint",      "Humidity",      "Pressure", "RainRate",
                                       "SkyBrightness",  "SkyQuality",    "SkyTemperature", "StarFWHM", "Temperature",
                                       "WindDirection",  "WindGust",      "WindSpeed"};

static const OcDef *find_oc(const std::string &name) {
  for (const auto &o : OC_PROPS)
    if (name == o.name)
      return &o;
  return nullptr;
}

struct UnitConvDef {
  const char *from;
  const char *to;
  float mult;
  float add;
};
// Parameter unit -> ASCOM unit for ObservingConditions output
static const UnitConvDef OC_UNIT_CONV[] = {
    {"°F", "°C", 5.0f / 9.0f, -160.0f / 9.0f},
    {"inHg", "hPa", 33.86389f, 0.0f},
    {"mbar", "hPa", 1.0f, 0.0f},
    {"in/h", "mm/h", 25.4f, 0.0f},
    {"km/h", "m/s", 0.2777778f, 0.0f},
    {"mph", "m/s", 0.44704f, 0.0f},
    {"kn", "m/s", 0.5144444f, 0.0f},
};

static bool oc_unit_factor(const std::string &unit, const char *ascom_unit, float &mult, float &add) {
  if (unit == ascom_unit) {
    mult = 1.0f;
    add = 0.0f;
    return true;
  }
  for (const auto &u : OC_UNIT_CONV) {
    if (unit == u.from && strcmp(ascom_unit, u.to) == 0) {
      mult = u.mult;
      add = u.add;
      return true;
    }
  }
  return false;
}

static const char *const UNITS[] = {"°C", "°F", "%",   "hPa",  "mbar", "inHg",           "mm/h",   "in/h",
                                    "m/s",     "km/h",    "mph", "kn",   "°", "lux", "mag/arcsec²", "arcsec"};

static const char *ha_device_class(const std::string &unit, const std::string &oc) {
  if (unit == "°C" || unit == "°F")
    return "temperature";
  if (unit == "hPa" || unit == "mbar" || unit == "inHg")
    return "atmospheric_pressure";
  if (unit == "m/s" || unit == "km/h" || unit == "mph" || unit == "kn")
    return "wind_speed";
  if (unit == "mm/h" || unit == "in/h")
    return "precipitation_intensity";
  if (unit == "lux")
    return "illuminance";
  if (unit == "%" && oc == "humidity")
    return "humidity";
  return nullptr;
}

static const char *AGG_NAMES[] = {"median", "min", "max"};
static const char *CMP_NAMES[] = {">", ">=", "<", "<=", "==", "!="};
static const char *STATE_NAMES[] = {"safe", "unsafe", "grace", "pending", "no_data"};

// ---------------------------------------------------------------------------
// Value parsing
// ---------------------------------------------------------------------------

static std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
    a++;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    b--;
  return s.substr(a, b - a);
}

static bool parse_text_value(const std::string &raw, float &out) {
  std::string t = trim(raw);
  if (t.empty())
    return false;
  char *end = nullptr;
  float v = strtof(t.c_str(), &end);
  if (end != nullptr && *end == '\0' && std::isfinite(v)) {
    out = v;
    return true;
  }
  std::string l = t;
  for (auto &c : l)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (l == "on" || l == "true" || l == "yes") {
    out = 1.0f;
    return true;
  }
  if (l == "off" || l == "false" || l == "no") {
    out = 0.0f;
    return true;
  }
  return false;
}

static bool variant_to_float(JsonVariantConst v, float &out) {
  if (v.isNull())
    return false;
  if (v.is<bool>()) {
    out = v.as<bool>() ? 1.0f : 0.0f;
    return true;
  }
  if (v.is<float>() || v.is<double>() || v.is<long>() || v.is<int>()) {
    out = v.as<float>();
    return std::isfinite(out);
  }
  if (v.is<const char *>())
    return parse_text_value(v.as<const char *>(), out);
  return false;
}

// path syntax: key.key[0].key
static bool extract_path(JsonVariantConst v, const std::string &path, float &out) {
  size_t i = 0;
  while (i < path.size()) {
    char c = path[i];
    if (c == '.') {
      i++;
      continue;
    }
    if (c == '[') {
      size_t j = path.find(']', i);
      if (j == std::string::npos)
        return false;
      int idx = atoi(path.substr(i + 1, j - i - 1).c_str());
      v = v[idx];
      i = j + 1;
      continue;
    }
    size_t j = path.find_first_of(".[", i);
    std::string key = path.substr(i, j == std::string::npos ? std::string::npos : j - i);
    v = v[key];
    i = (j == std::string::npos) ? path.size() : j;
  }
  return variant_to_float(v, out);
}

static float aggregate(std::vector<float> &vals, Aggregate agg) {
  switch (agg) {
    case Aggregate::MIN:
      return *std::min_element(vals.begin(), vals.end());
    case Aggregate::MAX:
      return *std::max_element(vals.begin(), vals.end());
    case Aggregate::MEDIAN:
    default: {
      std::sort(vals.begin(), vals.end());
      size_t n = vals.size();
      return (n % 2) ? vals[n / 2] : (vals[n / 2 - 1] + vals[n / 2]) / 2.0f;
    }
  }
}

static bool compare(float v, Compare cmp, float sp) {
  switch (cmp) {
    case Compare::GT:
      return v > sp;
    case Compare::GE:
      return v >= sp;
    case Compare::LT:
      return v < sp;
    case Compare::LE:
      return v <= sp;
    case Compare::EQ:
      return std::fabs(v - sp) < 1e-6f;
    case Compare::NE:
      return std::fabs(v - sp) >= 1e-6f;
  }
  return true;
}

static bool valid_id(const std::string &id) {
  if (id.empty() || id.size() > 32)
    return false;
  for (char c : id)
    if (!(std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '_'))
      return false;
  return true;
}

// ---------------------------------------------------------------------------
// Config parse / serialize
// ---------------------------------------------------------------------------

bool WeatherSafety::parse_config_(const std::string &json, WeatherConfig &out, std::string &error) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) {
    error = "Invalid JSON";
    return false;
  }
  JsonObjectConst root = doc.as<JsonObjectConst>();
  if (root.isNull()) {
    error = "Config must be a JSON object";
    return false;
  }
  long dg = root["default_grace_s"] | 1800L;
  if (dg < 0 || dg > 86400) {
    error = "default_grace_s must be 0..86400";
    return false;
  }
  out.default_grace_s = static_cast<uint32_t>(dg);

  JsonArrayConst params = root["params"].as<JsonArrayConst>();
  if (params.size() > MAX_PARAMS) {
    error = "Too many parameters";
    return false;
  }
  for (JsonObjectConst po : params) {
    Param p;
    p.id = po["id"] | "";
    p.name = po["name"] | "";
    p.unit = po["unit"] | "";
    p.decimals = std::max(0, std::min(4, static_cast<int>(po["decimals"] | 1)));
    p.oc = po["oc"] | "";
    std::string agg = po["aggregate"] | "median";
    if (!valid_id(p.id)) {
      error = "Parameter id '" + p.id + "' must be 1-32 chars of a-z, 0-9, _";
      return false;
    }
    for (const auto &q : out.params)
      if (q.id == p.id) {
        error = "Duplicate parameter id '" + p.id + "'";
        return false;
      }
    if (p.name.empty())
      p.name = p.id;
    if (agg == "median")
      p.aggregate = Aggregate::MEDIAN;
    else if (agg == "min")
      p.aggregate = Aggregate::MIN;
    else if (agg == "max")
      p.aggregate = Aggregate::MAX;
    else {
      error = p.name + ": aggregate must be median, min or max";
      return false;
    }
    if (!p.oc.empty()) {
      const OcDef *oc = find_oc(p.oc);
      if (oc == nullptr) {
        error = p.name + ": unknown ObservingConditions property '" + p.oc + "'";
        return false;
      }
      float m, a;
      if (!oc_unit_factor(p.unit, oc->ascom_unit, m, a)) {
        error = p.name + ": unit '" + p.unit + "' can't be converted to the ASCOM unit '" + oc->ascom_unit +
                "' for " + p.oc;
        return false;
      }
      for (const auto &q : out.params)
        if (q.oc == p.oc) {
          error = "ObservingConditions property '" + p.oc + "' is mapped twice";
          return false;
        }
    }
    JsonArrayConst sources = po["sources"].as<JsonArrayConst>();
    if (sources.size() == 0 || sources.size() > MAX_SOURCES) {
      error = p.name + ": needs 1-8 MQTT sources";
      return false;
    }
    for (JsonObjectConst so : sources) {
      Source s;
      s.topic = trim(so["topic"] | "");
      s.path = trim(so["path"] | "");
      s.conv = so["conv"] | "none";
      s.mult = so["mult"] | 1.0f;
      s.add = so["add"] | 0.0f;
      s.cal = so["cal"] | 0.0f;
      long st = so["stale_s"] | 300L;
      if (s.topic.empty() || s.topic.find_first_of("+#") != std::string::npos) {
        error = p.name + ": each source needs an exact MQTT topic (wildcards aren't supported)";
        return false;
      }
      if (find_conv(s.conv) == nullptr) {
        error = p.name + ": unknown conversion '" + s.conv + "'";
        return false;
      }
      if (!std::isfinite(s.mult) || !std::isfinite(s.add) || !std::isfinite(s.cal)) {
        error = p.name + ": conversion / calibration values must be numbers";
        return false;
      }
      if (st < 1 || st > 86400) {
        error = p.name + ": stale timeout must be 1..86400 s";
        return false;
      }
      s.stale_s = static_cast<uint32_t>(st);
      p.sources.push_back(std::move(s));
    }
    out.params.push_back(std::move(p));
  }

  JsonArrayConst rules = root["rules"].as<JsonArrayConst>();
  if (rules.size() > MAX_RULES) {
    error = "Too many rules";
    return false;
  }
  for (JsonObjectConst ro : rules) {
    Rule r;
    r.id = ro["id"] | "";
    r.name = ro["name"] | "";
    r.param = ro["param"] | "";
    std::string cmp = ro["cmp"] | ">";
    r.setpoint = ro["setpoint"] | NAN;
    r.grace_s = ro["grace_s"].isNull() ? -1 : static_cast<int32_t>(ro["grace_s"] | -1L);
    if (!valid_id(r.id)) {
      error = "Rule id '" + r.id + "' must be 1-32 chars of a-z, 0-9, _";
      return false;
    }
    for (const auto &q : out.rules)
      if (q.id == r.id) {
        error = "Duplicate rule id '" + r.id + "'";
        return false;
      }
    if (r.name.empty())
      r.name = r.id;
    bool found = false;
    for (const auto &p : out.params)
      found |= p.id == r.param;
    if (!found) {
      error = r.name + ": unknown parameter '" + r.param + "'";
      return false;
    }
    bool cmp_ok = false;
    for (int i = 0; i < 6; i++)
      if (cmp == CMP_NAMES[i]) {
        r.cmp = static_cast<Compare>(i);
        cmp_ok = true;
      }
    if (!cmp_ok) {
      error = r.name + ": comparison must be one of > >= < <= == !=";
      return false;
    }
    if (!std::isfinite(r.setpoint)) {
      error = r.name + ": set point must be a number";
      return false;
    }
    if (r.grace_s < -1 || r.grace_s > 86400) {
      error = r.name + ": grace must be blank or 0..86400 s";
      return false;
    }
    out.rules.push_back(std::move(r));
  }
  return true;
}

std::string WeatherSafety::serialize_config_(const WeatherConfig &cfg) {
  JsonDocument doc;
  doc["default_grace_s"] = cfg.default_grace_s;
  JsonArray params = doc["params"].to<JsonArray>();
  for (const auto &p : cfg.params) {
    JsonObject po = params.add<JsonObject>();
    po["id"] = p.id;
    po["name"] = p.name;
    po["unit"] = p.unit;
    po["decimals"] = p.decimals;
    po["aggregate"] = AGG_NAMES[static_cast<int>(p.aggregate)];
    po["oc"] = p.oc;
    JsonArray sources = po["sources"].to<JsonArray>();
    for (const auto &s : p.sources) {
      JsonObject so = sources.add<JsonObject>();
      so["topic"] = s.topic;
      so["path"] = s.path;
      so["conv"] = s.conv;
      so["mult"] = s.mult;
      so["add"] = s.add;
      so["cal"] = s.cal;
      so["stale_s"] = s.stale_s;
    }
  }
  JsonArray rules = doc["rules"].to<JsonArray>();
  for (const auto &r : cfg.rules) {
    JsonObject ro = rules.add<JsonObject>();
    ro["id"] = r.id;
    ro["name"] = r.name;
    ro["param"] = r.param;
    ro["cmp"] = CMP_NAMES[static_cast<int>(r.cmp)];
    ro["setpoint"] = r.setpoint;
    if (r.grace_s >= 0)
      ro["grace_s"] = r.grace_s;
    else
      ro["grace_s"] = nullptr;
  }
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string WeatherSafety::meta_json() {
  JsonDocument doc;
  JsonArray convs = doc["conversions"].to<JsonArray>();
  for (const auto &c : CONVERSIONS) {
    JsonObject o = convs.add<JsonObject>();
    o["id"] = c.id;
    o["label"] = c.label;
  }
  JsonArray ocs = doc["oc"].to<JsonArray>();
  for (size_t i = 0; i < sizeof(OC_PROPS) / sizeof(OC_PROPS[0]); i++) {
    JsonObject o = ocs.add<JsonObject>();
    o["id"] = OC_PROPS[i].name;
    o["label"] = OC_NAMES[i];
    o["unit"] = OC_PROPS[i].ascom_unit;
  }
  JsonArray units = doc["units"].to<JsonArray>();
  for (const auto *u : UNITS)
    units.add(u);
  std::string out;
  serializeJson(doc, out);
  return out;
}

// ---------------------------------------------------------------------------
// NVS persistence
// ---------------------------------------------------------------------------

void WeatherSafety::load_from_nvs_() {
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
    ESP_LOGI(TAG, "No saved weather/safety configuration");
    return;
  }
  size_t len = 0;
  std::string json;
  if (nvs_get_blob(h, NVS_KEY, nullptr, &len) == ESP_OK && len > 0) {
    json.resize(len);
    if (nvs_get_blob(h, NVS_KEY, &json[0], &len) != ESP_OK)
      json.clear();
  }
  nvs_close(h);
  if (json.empty())
    return;
  auto cfg = std::make_unique<WeatherConfig>();
  std::string err;
  if (!this->parse_config_(json, *cfg, err)) {
    ESP_LOGE(TAG, "Saved configuration is invalid (%s); starting empty", err.c_str());
    return;
  }
  ESP_LOGI(TAG, "Loaded %u parameters, %u rules", (unsigned) cfg->params.size(), (unsigned) cfg->rules.size());
  this->apply_config_(std::move(cfg), false);
}

void WeatherSafety::save_to_nvs_(const std::string &json) {
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for writing");
    return;
  }
  esp_err_t err = nvs_set_blob(h, NVS_KEY, json.data(), json.size());
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK)
    ESP_LOGE(TAG, "Failed to save configuration (%s)", esp_err_to_name(err));
  else
    ESP_LOGI(TAG, "Configuration saved (%u bytes)", (unsigned) json.size());
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void WeatherSafety::setup() {
  this->node_name_ = App.get_name().c_str();
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char buf[18];
  snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  this->mac_ = buf;
  this->armed_ms_ = millis();
  this->load_from_nvs_();
  this->evaluate_();
}

void WeatherSafety::apply_config_(std::unique_ptr<WeatherConfig> cfg, bool save) {
  std::string json_to_save;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    WeatherConfig previous = std::move(this->cfg_);
    this->cfg_ = std::move(*cfg);
    for (auto &r : this->cfg_.rules) {
      r.param_index = -1;
      for (size_t i = 0; i < this->cfg_.params.size(); i++)
        if (this->cfg_.params[i].id == r.param)
          r.param_index = static_cast<int>(i);
    }
    this->armed_ms_ = millis();

    // Subscribe to any new topics. Subscriptions for removed topics are left in place until the next
    // reboot (their messages are simply ignored); unsubscribing could also drop a subscription that
    // another part of the configuration (e.g. roof/command) relies on.
    auto *mqtt = mqtt::global_mqtt_client;
    for (const auto &p : this->cfg_.params) {
      for (const auto &s : p.sources) {
        if (std::find(this->subscribed_.begin(), this->subscribed_.end(), s.topic) != this->subscribed_.end())
          continue;
        if (mqtt != nullptr) {
          std::string topic = s.topic;
          mqtt->subscribe(topic, [this, topic](const std::string &, const std::string &payload) {
            this->on_message_(topic, payload);
          });
        }
        this->subscribed_.push_back(s.topic);
      }
    }
    if (mqtt != nullptr && mqtt->is_connected())
      this->publish_discovery_(&previous);
    else
      this->discovery_needed_ = true;
    if (save)
      json_to_save = this->serialize_config_(this->cfg_);
  }
  if (save)
    this->save_to_nvs_(json_to_save);
  this->evaluate_();
}

bool WeatherSafety::submit_config(const std::string &json, std::string &error) {
  auto cfg = std::make_unique<WeatherConfig>();
  if (!this->parse_config_(json, *cfg, error))
    return false;
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->pending_cfg_ = std::move(cfg);
  return true;
}

void WeatherSafety::loop() {
  std::unique_ptr<WeatherConfig> pending;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    pending = std::move(this->pending_cfg_);
  }
  if (pending) {
    ESP_LOGI(TAG, "Applying new configuration: %u parameters, %u rules", (unsigned) pending->params.size(),
             (unsigned) pending->rules.size());
    this->apply_config_(std::move(pending), true);
  }

  const uint32_t now = millis();
  auto *mqtt = mqtt::global_mqtt_client;
  bool connected = mqtt != nullptr && mqtt->is_connected();
  bool reconnected = connected && !this->mqtt_was_connected_;
  this->mqtt_was_connected_ = connected;

  if (now - this->last_eval_ms_ >= EVAL_INTERVAL_MS) {
    this->last_eval_ms_ = now;
    this->evaluate_();
  }
  if (connected) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (reconnected) {
      for (auto &p : this->cfg_.params)
        p.published_avail = -1;  // the rest is republished by publish_states_(true)
    }
    if (reconnected || this->discovery_needed_) {
      this->publish_discovery_(nullptr);
      this->discovery_needed_ = false;
    }
    this->publish_states_(reconnected);
  }
}

// ---------------------------------------------------------------------------
// MQTT input + evaluation (main loop)
// ---------------------------------------------------------------------------

void WeatherSafety::on_message_(const std::string &topic, const std::string &payload) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const uint32_t now = millis();
  JsonDocument doc;
  bool parsed = false, parse_ok = false;
  for (auto &p : this->cfg_.params) {
    for (auto &s : p.sources) {
      if (s.topic != topic)
        continue;
      float raw;
      bool ok;
      if (s.path.empty()) {
        ok = parse_text_value(payload, raw);
      } else {
        if (!parsed) {
          parse_ok = !deserializeJson(doc, payload);
          parsed = true;
        }
        ok = parse_ok && extract_path(doc.as<JsonVariantConst>(), s.path, raw);
      }
      if (!ok) {
        ESP_LOGW(TAG, "%s: couldn't read a value from %s%s%s", p.name.c_str(), topic.c_str(),
                 s.path.empty() ? "" : " path ", s.path.c_str());
        continue;
      }
      const ConvDef *c = find_conv(s.conv);
      float mult = s.conv == "custom" ? s.mult : (c ? c->mult : 1.0f);
      float add = s.conv == "custom" ? s.add : (c ? c->add : 0.0f);
      s.value = raw * mult + add + s.cal;
      s.rx_ms = now;
      s.received = true;
    }
  }
}

void WeatherSafety::evaluate_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const uint32_t now = millis();
  std::vector<float> vals;
  for (auto &p : this->cfg_.params) {
    vals.clear();
    bool any_pending = false;
    p.newest_rx_ms = 0;
    bool have_newest = false;
    for (const auto &s : p.sources) {
      if (s.received && now - s.rx_ms <= s.stale_s * 1000UL) {
        vals.push_back(s.value);
        if (!have_newest || static_cast<int32_t>(s.rx_ms - p.newest_rx_ms) > 0) {
          p.newest_rx_ms = s.rx_ms;
          have_newest = true;
        }
      } else if (!s.received && now - this->armed_ms_ < s.stale_s * 1000UL) {
        any_pending = true;
      }
    }
    p.fresh_count = static_cast<int>(vals.size());
    p.valid = !vals.empty();
    p.pending = !p.valid && any_pending;
    p.value = p.valid ? aggregate(vals, p.aggregate) : NAN;
  }

  bool all_safe = !this->cfg_.rules.empty();
  uint32_t max_grace_s = 0;
  std::string reasons;
  for (auto &r : this->cfg_.rules) {
    const Param *p = r.param_index >= 0 ? &this->cfg_.params[r.param_index] : nullptr;
    const uint32_t grace_ms = (r.grace_s >= 0 ? r.grace_s : this->cfg_.default_grace_s) * 1000UL;
    r.grace_remaining_s = 0;
    if (p != nullptr && p->valid) {
      if (compare(p->value, r.cmp, r.setpoint)) {
        r.state = RuleState::UNSAFE;
        r.ever_unsafe = true;
        r.last_unsafe_ms = now;
      } else if (r.ever_unsafe && now - r.last_unsafe_ms < grace_ms) {
        r.state = RuleState::GRACE;
        r.grace_remaining_s = (grace_ms - (now - r.last_unsafe_ms) + 999) / 1000;
        max_grace_s = std::max(max_grace_s, r.grace_remaining_s);
      } else {
        r.state = RuleState::SAFE;
      }
    } else if (p != nullptr && p->pending && !r.ever_unsafe) {
      r.state = RuleState::PENDING;  // waiting for first data after boot / config change
    } else {
      r.state = RuleState::NO_DATA;  // all sources stale: unsafe
      r.ever_unsafe = true;
      r.last_unsafe_ms = now;
    }
    if (r.state != RuleState::SAFE && r.state != RuleState::PENDING) {
      all_safe = false;
      if (!reasons.empty())
        reasons += ", ";
      reasons += r.name;
      if (r.state == RuleState::GRACE)
        reasons += " (grace)";
      else if (r.state == RuleState::NO_DATA)
        reasons += " (no current data)";
    }
  }
  if (this->cfg_.rules.empty())
    reasons = "No safety rules configured";
  if (all_safe != this->safe_) {
    if (all_safe)
      ESP_LOGI(TAG, "Safety monitor: SAFE");
    else
      ESP_LOGW(TAG, "Safety monitor: UNSAFE (%s)", reasons.c_str());
  }
  this->safe_ = all_safe;
  this->grace_remaining_s_ = max_grace_s;
  this->reasons_ = reasons;
}

// ---------------------------------------------------------------------------
// Home Assistant MQTT discovery + state (main loop, mutex held)
// ---------------------------------------------------------------------------

std::string WeatherSafety::node_topic_(const std::string &suffix) const {
  return mqtt::global_mqtt_client->get_topic_prefix() + "/" + suffix;
}

std::string WeatherSafety::device_json_() const {
  std::string mac_plain;
  for (char c : this->mac_)
    if (c != ':')
      mac_plain += c;
  JsonDocument d;
  d["ids"].to<JsonArray>().add(mac_plain);
  JsonArray cns = d["cns"].to<JsonArray>();
  JsonArray pair = cns.add<JsonArray>();
  pair.add("mac");
  pair.add(this->mac_);
  d["name"] = App.get_friendly_name().empty() ? App.get_name().c_str() : App.get_friendly_name().c_str();
  std::string out;
  serializeJson(d, out);
  return out;
}

static void add_availability(JsonDocument &d, const std::string &own_topic) {
  JsonArray av = d["avty"].to<JsonArray>();
  const auto &a = mqtt::global_mqtt_client->get_availability();
  if (!a.topic.empty()) {
    JsonObject o = av.add<JsonObject>();
    o["t"] = a.topic;
    o["pl_avail"] = a.payload_available;
    o["pl_not_avail"] = a.payload_not_available;
  }
  if (!own_topic.empty()) {
    JsonObject o = av.add<JsonObject>();
    o["t"] = own_topic;
  }
  d["avty_mode"] = "all";
}

void WeatherSafety::publish_discovery_(const WeatherConfig *previous) {
  if (this->discovery_mode_ == DiscoveryMode::OFF)
    return;
  auto *mqtt = mqtt::global_mqtt_client;
  std::string prefix = mqtt->get_discovery_info().prefix;
  if (prefix.empty())
    prefix = "homeassistant";
  const std::string node = this->node_name_;
  JsonDocument dev;
  deserializeJson(dev, this->device_json_());

  auto param_cfg_topic = [&](const std::string &id) { return prefix + "/sensor/" + node + "_wx/" + id + "/config"; };
  auto rule_cfg_topic = [&](const std::string &id) {
    return prefix + "/binary_sensor/" + node + "_safety/" + id + "/config";
  };
  const std::string reasons_cfg_topic = prefix + "/sensor/" + node + "_safety/reasons/config";

  // Remove entities that no longer exist
  if (previous != nullptr) {
    for (const auto &old : previous->params) {
      bool keep = false;
      for (const auto &p : this->cfg_.params)
        keep |= p.id == old.id;
      if (!keep)
        mqtt->publish(param_cfg_topic(old.id), std::string(), 0, true);
    }
    for (const auto &old : previous->rules) {
      bool keep = false;
      for (const auto &r : this->cfg_.rules)
        keep |= r.id == old.id;
      if (!keep)
        mqtt->publish(rule_cfg_topic(old.id), std::string(), 0, true);
    }
  }

  if (this->discovery_mode_ == DiscoveryMode::CLEAN) {
    // An empty retained message deletes the earlier one
    for (const auto &p : this->cfg_.params)
      mqtt->publish(param_cfg_topic(p.id), std::string(), 0, true);
    for (const auto &r : this->cfg_.rules)
      mqtt->publish(rule_cfg_topic(r.id), std::string(), 0, true);
    mqtt->publish(reasons_cfg_topic, std::string(), 0, true);
    return;
  }

  for (auto &p : this->cfg_.params) {
    JsonDocument d;
    d["name"] = p.name;
    d["uniq_id"] = node + "_wx_" + p.id;
    d["stat_t"] = this->node_topic_("weather/" + p.id + "/state");
    d["json_attr_t"] = this->node_topic_("weather/" + p.id + "/attr");
    if (!p.unit.empty())
      d["unit_of_meas"] = p.unit;
    const char *dc = ha_device_class(p.unit, p.oc);
    if (dc != nullptr)
      d["dev_cla"] = dc;
    d["stat_cla"] = "measurement";
    d["sug_dsp_prc"] = p.decimals;
    add_availability(d, this->node_topic_("weather/" + p.id + "/avail"));
    d["dev"] = dev.as<JsonObjectConst>();
    std::string out;
    serializeJson(d, out);
    mqtt->publish(param_cfg_topic(p.id), out, 0, true);
    p.published_avail = -1;
    p.published_ms = 0;
  }
  for (auto &r : this->cfg_.rules) {
    JsonDocument d;
    d["name"] = "Safety: " + r.name;
    d["uniq_id"] = node + "_safety_" + r.id;
    d["stat_t"] = this->node_topic_("safety/" + r.id + "/state");
    d["json_attr_t"] = this->node_topic_("safety/" + r.id + "/attr");
    d["dev_cla"] = "safety";  // ON = unsafe
    add_availability(d, "");
    d["dev"] = dev.as<JsonObjectConst>();
    std::string out;
    serializeJson(d, out);
    mqtt->publish(rule_cfg_topic(r.id), out, 0, true);
    r.published_state = -1;
  }
  {
    JsonDocument d;
    d["name"] = "Safety Unsafe Reasons";
    d["uniq_id"] = node + "_safety_reasons";
    d["stat_t"] = this->node_topic_("safety/reasons");
    d["ic"] = "mdi:weather-lightning-rainy";
    add_availability(d, "");
    d["dev"] = dev.as<JsonObjectConst>();
    std::string out;
    serializeJson(d, out);
    mqtt->publish(reasons_cfg_topic, out, 0, true);
    this->published_reasons_ = "\x01";
  }
}

void WeatherSafety::publish_states_(bool force) {
  auto *mqtt = mqtt::global_mqtt_client;
  const uint32_t now = millis();
  for (auto &p : this->cfg_.params) {
    int avail = p.valid ? 1 : 0;
    if (avail != p.published_avail) {
      mqtt->publish(this->node_topic_("weather/" + p.id + "/avail"), std::string(avail ? "online" : "offline"), 0, true);
      p.published_avail = avail;
      force = true;
    }
    if (!p.valid)
      continue;
    float step = 0.5f * std::pow(10.0f, -p.decimals);
    if (force || std::isnan(p.published_value) || std::fabs(p.value - p.published_value) >= step ||
        now - p.published_ms >= REPUBLISH_MS) {
      char buf[24];
      snprintf(buf, sizeof(buf), "%.*f", p.decimals, p.value);
      mqtt->publish(this->node_topic_("weather/" + p.id + "/state"), std::string(buf), 0, true);
      JsonDocument a;
      a["aggregate"] = AGG_NAMES[static_cast<int>(p.aggregate)];
      a["fresh_sources"] = p.fresh_count;
      a["total_sources"] = p.sources.size();
      JsonArray srcs = a["sources"].to<JsonArray>();
      for (const auto &s : p.sources) {
        JsonObject o = srcs.add<JsonObject>();
        o["topic"] = s.topic;
        if (s.received) {
          o["value"] = s.value;
          o["age_s"] = (now - s.rx_ms) / 1000;
        }
        o["stale"] = !(s.received && now - s.rx_ms <= s.stale_s * 1000UL);
      }
      std::string out;
      serializeJson(a, out);
      mqtt->publish(this->node_topic_("weather/" + p.id + "/attr"), out, 0, true);
      p.published_value = p.value;
      p.published_ms = now;
    }
  }
  for (auto &r : this->cfg_.rules) {
    int st = static_cast<int>(r.state);
    if (force || st != r.published_state || now - r.published_ms >= REPUBLISH_MS) {
      bool unsafe = r.state != RuleState::SAFE && r.state != RuleState::PENDING;
      mqtt->publish(this->node_topic_("safety/" + r.id + "/state"), std::string(unsafe ? "ON" : "OFF"), 0, true);
      JsonDocument a;
      a["state"] = STATE_NAMES[st];
      a["parameter"] = r.param;
      a["comparison"] = CMP_NAMES[static_cast<int>(r.cmp)];
      a["setpoint"] = r.setpoint;
      if (r.param_index >= 0 && this->cfg_.params[r.param_index].valid)
        a["value"] = this->cfg_.params[r.param_index].value;
      a["grace_remaining_s"] = r.grace_remaining_s;
      std::string out;
      serializeJson(a, out);
      mqtt->publish(this->node_topic_("safety/" + r.id + "/attr"), out, 0, true);
      r.published_state = st;
      r.published_ms = now;
    }
  }
  std::string reasons = this->reasons_.empty() ? "none" : this->reasons_.substr(0, 250);
  if (force || reasons != this->published_reasons_) {
    mqtt->publish(this->node_topic_("safety/reasons"), reasons, 0, true);
    this->published_reasons_ = reasons;
  }
}

// ---------------------------------------------------------------------------
// HTTP-task API
// ---------------------------------------------------------------------------

std::string WeatherSafety::config_json() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  return this->serialize_config_(this->cfg_);
}

std::string WeatherSafety::status_json() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const uint32_t now = millis();
  JsonDocument doc;
  doc["safe"] = static_cast<bool>(this->safe_);
  doc["reasons"] = this->reasons_;
  doc["mqtt_connected"] = this->mqtt_was_connected_;
  JsonArray params = doc["params"].to<JsonArray>();
  for (const auto &p : this->cfg_.params) {
    JsonObject po = params.add<JsonObject>();
    po["id"] = p.id;
    po["name"] = p.name;
    po["unit"] = p.unit;
    po["decimals"] = p.decimals;
    if (p.valid)
      po["value"] = p.value;
    po["state"] = p.valid ? "ok" : (p.pending ? "pending" : "stale");
    po["fresh"] = p.fresh_count;
    JsonArray srcs = po["sources"].to<JsonArray>();
    for (const auto &s : p.sources) {
      JsonObject o = srcs.add<JsonObject>();
      o["topic"] = s.topic;
      if (s.received) {
        o["value"] = s.value;
        o["age_s"] = (now - s.rx_ms) / 1000;
      }
      if (s.received && now - s.rx_ms <= s.stale_s * 1000UL)
        o["state"] = "fresh";
      else if (!s.received && now - this->armed_ms_ < s.stale_s * 1000UL)
        o["state"] = "pending";
      else
        o["state"] = "stale";
    }
  }
  JsonArray rules = doc["rules"].to<JsonArray>();
  for (const auto &r : this->cfg_.rules) {
    JsonObject ro = rules.add<JsonObject>();
    ro["id"] = r.id;
    ro["name"] = r.name;
    ro["state"] = STATE_NAMES[static_cast<int>(r.state)];
    ro["grace_remaining_s"] = r.grace_remaining_s;
  }
  std::string out;
  serializeJson(doc, out);
  return out;
}

bool WeatherSafety::is_oc_property(const std::string &prop) { return find_oc(prop) != nullptr; }

bool WeatherSafety::oc_value(const std::string &prop, float &value, bool &valid) {
  const OcDef *oc = find_oc(prop);
  if (oc == nullptr)
    return false;
  std::lock_guard<std::mutex> lock(this->mutex_);
  for (const auto &p : this->cfg_.params) {
    if (p.oc != prop)
      continue;
    valid = p.valid;
    float m = 1.0f, a = 0.0f;
    oc_unit_factor(p.unit, oc->ascom_unit, m, a);
    value = p.valid ? p.value * m + a : NAN;
    return true;
  }
  return false;
}

bool WeatherSafety::oc_time_since_update(const std::string &prop, float &seconds, bool &valid) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  const uint32_t now = millis();
  bool mapped = false;
  valid = false;
  uint32_t best_age = 0;
  for (const auto &p : this->cfg_.params) {
    if (p.oc.empty() || (!prop.empty() && p.oc != prop))
      continue;
    mapped = true;
    for (const auto &s : p.sources) {
      if (!s.received)
        continue;
      uint32_t age = now - s.rx_ms;
      if (!valid || age < best_age) {
        best_age = age;
        valid = true;
      }
    }
  }
  seconds = best_age / 1000.0f;
  return mapped;
}

bool WeatherSafety::oc_description(const std::string &prop, std::string &desc) {
  std::lock_guard<std::mutex> lock(this->mutex_);
  for (const auto &p : this->cfg_.params) {
    if (p.oc != prop)
      continue;
    desc = p.name + " (" + AGG_NAMES[static_cast<int>(p.aggregate)] + " of " + std::to_string(p.sources.size()) +
           " MQTT source" + (p.sources.size() == 1 ? "" : "s") + ")";
    return true;
  }
  return false;
}

std::string WeatherSafety::oc_device_state_json() {
  std::string out = "[";
  bool first = true;
  for (size_t i = 0; i < sizeof(OC_PROPS) / sizeof(OC_PROPS[0]); i++) {
    float v;
    bool valid;
    if (!this->oc_value(OC_PROPS[i].name, v, valid) || !valid)
      continue;
    char buf[96];
    snprintf(buf, sizeof(buf), "%s{\"Name\":\"%s\",\"Value\":%.4f}", first ? "" : ",", OC_NAMES[i], v);
    out += buf;
    first = false;
  }
  out += "]";
  return out;
}

}  // namespace esphome::alpaca_dome
