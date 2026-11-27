#include "alpaca_dome.h"

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"

#include <lwip/sockets.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace esphome::alpaca_dome {

static const char *const TAG = "alpaca_dome";

static constexpr uint16_t DISCOVERY_PORT = 32227;
static constexpr int INTERFACE_VERSION = 3;  // IDomeV3
static constexpr const char *DRIVER_VERSION = "1.0.0";
static constexpr size_t MAX_BODY_LEN = 2048;
static constexpr uint32_t PENDING_HOLD_MS = 2000;

// ASCOM / Alpaca error numbers
static constexpr int ERR_NOT_IMPLEMENTED = 0x400;
static constexpr int ERR_NOT_CONNECTED = 0x407;
static constexpr int ERR_INVALID_OPERATION = 0x40B;
static constexpr int ERR_ACTION_NOT_IMPLEMENTED = 0x40C;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

static std::string to_lower(std::string s) {
  for (auto &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

static std::string url_decode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); i++) {
    char c = in[i];
    if (c == '+') {
      out += ' ';
    } else if (c == '%' && i + 2 < in.size() && std::isxdigit(static_cast<unsigned char>(in[i + 1])) &&
               std::isxdigit(static_cast<unsigned char>(in[i + 2]))) {
      char hex[3] = {in[i + 1], in[i + 2], 0};
      out += static_cast<char>(std::strtol(hex, nullptr, 16));
      i += 2;
    } else {
      out += c;
    }
  }
  return out;
}

static void parse_form(const std::string &s, Params &out) {
  size_t start = 0;
  while (start <= s.size()) {
    size_t end = s.find('&', start);
    if (end == std::string::npos)
      end = s.size();
    std::string pair = s.substr(start, end - start);
    if (!pair.empty()) {
      size_t eq = pair.find('=');
      std::string key = url_decode(pair.substr(0, eq));
      std::string val = eq == std::string::npos ? "" : url_decode(pair.substr(eq + 1));
      out.emplace_back(to_lower(key), val);
    }
    start = end + 1;
  }
}

// Alpaca parameter names are case-insensitive.
static const std::string *find_param(const Params &params, const char *lower_key) {
  for (const auto &p : params) {
    if (p.first == lower_key)
      return &p.second;
  }
  return nullptr;
}

// ClientID / ClientTransactionID: invalid or missing values are treated as 0.
static uint32_t parse_uint32(const std::string *s) {
  if (s == nullptr || s->empty())
    return 0;
  char *end = nullptr;
  unsigned long v = std::strtoul(s->c_str(), &end, 10);
  if (end == nullptr || *end != '\0' || s->c_str()[0] == '-')
    return 0;
  return static_cast<uint32_t>(v);
}

static bool parse_bool(const std::string *s, bool &out) {
  if (s == nullptr)
    return false;
  std::string v = to_lower(*s);
  if (v == "true") {
    out = true;
    return true;
  }
  if (v == "false") {
    out = false;
    return true;
  }
  return false;
}

static std::string json_str(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += c;
        }
    }
  }
  out += '"';
  return out;
}

static const char *json_bool(bool b) { return b ? "true" : "false"; }

static bool time_reached(uint32_t deadline) { return static_cast<int32_t>(millis() - deadline) >= 0; }

// ---------------------------------------------------------------------------
// Component lifecycle
// ---------------------------------------------------------------------------

void AlpacaDome::setup() {
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char uid[48];
  snprintf(uid, sizeof(uid), "esphome-alpaca-dome-%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
           mac[5]);
  this->unique_id_ = uid;

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = this->port_;
  config.ctrl_port = this->port_;  // must differ from other httpd instances (ESPHome web server uses the default)
  config.max_open_sockets = 3;
  config.lru_purge_enable = true;
  config.stack_size = 6144;
  config.uri_match_fn = httpd_uri_match_wildcard;

  if (httpd_start(&this->server_, &config) != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start Alpaca HTTP server on port %u", this->port_);
    this->mark_failed();
    return;
  }

  httpd_uri_t get_uri = {};
  get_uri.uri = "/*";
  get_uri.method = HTTP_GET;
  get_uri.handler = AlpacaDome::http_handler_;
  get_uri.user_ctx = this;
  httpd_register_uri_handler(this->server_, &get_uri);

  httpd_uri_t put_uri = get_uri;
  put_uri.method = HTTP_PUT;
  httpd_register_uri_handler(this->server_, &put_uri);

  if (this->discovery_) {
    int fd = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
      ESP_LOGW(TAG, "Discovery: socket() failed (errno %d)", errno);
    } else {
      int one = 1;
      lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
      lwip_setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
      struct sockaddr_in addr = {};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(DISCOVERY_PORT);
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
      if (lwip_bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        ESP_LOGW(TAG, "Discovery: bind() to %u failed (errno %d)", DISCOVERY_PORT, errno);
        lwip_close(fd);
      } else {
        lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        this->discovery_fd_ = fd;
      }
    }
  }

  this->update_snapshot_();
}

void AlpacaDome::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Alpaca Dome:\n"
                "  Port: %u\n"
                "  Discovery: %s\n"
                "  Device name: %s\n"
                "  Unique ID: %s",
                this->port_, this->discovery_fd_ >= 0 ? "listening on 32227" : "off", this->device_name_.c_str(),
                this->unique_id_.c_str());
}

void AlpacaDome::loop() {
  this->process_commands_();
  this->update_snapshot_();
  if (this->discovery_fd_ >= 0)
    this->poll_discovery_();
}

void AlpacaDome::queue_command_(Command cmd) {
  std::lock_guard<std::mutex> lock(this->cmd_mutex_);
  this->cmd_queue_.push_back(cmd);
}

void AlpacaDome::process_commands_() {
  std::vector<Command> cmds;
  {
    std::lock_guard<std::mutex> lock(this->cmd_mutex_);
    if (this->cmd_queue_.empty())
      return;
    cmds.swap(this->cmd_queue_);
  }
  for (auto cmd : cmds) {
    switch (cmd) {
      case Command::OPEN:
        ESP_LOGI(TAG, "Alpaca: OpenShutter");
        this->open_switch_->turn_on();
        break;
      case Command::CLOSE:
        ESP_LOGI(TAG, "Alpaca: CloseShutter");
        this->close_switch_->turn_on();
        break;
      case Command::STOP:
        ESP_LOGI(TAG, "Alpaca: Abort");
        this->open_switch_->turn_off();
        this->close_switch_->turn_off();
        break;
    }
  }
}

void AlpacaDome::update_snapshot_() {
  bool open_lim = this->open_limit_->state;
  bool closed_lim = this->closed_limit_->state;
  bool fault = this->fault_sensor_ != nullptr && this->fault_sensor_->state;

  int s;
  if (this->open_switch_->state) {
    s = SHUTTER_OPENING;
  } else if (this->close_switch_->state) {
    s = SHUTTER_CLOSING;
  } else if (fault || (open_lim && closed_lim)) {
    s = SHUTTER_ERROR;
  } else if (open_lim) {
    s = SHUTTER_OPEN;
  } else if (closed_lim) {
    s = SHUTTER_CLOSED;
  } else {
    s = SHUTTER_ERROR;  // stopped between limits
  }

  int pending = this->pending_state_.load();
  if (pending >= 0) {
    if (s == pending || time_reached(this->pending_until_.load())) {
      this->pending_state_ = -1;
    } else {
      s = pending;
    }
  }

  this->shutter_state_ = s;
  this->open_limit_state_ = open_lim;
  this->closed_limit_state_ = closed_lim;
  this->maintenance_state_ = this->maintenance_switch_ != nullptr && this->maintenance_switch_->state;
  this->safe_state_ = this->safe_sensor_ == nullptr || this->safe_sensor_->state;
}

void AlpacaDome::poll_discovery_() {
  char buf[64];
  struct sockaddr_in from = {};
  socklen_t from_len = sizeof(from);
  int n = lwip_recvfrom(this->discovery_fd_, buf, sizeof(buf) - 1, 0, reinterpret_cast<struct sockaddr *>(&from),
                        &from_len);
  if (n <= 0)
    return;
  buf[n] = 0;
  if (strncmp(buf, "alpacadiscovery1", 16) != 0)
    return;
  char reply[32];
  int len = snprintf(reply, sizeof(reply), "{\"AlpacaPort\":%u}", this->port_);
  lwip_sendto(this->discovery_fd_, reply, len, 0, reinterpret_cast<struct sockaddr *>(&from), from_len);
}

// ---------------------------------------------------------------------------
// HTTP handling (httpd task)
// ---------------------------------------------------------------------------

esp_err_t AlpacaDome::http_handler_(httpd_req_t *req) {
  return static_cast<AlpacaDome *>(req->user_ctx)->handle_request_(req);
}

esp_err_t AlpacaDome::send_alpaca_(httpd_req_t *req, uint32_t ctid, const std::string &value_json, int error_number,
                                   const std::string &error_message) {
  std::string out = "{";
  if (!value_json.empty() && error_number == 0) {
    out += "\"Value\":";
    out += value_json;
    out += ',';
  }
  out += "\"ClientTransactionID\":" + std::to_string(ctid);
  out += ",\"ServerTransactionID\":" + std::to_string(++this->server_transaction_id_);
  out += ",\"ErrorNumber\":" + std::to_string(error_number);
  out += ",\"ErrorMessage\":" + json_str(error_message);
  out += '}';
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, out.c_str(), out.size());
}

esp_err_t AlpacaDome::send_http_error_(httpd_req_t *req, const char *status, const std::string &message) {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, message.c_str(), message.size());
}

esp_err_t AlpacaDome::handle_request_(httpd_req_t *req) {
  const bool is_put = req->method == HTTP_PUT;

  std::string uri = req->uri;
  std::string query;
  size_t qpos = uri.find('?');
  if (qpos != std::string::npos) {
    query = uri.substr(qpos + 1);
    uri.resize(qpos);
  }
  std::string path = to_lower(uri);
  while (path.size() > 1 && path.back() == '/')
    path.pop_back();

  Params params;
  parse_form(query, params);
  if (is_put) {
    // Alpaca PUT parameters are sent as application/x-www-form-urlencoded in the body.
    if (req->content_len > MAX_BODY_LEN)
      return this->send_http_error_(req, "400 Bad Request", "Request body too large");
    std::string body(req->content_len, '\0');
    size_t received = 0;
    while (received < req->content_len) {
      int r = httpd_req_recv(req, &body[received], req->content_len - received);
      if (r == HTTPD_SOCK_ERR_TIMEOUT)
        continue;
      if (r <= 0)
        return ESP_FAIL;
      received += r;
    }
    parse_form(body, params);
  }

  uint32_t ctid = parse_uint32(find_param(params, "clienttransactionid"));

  if (path.rfind("/management/", 0) == 0) {
    if (is_put)
      return this->send_http_error_(req, "400 Bad Request", "Management API supports GET only");
    return this->handle_management_(req, path, ctid);
  }

  if (path == "/setup" || path == "/setup/v1/dome/0/setup") {
    if (is_put)
      return this->send_http_error_(req, "400 Bad Request", "Setup supports GET only");
    std::string html = "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + this->device_name_ +
                       "</title></head><body><h1>" + this->device_name_ +
                       "</h1><p>ESPHome Alpaca roll-off roof. Configuration is managed in the ESPHome YAML.</p></body>"
                       "</html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, html.c_str(), html.size());
  }

  static const char *const DOME_PREFIX = "/api/v1/dome/";
  if (path.rfind(DOME_PREFIX, 0) == 0) {
    std::string rest = path.substr(strlen(DOME_PREFIX));
    size_t slash = rest.find('/');
    std::string devnum = rest.substr(0, slash);
    if (devnum != "0")
      return this->send_http_error_(req, "400 Bad Request", "Dome device number " + devnum + " does not exist");
    if (slash == std::string::npos || slash + 1 >= rest.size())
      return this->send_http_error_(req, "400 Bad Request", "Missing method name");
    return this->handle_dome_(req, is_put, rest.substr(slash + 1), params, ctid);
  }

  if (path.rfind("/api/", 0) == 0)
    return this->send_http_error_(req, "400 Bad Request", "Unsupported device type or API version");

  return this->send_http_error_(req, "404 Not Found", "Not found");
}

esp_err_t AlpacaDome::handle_management_(httpd_req_t *req, const std::string &path, uint32_t ctid) {
  if (path == "/management/apiversions")
    return this->send_alpaca_(req, ctid, "[1]");
  if (path == "/management/v1/description") {
    const auto &fname = App.get_friendly_name().empty() ? App.get_name() : App.get_friendly_name();
    std::string v = "{\"ServerName\":" + json_str(std::string(fname.c_str(), fname.size())) +
                    ",\"Manufacturer\":\"ESPHome\",\"ManufacturerVersion\":" + json_str(ESPHOME_VERSION) +
                    ",\"Location\":" + json_str(this->location_) + "}";
    return this->send_alpaca_(req, ctid, v);
  }
  if (path == "/management/v1/configureddevices") {
    std::string v = "[{\"DeviceName\":" + json_str(this->device_name_) +
                    ",\"DeviceType\":\"Dome\",\"DeviceNumber\":0,\"UniqueID\":" + json_str(this->unique_id_) + "}]";
    return this->send_alpaca_(req, ctid, v);
  }
  return this->send_http_error_(req, "400 Bad Request", "Unknown management endpoint");
}

esp_err_t AlpacaDome::handle_dome_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                                   uint32_t ctid) {
  auto ok = [&](const std::string &value = "") { return this->send_alpaca_(req, ctid, value); };
  auto err = [&](int num, const std::string &msg) { return this->send_alpaca_(req, ctid, "", num, msg); };
  auto not_impl = [&]() { return err(ERR_NOT_IMPLEMENTED, method + " is not implemented by this roll-off roof"); };

  const int shutter = this->shutter_state_.load();
  const bool moving = shutter == SHUTTER_OPENING || shutter == SHUTTER_CLOSING;

  if (!is_put) {
    // ----- Common properties -----
    if (method == "connected")
      return ok(json_bool(this->connected_));
    if (method == "connecting")
      return ok("false");
    if (method == "description")
      return ok(json_str("ESPHome roll-off roof controller"));
    if (method == "driverinfo")
      return ok(json_str("ESPHome alpaca_dome component, roll-off roof (shutter only)"));
    if (method == "driverversion")
      return ok(json_str(DRIVER_VERSION));
    if (method == "interfaceversion")
      return ok(std::to_string(INTERFACE_VERSION));
    if (method == "name")
      return ok(json_str(this->device_name_));
    if (method == "supportedactions")
      return ok("[]");
    if (method == "devicestate") {
      std::string v = "[{\"Name\":\"ShutterStatus\",\"Value\":" + std::to_string(shutter) +
                      "},{\"Name\":\"Slewing\",\"Value\":" + json_bool(moving) +
                      "},{\"Name\":\"AtHome\",\"Value\":false},{\"Name\":\"AtPark\",\"Value\":false}]";
      return ok(v);
    }

    // ----- Dome properties -----
    if (method == "shutterstatus")
      return ok(std::to_string(shutter));
    if (method == "slewing")
      return ok(json_bool(moving));
    if (method == "cansetshutter")
      return ok("true");
    if (method == "athome" || method == "atpark" || method == "slaved" || method == "canfindhome" ||
        method == "canpark" || method == "cansetaltitude" || method == "cansetazimuth" || method == "cansetpark" ||
        method == "canslave" || method == "cansyncazimuth")
      return ok("false");
    if (method == "altitude" || method == "azimuth")
      return not_impl();

    return this->send_http_error_(req, "400 Bad Request", "Unknown GET method: " + method);
  }

  // ----- PUT methods -----
  if (method == "connected") {
    bool v;
    if (!parse_bool(find_param(params, "connected"), v))
      return this->send_http_error_(req, "400 Bad Request", "Missing or invalid Connected parameter");
    this->connected_ = v;
    return ok();
  }
  if (method == "connect") {
    this->connected_ = true;
    return ok();
  }
  if (method == "disconnect") {
    this->connected_ = false;
    return ok();
  }
  if (method == "action")
    return err(ERR_ACTION_NOT_IMPLEMENTED, "No custom actions are supported");
  if (method == "commandblind" || method == "commandbool" || method == "commandstring")
    return not_impl();

  // Stopping is always honoured, connected or not.
  if (method == "abortslew") {
    this->queue_command_(Command::STOP);
    return ok();
  }

  if (method == "openshutter" || method == "closeshutter") {
    if (!this->connected_)
      return err(ERR_NOT_CONNECTED, "Not connected");
    if (this->maintenance_state_)
      return err(ERR_INVALID_OPERATION, "Maintenance mode is on: remote roof commands are disabled");

    const bool open = method == "openshutter";
    if (open) {
      if (!this->safe_state_)
        return err(ERR_INVALID_OPERATION, "Safety monitor reports unsafe conditions: roof will not open");
      if (shutter == SHUTTER_OPEN || shutter == SHUTTER_OPENING)
        return ok();  // already there / already going there
    } else {
      if (shutter == SHUTTER_CLOSED || shutter == SHUTTER_CLOSING)
        return ok();
    }
    if (this->open_limit_state_ && this->closed_limit_state_)
      return err(ERR_INVALID_OPERATION, "Both limit switches are active: check the roof sensors");

    this->pending_until_ = millis() + PENDING_HOLD_MS;
    this->pending_state_ = open ? SHUTTER_OPENING : SHUTTER_CLOSING;
    this->shutter_state_ = open ? SHUTTER_OPENING : SHUTTER_CLOSING;
    this->queue_command_(open ? Command::OPEN : Command::CLOSE);
    return ok();
  }

  if (method == "slaved") {
    bool v;
    if (!parse_bool(find_param(params, "slaved"), v))
      return this->send_http_error_(req, "400 Bad Request", "Missing or invalid Slaved parameter");
    if (v)
      return not_impl();
    return ok();
  }

  if (method == "findhome" || method == "park" || method == "setpark" || method == "slewtoaltitude" ||
      method == "slewtoazimuth" || method == "synctoazimuth")
    return not_impl();

  return this->send_http_error_(req, "400 Bad Request", "Unknown PUT method: " + method);
}

}  // namespace esphome::alpaca_dome
