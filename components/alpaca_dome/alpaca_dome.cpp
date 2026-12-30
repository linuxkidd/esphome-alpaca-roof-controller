#include "alpaca_dome.h"
#include "web_ui.h"

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"

#include <lwip/sockets.h>

#ifdef USE_ALPACA_WEB_LINK
#include "esphome/components/network/util.h"
#include "esphome/components/web_server_base/web_server_base.h"
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace esphome::alpaca_dome {

static const char *const TAG = "alpaca_dome";

static constexpr uint16_t DISCOVERY_PORT = 32227;
static constexpr const char *DRIVER_VERSION = "1.1.0";
static constexpr size_t MAX_BODY_LEN = 2048;
static constexpr size_t MAX_CONFIG_LEN = 32768;
static constexpr uint32_t PENDING_HOLD_MS = 2000;

// ASCOM / Alpaca error numbers
static constexpr int ERR_NOT_IMPLEMENTED = 0x400;
static constexpr int ERR_INVALID_VALUE = 0x401;
static constexpr int ERR_VALUE_NOT_SET = 0x402;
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

static std::string fmt_float(float v) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%.4f", v);
  return buf;
}

static std::string base64_decode(const std::string &in) {
  static const std::string chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = -8;
  for (char c : in) {
    if (c == '=')
      break;
    size_t pos = chars.find(c);
    if (pos == std::string::npos)
      continue;
    val = (val << 6) + static_cast<int>(pos);
    bits += 6;
    if (bits >= 0) {
      out += static_cast<char>((val >> bits) & 0xFF);
      bits -= 8;
    }
  }
  return out;
}

struct DeviceInfo {
  const char *type;  // lower-case Alpaca device type
  const char *type_name;
  int interface_version;
  const char *description;
  const char *driver_info;
  const char *uid_prefix;
};
static const DeviceInfo DEVICES[3] = {
    {"dome", "Dome", 3, "ESPHome roll-off roof controller (roof + flap)",
     "ESPHome alpaca_dome component, roll-off roof (shutter only)", "esphome-alpaca-dome-"},
    {"observingconditions", "ObservingConditions", 2, "ESPHome weather from MQTT sources",
     "ESPHome alpaca_dome component, MQTT-fed observing conditions", "esphome-alpaca-oc-"},
    {"safetymonitor", "SafetyMonitor", 3, "ESPHome safety monitor (rules on MQTT weather data)",
     "ESPHome alpaca_dome component, rule-based safety monitor", "esphome-alpaca-sm-"},
};

#ifdef USE_ALPACA_WEB_LINK
// GET /alpaca-setup on ESPHome's own web server (port 80) -> redirect to this component's setup page,
// on the same host the browser used. Lets web/setup_link.js link there without knowing the port.
class SetupRedirectHandler : public AsyncWebHandler {
 public:
  explicit SetupRedirectHandler(uint16_t port) : port_(port) {}
  bool canHandle(AsyncWebServerRequest *request) const override {
    if (request->method() != HTTP_GET)
      return false;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);
    return url.size() == 13 && memcmp(url.c_str(), "/alpaca-setup", 13) == 0;
  }
  void handleRequest(AsyncWebServerRequest *request) override {
    std::string host = request->get_header("Host").value_or("");
    // Strip any port from the Host header (keep IPv6 literals in brackets intact)
    size_t colon = host.rfind(':');
    if (colon != std::string::npos && host.find(']', colon) == std::string::npos)
      host.resize(colon);
    if (host.empty()) {
      char buf[network::USE_ADDRESS_BUFFER_SIZE];
      host = network::get_use_address_to(buf);
    }
    request->redirect("http://" + host + ":" + std::to_string(this->port_) + "/setup");
  }

 protected:
  uint16_t port_;
};
#endif

// ---------------------------------------------------------------------------
// Component lifecycle
// ---------------------------------------------------------------------------

void AlpacaDome::setup() {
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char hex[13];
  snprintf(hex, sizeof(hex), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  this->unique_id_ = hex;

  this->weather_.setup();

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = this->port_;
  config.ctrl_port = this->port_;  // must differ from other httpd instances (ESPHome web server uses the default)
  // Alpaca clients poll over persistent connections, several per client (one or more per driver). When
  // the pool is full, LRU purge closes the longest-idle session without checking whether a request is
  // already waiting on it; the client sees a connection reset and may drop the driver. So the pool must
  // be big enough that purging is only a last resort, and dead peers are reaped by TCP keep-alive.
  config.max_open_sockets = this->max_connections_;
  config.lru_purge_enable = true;
  config.keep_alive_enable = true;
  config.keep_alive_idle = 60;
  config.keep_alive_interval = 10;
  config.keep_alive_count = 3;
  config.stack_size = 8192;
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

  httpd_uri_t post_uri = get_uri;
  post_uri.method = HTTP_POST;
  httpd_register_uri_handler(this->server_, &post_uri);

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

#ifdef USE_ALPACA_WEB_LINK
  if (web_server_base::global_web_server_base != nullptr)
    web_server_base::global_web_server_base->add_handler(new SetupRedirectHandler(this->port_));  // NOLINT
#endif

  this->update_snapshot_();
}

void AlpacaDome::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Alpaca Dome:\n"
                "  Port: %u (max %u connections)\n"
                "  Discovery: %s\n"
                "  Device name: %s\n"
                "  Devices: Dome #0, ObservingConditions #0, SafetyMonitor #0\n"
                "  Setup page: http://<ip>:%u/setup (%s)",
                this->port_, this->max_connections_, this->discovery_fd_ >= 0 ? "listening on 32227" : "off",
                this->device_name_.c_str(), this->port_,
                this->setup_password_.empty() ? "NO PASSWORD" : "password protected");
  if (this->setup_password_.empty())
    ESP_LOGW(TAG, "No setup_password set: anyone on the network can change the safety configuration!");
}

void AlpacaDome::loop() {
  this->weather_.loop();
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
        this->cover_->make_call().set_command_open().perform();
        break;
      case Command::CLOSE:
        ESP_LOGI(TAG, "Alpaca: CloseShutter");
        this->cover_->make_call().set_command_close().perform();
        break;
      case Command::STOP:
        ESP_LOGI(TAG, "Alpaca: Abort");
        this->cover_->make_call().set_command_stop().perform();
        break;
    }
  }
}

void AlpacaDome::update_snapshot_() {
  bool fault = this->fault_sensor_ != nullptr && this->fault_sensor_->state;

  int s;
  if (this->cover_->current_operation == cover::COVER_OPERATION_OPENING) {
    s = SHUTTER_OPENING;
  } else if (this->cover_->current_operation == cover::COVER_OPERATION_CLOSING) {
    s = SHUTTER_CLOSING;
  } else if (fault) {
    s = SHUTTER_ERROR;
  } else if (this->cover_->position == cover::COVER_OPEN) {
    s = SHUTTER_OPEN;
  } else if (this->cover_->position == cover::COVER_CLOSED) {
    s = SHUTTER_CLOSED;
  } else {
    s = SHUTTER_ERROR;  // stopped part-way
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

bool AlpacaDome::check_auth_(httpd_req_t *req) {
  if (this->setup_password_.empty())
    return true;
  size_t len = httpd_req_get_hdr_value_len(req, "Authorization");
  if (len > 0 && len < 512) {
    std::string hdr(len + 1, '\0');
    if (httpd_req_get_hdr_value_str(req, "Authorization", &hdr[0], len + 1) == ESP_OK) {
      hdr.resize(len);
      if (hdr.rfind("Basic ", 0) == 0) {
        std::string creds = base64_decode(hdr.substr(6));
        size_t colon = creds.find(':');
        if (colon != std::string::npos && creds.substr(colon + 1) == this->setup_password_)
          return true;
      }
    }
  }
  httpd_resp_set_status(req, "401 Unauthorized");
  httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Roof Controller Setup\"");
  httpd_resp_set_type(req, "text/plain");
  httpd_resp_send(req, "Authentication required", HTTPD_RESP_USE_STRLEN);
  return false;
}

static esp_err_t read_body(httpd_req_t *req, std::string &body) {
  body.assign(req->content_len, '\0');
  size_t received = 0;
  while (received < req->content_len) {
    int r = httpd_req_recv(req, &body[received], req->content_len - received);
    // Includes HTTPD_SOCK_ERR_TIMEOUT (nothing received for recv_wait_timeout, 5 s): the server is
    // single-threaded, so waiting longer for a stalled client would block every other one.
    if (r <= 0)
      return ESP_FAIL;
    received += r;
  }
  return ESP_OK;
}

static esp_err_t send_json(httpd_req_t *req, const std::string &json, const char *status = "200 OK") {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, json.c_str(), json.size());
}

esp_err_t AlpacaDome::handle_request_(httpd_req_t *req) {
  const bool is_put = req->method == HTTP_PUT;
  const bool is_post = req->method == HTTP_POST;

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

  // ----- Weather / safety configuration API (JSON) -----
  if (path.rfind("/weather/api/", 0) == 0) {
    if (path == "/weather/api/meta" && !is_put && !is_post)
      return send_json(req, WeatherSafety::meta_json());
    if (path == "/weather/api/status" && !is_put && !is_post)
      return send_json(req, this->weather_.status_json());
    if (path == "/weather/api/config") {
      if (!this->check_auth_(req))
        return ESP_OK;
      if (is_post) {
        if (req->content_len > MAX_CONFIG_LEN)
          return send_json(req, "{\"error\":\"Configuration too large\"}", "400 Bad Request");
        std::string body;
        if (read_body(req, body) != ESP_OK)
          return ESP_FAIL;
        std::string error;
        if (!this->weather_.submit_config(body, error))
          return send_json(req, "{\"error\":" + json_str(error) + "}", "400 Bad Request");
        return send_json(req, "{\"ok\":true}");
      }
      if (!is_put)
        return send_json(req, this->weather_.config_json());
    }
    return this->send_http_error_(req, "404 Not Found", "Not found");
  }
  if (is_post)
    return this->send_http_error_(req, "405 Method Not Allowed", "POST is only used by the configuration API");

  Params params;
  parse_form(query, params);
  if (is_put) {
    // Alpaca PUT parameters are sent as application/x-www-form-urlencoded in the body.
    if (req->content_len > MAX_BODY_LEN)
      return this->send_http_error_(req, "400 Bad Request", "Request body too large");
    std::string body;
    if (read_body(req, body) != ESP_OK)
      return ESP_FAIL;
    parse_form(body, params);
  }

  uint32_t ctid = parse_uint32(find_param(params, "clienttransactionid"));

  if (path.rfind("/management/", 0) == 0) {
    if (is_put)
      return this->send_http_error_(req, "400 Bad Request", "Management API supports GET only");
    return this->handle_management_(req, path, ctid);
  }

  // ----- Setup pages -----
  if (path == "/setup/v1/safetymonitor/0/setup" || path == "/setup/v1/observingconditions/0/setup" ||
      path == "/weather") {
    if (is_put)
      return this->send_http_error_(req, "400 Bad Request", "Setup supports GET only");
    if (!this->check_auth_(req))
      return ESP_OK;
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, WEATHER_UI_HTML, HTTPD_RESP_USE_STRLEN);
  }
  if (path == "/setup" || path == "/setup/v1/dome/0/setup" || path == "/") {
    if (is_put)
      return this->send_http_error_(req, "400 Bad Request", "Setup supports GET only");
    std::string html = "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + this->device_name_ +
                       "</title><style>body{font:15px system-ui,sans-serif;margin:2em}</style></head><body><h1>" +
                       this->device_name_ +
                       "</h1><p>ESPHome Alpaca roll-off roof controller.</p><ul>"
                       "<li>Dome #0: roof + flap (configured in the ESPHome YAML)</li>"
                       "<li><a href=\"/setup/v1/safetymonitor/0/setup\">Weather &amp; safety configuration</a> "
                       "(ObservingConditions #0, SafetyMonitor #0)</li></ul></body></html>";
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, html.c_str(), html.size());
  }

  // ----- Device API: /api/v1/<type>/<number>/<method> -----
  static const char *const API_PREFIX = "/api/v1/";
  if (path.rfind(API_PREFIX, 0) == 0) {
    std::string rest = path.substr(strlen(API_PREFIX));
    size_t s1 = rest.find('/');
    std::string type = rest.substr(0, s1);
    int dev = -1;
    for (int i = 0; i < 3; i++)
      if (type == DEVICES[i].type)
        dev = i;
    if (dev < 0)
      return this->send_http_error_(req, "400 Bad Request", "Unsupported device type: " + type);
    if (s1 == std::string::npos)
      return this->send_http_error_(req, "400 Bad Request", "Missing device number");
    size_t s2 = rest.find('/', s1 + 1);
    std::string devnum = rest.substr(s1 + 1, s2 == std::string::npos ? std::string::npos : s2 - s1 - 1);
    if (devnum != "0")
      return this->send_http_error_(req, "400 Bad Request",
                                    std::string(DEVICES[dev].type_name) + " device number " + devnum + " does not exist");
    if (s2 == std::string::npos || s2 + 1 >= rest.size())
      return this->send_http_error_(req, "400 Bad Request", "Missing method name");
    std::string method = rest.substr(s2 + 1);

    bool handled = false;
    esp_err_t r = this->handle_common_(req, dev, is_put, method, params, ctid, handled);
    if (handled)
      return r;
    switch (dev) {
      case DEV_DOME:
        return this->handle_dome_(req, is_put, method, params, ctid);
      case DEV_OC:
        return this->handle_oc_(req, is_put, method, params, ctid);
      default:
        return this->handle_sm_(req, is_put, method, params, ctid);
    }
  }

  if (path.rfind("/api/", 0) == 0)
    return this->send_http_error_(req, "400 Bad Request", "Unsupported API version");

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
    std::string v = "[";
    for (int i = 0; i < 3; i++) {
      if (i)
        v += ',';
      v += "{\"DeviceName\":" + json_str(this->device_label_(i)) + ",\"DeviceType\":\"" + DEVICES[i].type_name +
           "\",\"DeviceNumber\":0,\"UniqueID\":" + json_str(DEVICES[i].uid_prefix + this->unique_id_) + "}";
    }
    v += "]";
    return this->send_alpaca_(req, ctid, v);
  }
  return this->send_http_error_(req, "400 Bad Request", "Unknown management endpoint");
}

std::string AlpacaDome::device_label_(int dev) const {
  switch (dev) {
    case DEV_DOME:
      return this->device_name_;
    case DEV_OC:
      return this->device_name_ + " Weather";
    default:
      return this->device_name_ + " Safety Monitor";
  }
}

esp_err_t AlpacaDome::handle_common_(httpd_req_t *req, int dev, bool is_put, const std::string &method,
                                     const Params &params, uint32_t ctid, bool &handled) {
  handled = true;
  auto ok = [&](const std::string &value = "") { return this->send_alpaca_(req, ctid, value); };
  const DeviceInfo &info = DEVICES[dev];
  if (!is_put) {
    if (method == "connected")
      return ok(json_bool(this->connected_[dev]));
    if (method == "connecting")
      return ok("false");
    if (method == "description")
      return ok(json_str(info.description));
    if (method == "driverinfo")
      return ok(json_str(info.driver_info));
    if (method == "driverversion")
      return ok(json_str(DRIVER_VERSION));
    if (method == "interfaceversion")
      return ok(std::to_string(info.interface_version));
    if (method == "name")
      return ok(json_str(this->device_label_(dev)));
    if (method == "supportedactions")
      return ok("[]");
  } else {
    if (method == "connected") {
      bool v;
      if (!parse_bool(find_param(params, "connected"), v))
        return this->send_http_error_(req, "400 Bad Request", "Missing or invalid Connected parameter");
      this->connected_[dev] = v;
      return ok();
    }
    if (method == "connect") {
      this->connected_[dev] = true;
      return ok();
    }
    if (method == "disconnect") {
      this->connected_[dev] = false;
      return ok();
    }
    if (method == "action")
      return this->send_alpaca_(req, ctid, "", ERR_ACTION_NOT_IMPLEMENTED, "No custom actions are supported");
    if (method == "commandblind" || method == "commandbool" || method == "commandstring")
      return this->send_alpaca_(req, ctid, "", ERR_NOT_IMPLEMENTED, method + " is not implemented");
  }
  handled = false;
  return ESP_OK;
}

esp_err_t AlpacaDome::handle_dome_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                                   uint32_t ctid) {
  auto ok = [&](const std::string &value = "") { return this->send_alpaca_(req, ctid, value); };
  auto err = [&](int num, const std::string &msg) { return this->send_alpaca_(req, ctid, "", num, msg); };
  auto not_impl = [&]() { return err(ERR_NOT_IMPLEMENTED, method + " is not implemented by this roll-off roof"); };

  const int shutter = this->shutter_state_.load();
  const bool moving = shutter == SHUTTER_OPENING || shutter == SHUTTER_CLOSING;

  if (!is_put) {
    if (method == "devicestate") {
      std::string v = "[{\"Name\":\"ShutterStatus\",\"Value\":" + std::to_string(shutter) +
                      "},{\"Name\":\"Slewing\",\"Value\":" + json_bool(moving) +
                      "},{\"Name\":\"AtHome\",\"Value\":false},{\"Name\":\"AtPark\",\"Value\":false}]";
      return ok(v);
    }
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

  // Stopping is always honoured, connected or not.
  if (method == "abortslew") {
    this->queue_command_(Command::STOP);
    return ok();
  }

  if (method == "openshutter" || method == "closeshutter") {
    if (!this->connected_[DEV_DOME])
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

esp_err_t AlpacaDome::handle_oc_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                                 uint32_t ctid) {
  auto ok = [&](const std::string &value = "") { return this->send_alpaca_(req, ctid, value); };
  auto err = [&](int num, const std::string &msg) { return this->send_alpaca_(req, ctid, "", num, msg); };

  if (!is_put) {
    if (method == "averageperiod")
      return ok("0.0");
    if (method == "devicestate")
      return ok(this->weather_.oc_device_state_json());
    if (WeatherSafety::is_oc_property(method)) {
      float v;
      bool valid;
      if (!this->weather_.oc_value(method, v, valid))
        return err(ERR_NOT_IMPLEMENTED, method + " is not configured");
      if (!valid)
        return err(ERR_VALUE_NOT_SET, method + ": no current data (all sources stale)");
      return ok(fmt_float(v));
    }
    if (method == "sensordescription" || method == "timesincelastupdate") {
      const std::string *name_p = find_param(params, "sensorname");
      std::string name = name_p ? to_lower(*name_p) : "";
      if (method == "sensordescription") {
        if (!WeatherSafety::is_oc_property(name))
          return err(ERR_INVALID_VALUE, "Unknown SensorName '" + (name_p ? *name_p : std::string()) + "'");
        std::string desc;
        if (!this->weather_.oc_description(name, desc))
          return err(ERR_NOT_IMPLEMENTED, name + " is not configured");
        return ok(json_str(desc));
      }
      if (!name.empty() && !WeatherSafety::is_oc_property(name))
        return err(ERR_INVALID_VALUE, "Unknown SensorName '" + (name_p ? *name_p : std::string()) + "'");
      float secs;
      bool valid;
      if (!this->weather_.oc_time_since_update(name, secs, valid))
        return err(ERR_NOT_IMPLEMENTED, (name.empty() ? std::string("No sensors are") : name + " is") + " configured");
      if (!valid)
        return err(ERR_VALUE_NOT_SET, "No data received yet");
      return ok(fmt_float(secs));
    }
    return this->send_http_error_(req, "400 Bad Request", "Unknown GET method: " + method);
  }

  if (method == "averageperiod") {
    const std::string *v = find_param(params, "averageperiod");
    char *end = nullptr;
    float period = v ? strtof(v->c_str(), &end) : NAN;
    if (v == nullptr || end == nullptr || *end != '\0' || !std::isfinite(period))
      return this->send_http_error_(req, "400 Bad Request", "Missing or invalid AveragePeriod parameter");
    if (period != 0.0f)
      return err(ERR_INVALID_VALUE, "Only AveragePeriod = 0 (instantaneous values) is supported");
    return ok();
  }
  if (method == "refresh")
    return ok();
  return this->send_http_error_(req, "400 Bad Request", "Unknown PUT method: " + method);
}

esp_err_t AlpacaDome::handle_sm_(httpd_req_t *req, bool is_put, const std::string &method, const Params &params,
                                 uint32_t ctid) {
  auto ok = [&](const std::string &value = "") { return this->send_alpaca_(req, ctid, value); };
  if (!is_put) {
    // ASCOM: IsSafe must be false while not connected.
    const bool safe = this->connected_[DEV_SM] && this->weather_.is_safe();
    if (method == "issafe")
      return ok(json_bool(safe));
    if (method == "devicestate")
      return ok(std::string("[{\"Name\":\"IsSafe\",\"Value\":") + json_bool(safe) + "}]");
  }
  return this->send_http_error_(req, "400 Bad Request", "Unknown " + std::string(is_put ? "PUT" : "GET") +
                                                            " method: " + method);
}

}  // namespace esphome::alpaca_dome
