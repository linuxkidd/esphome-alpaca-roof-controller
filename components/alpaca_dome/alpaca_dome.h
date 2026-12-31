#pragma once

#include "esphome/core/component.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/cover/cover.h"
#include "esphome/components/switch/switch.h"
#include "weather_safety.h"

#include <esp_http_server.h>

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace esphome::alpaca_dome {

// ASCOM ShutterState values
enum ShutterState : int {
  SHUTTER_OPEN = 0,
  SHUTTER_CLOSED = 1,
  SHUTTER_OPENING = 2,
  SHUTTER_CLOSING = 3,
  SHUTTER_ERROR = 4,
};

enum class Command : uint8_t { OPEN, CLOSE, STOP };

// Alpaca devices served by this component (each is device number 0 of its type)
enum DeviceIndex : int { DEV_DOME = 0, DEV_OC = 1, DEV_SM = 2 };

using Params = std::vector<std::pair<std::string, std::string>>;  // lower-cased key, decoded value

class AlpacaDome : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }

  void set_port(uint16_t port) { this->port_ = port; }
  void set_max_connections(uint8_t max_connections) { this->max_connections_ = max_connections; }
  void set_discovery(bool discovery) { this->discovery_ = discovery; }
  void set_device_name(const std::string &name) { this->device_name_ = name; }
  void set_location(const std::string &location) { this->location_ = location; }
  void set_cover(cover::Cover *c) { this->cover_ = c; }
  void set_maintenance_switch(switch_::Switch *s) { this->maintenance_switch_ = s; }
  void set_safe_sensor(binary_sensor::BinarySensor *s) { this->safe_sensor_ = s; }
  void set_fault_sensor(binary_sensor::BinarySensor *s) { this->fault_sensor_ = s; }
  void set_mqtt_discovery(DiscoveryMode mode) { this->weather_.set_discovery_mode(mode); }
  void set_setup_password(const std::string &pw) { this->setup_password_ = pw; }

  /// Result of the runtime-configured safety rules (also the Alpaca SafetyMonitor IsSafe).
  bool is_safe() const { return this->weather_.is_safe(); }
  /// Seconds left on the longest return-to-safe countdown currently running, 0 if none.
  uint32_t grace_remaining_s() const { return this->weather_.grace_remaining_s(); }

 protected:
  // --- HTTP (runs on the httpd task, NOT the ESPHome main loop) ---
  static esp_err_t http_handler_(httpd_req_t *req);
  esp_err_t handle_request_(httpd_req_t *req);
  esp_err_t handle_common_(httpd_req_t *req, int dev, bool is_put, const std::string &method, const Params &params,
                           uint32_t ctid, bool &handled);
  esp_err_t handle_dome_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                         uint32_t ctid);
  esp_err_t handle_oc_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                       uint32_t ctid);
  esp_err_t handle_sm_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                       uint32_t ctid);
  bool check_auth_(httpd_req_t *req);
  std::string device_label_(int dev) const;
  esp_err_t handle_management_(httpd_req_t *req, const std::string &path, uint32_t ctid);
  esp_err_t send_alpaca_(httpd_req_t *req, uint32_t ctid, const std::string &value_json, int error_number = 0,
                         const std::string &error_message = "");
  esp_err_t send_http_error_(httpd_req_t *req, const char *status, const std::string &message);

  // Shutter commands are queued here and executed in loop() on the main thread.
  void queue_command_(Command cmd);
  void process_commands_();
  void update_snapshot_();
  void poll_discovery_();

  // Configuration
  uint16_t port_{11111};
  uint8_t max_connections_{12};
  bool discovery_{true};
  std::string device_name_;
  std::string location_;
  std::string unique_id_;  // MAC hex; each device prefixes its own type
  std::string setup_password_;
  WeatherSafety weather_;
  cover::Cover *cover_{nullptr};
  switch_::Switch *maintenance_switch_{nullptr};
  binary_sensor::BinarySensor *safe_sensor_{nullptr};
  binary_sensor::BinarySensor *fault_sensor_{nullptr};

  httpd_handle_t server_{nullptr};
  int discovery_fd_{-1};

  std::mutex cmd_mutex_;
  std::vector<Command> cmd_queue_;

  // State snapshot written by loop(), read by the httpd task.
  std::atomic<int> shutter_state_{SHUTTER_ERROR};
  std::atomic<bool> maintenance_state_{false};
  std::atomic<bool> safe_state_{true};
  // After a command is accepted, report the expected moving state until the switch catches up
  // (ASCOM requires ShutterStatus to read Opening/Closing as soon as Open/CloseShutter returns).
  std::atomic<int> pending_state_{-1};
  std::atomic<uint32_t> pending_until_{0};

  std::atomic<bool> connected_[3]{};
  std::atomic<uint32_t> server_transaction_id_{0};
};

}  // namespace esphome::alpaca_dome
