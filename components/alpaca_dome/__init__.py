"""ASCOM Alpaca Dome (roll-off roof) server for ESPHome.

Runs a dedicated ESP-IDF HTTP server (default port 11111) implementing the
Alpaca Management API and the IDomeV3 interface (shutter only), plus the
Alpaca UDP discovery responder on port 32227.

All roof motion is delegated to the configured ESPHome switches, so every
interlock defined in YAML (limits, safety, maintenance mode) still applies.
"""

import esphome.codegen as cg
from esphome.components import binary_sensor, socket, switch
from esphome.components.esp32 import include_builtin_idf_component
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PORT

DEPENDENCIES = ["network"]

CONF_DISCOVERY = "discovery"
CONF_OPEN_SWITCH = "open_switch"
CONF_CLOSE_SWITCH = "close_switch"
CONF_OPEN_LIMIT = "open_limit"
CONF_CLOSED_LIMIT = "closed_limit"
CONF_MAINTENANCE_SWITCH = "maintenance_switch"
CONF_SAFE_SENSOR = "safe_sensor"
CONF_FAULT_SENSOR = "fault_sensor"
CONF_DEVICE_NAME = "device_name"
CONF_LOCATION = "location"

alpaca_dome_ns = cg.esphome_ns.namespace("alpaca_dome")
AlpacaDome = alpaca_dome_ns.class_("AlpacaDome", cg.Component)


def _consume_sockets(config):
    # httpd: 1 listener, up to 3 clients, 1 UDP control socket.
    # Discovery responder: 1 UDP socket.
    socket.consume_sockets(1, "alpaca_dome", socket.SocketType.TCP_LISTEN)(config)
    socket.consume_sockets(3, "alpaca_dome")(config)
    udp = 2 if config[CONF_DISCOVERY] else 1
    socket.consume_sockets(udp, "alpaca_dome", socket.SocketType.UDP)(config)
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(AlpacaDome),
            cv.Optional(CONF_PORT, default=11111): cv.port,
            cv.Optional(CONF_DISCOVERY, default=True): cv.boolean,
            cv.Required(CONF_OPEN_SWITCH): cv.use_id(switch.Switch),
            cv.Required(CONF_CLOSE_SWITCH): cv.use_id(switch.Switch),
            cv.Required(CONF_OPEN_LIMIT): cv.use_id(binary_sensor.BinarySensor),
            cv.Required(CONF_CLOSED_LIMIT): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_MAINTENANCE_SWITCH): cv.use_id(switch.Switch),
            cv.Optional(CONF_SAFE_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_FAULT_SENSOR): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_DEVICE_NAME, default="Roll-Off Roof"): cv.string,
            cv.Optional(CONF_LOCATION, default=""): cv.string,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
    _consume_sockets,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_discovery(config[CONF_DISCOVERY]))
    cg.add(var.set_device_name(config[CONF_DEVICE_NAME]))
    cg.add(var.set_location(config[CONF_LOCATION]))

    cg.add(var.set_open_switch(await cg.get_variable(config[CONF_OPEN_SWITCH])))
    cg.add(var.set_close_switch(await cg.get_variable(config[CONF_CLOSE_SWITCH])))
    cg.add(var.set_open_limit(await cg.get_variable(config[CONF_OPEN_LIMIT])))
    cg.add(var.set_closed_limit(await cg.get_variable(config[CONF_CLOSED_LIMIT])))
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
