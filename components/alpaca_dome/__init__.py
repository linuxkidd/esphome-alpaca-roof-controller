"""ASCOM Alpaca Dome (roll-off roof) server for ESPHome.

Runs a dedicated ESP-IDF HTTP server (default port 11111) implementing the
Alpaca Management API, Dome #0 (IDomeV3, shutter only), ObservingConditions #0
and SafetyMonitor #0, plus the Alpaca UDP discovery responder on port 32227.

Weather parameters and safety rules are configured at runtime from the setup
web page (http://<ip>:<port>/setup), stored in NVS, fed from MQTT, and
published to Home Assistant through MQTT discovery.

The shutter maps onto a single ESPHome cover (e.g. a combined roof + flap
sequence). All motion is delegated to that cover, so every interlock defined
in YAML (limits, safety, maintenance mode) still applies.

ShutterStatus is derived from the cover: OPENING/CLOSING from its current
operation, otherwise position 1.0 = Open, 0.0 = Closed, anything else (or an
active fault sensor) = Error.
"""

import esphome.codegen as cg
from esphome.components import binary_sensor, cover, socket, switch
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    include_builtin_idf_component,
)
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PORT
from esphome.core import CORE

DEPENDENCIES = ["network", "mqtt"]
AUTO_LOAD = ["json"]

CONF_DISCOVERY = "discovery"
CONF_COVER = "cover"
CONF_MAINTENANCE_SWITCH = "maintenance_switch"
CONF_SAFE_SENSOR = "safe_sensor"
CONF_FAULT_SENSOR = "fault_sensor"
CONF_DEVICE_NAME = "device_name"
CONF_LOCATION = "location"
CONF_SETUP_PASSWORD = "setup_password"
CONF_MQTT_DISCOVERY = "mqtt_discovery"

# Persistent HTTP connections: 3 drivers with a couple each, plus a browser (up to 6) on the setup page.
MAX_CONNECTIONS = 12

alpaca_dome_ns = cg.esphome_ns.namespace("alpaca_dome")
AlpacaDome = alpaca_dome_ns.class_("AlpacaDome", cg.Component)
DiscoveryMode = alpaca_dome_ns.enum("DiscoveryMode", is_class=True)


def _consume_sockets(config):
    # httpd: 1 listener, up to MAX_CONNECTIONS clients, 1 UDP control socket.
    # Discovery responder: 1 UDP socket.
    socket.consume_sockets(1, "alpaca_dome", socket.SocketType.TCP_LISTEN)(config)
    socket.consume_sockets(MAX_CONNECTIONS, "alpaca_dome")(config)
    udp = 2 if config[CONF_DISCOVERY] else 1
    socket.consume_sockets(udp, "alpaca_dome", socket.SocketType.UDP)(config)
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(AlpacaDome),
            cv.Optional(CONF_PORT, default=11111): cv.port,
            cv.Optional(CONF_DISCOVERY, default=True): cv.boolean,
            cv.Required(CONF_COVER): cv.use_id(cover.Cover),
            cv.Optional(CONF_MAINTENANCE_SWITCH): cv.use_id(switch.Switch),
            cv.Optional(CONF_SAFE_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_FAULT_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_DEVICE_NAME, default="Roll-Off Roof"): cv.string,
            cv.Optional(CONF_LOCATION, default=""): cv.string,
            cv.Optional(CONF_SETUP_PASSWORD, default=""): cv.string,
            # Home Assistant discovery of the weather/safety entities; same values as mqtt: discovery
            cv.Optional(CONF_MQTT_DISCOVERY, default=True): cv.Any(
                cv.boolean, cv.one_of("CLEAN", upper=True)
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
    _consume_sockets,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_max_connections(MAX_CONNECTIONS))
    cg.add(var.set_discovery(config[CONF_DISCOVERY]))
    cg.add(var.set_device_name(config[CONF_DEVICE_NAME]))
    cg.add(var.set_location(config[CONF_LOCATION]))
    cg.add(var.set_setup_password(config[CONF_SETUP_PASSWORD]))
    discovery = config[CONF_MQTT_DISCOVERY]
    if discovery == "CLEAN":
        mode = DiscoveryMode.CLEAN
    else:
        mode = DiscoveryMode.ON if discovery else DiscoveryMode.OFF
    cg.add(var.set_mqtt_discovery(mode))

    cg.add(var.set_cover(await cg.get_variable(config[CONF_COVER])))
    if CONF_MAINTENANCE_SWITCH in config:
        cg.add(
            var.set_maintenance_switch(
                await cg.get_variable(config[CONF_MAINTENANCE_SWITCH])
            )
        )
    if CONF_SAFE_SENSOR in config:
        cg.add(var.set_safe_sensor(await cg.get_variable(config[CONF_SAFE_SENSOR])))
    if CONF_FAULT_SENSOR in config:
        cg.add(var.set_fault_sensor(await cg.get_variable(config[CONF_FAULT_SENSOR])))

    include_builtin_idf_component("esp_http_server")
    # Device-wide limit (IDF default 16), shared with the web server, API and MQTT, and counting
    # connections still in TIME_WAIT. When it is reached lwIP drops connections to make room.
    add_idf_sdkconfig_option("CONFIG_LWIP_MAX_ACTIVE_TCP", 32)

    # With ESPHome's web server present, serve GET /alpaca-setup on it (port 80) as a redirect
    # to this component's setup page. web/setup_link.js links there.
    if "web_server_base" in CORE.loaded_integrations:
        cg.add_define("USE_ALPACA_WEB_LINK")
