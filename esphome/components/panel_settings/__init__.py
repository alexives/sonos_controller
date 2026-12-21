"""Panel settings in NVS and the web settings page (GET / on the panel).

    panel_settings:
      version: ${version}
      wifi_ap: true       # the setup AP takes the panel's name and password
      update_id: firmware_update   # automatic updates (release)
      dial: true          # the M5 Dial: its own settings, and less RAM
"""

import esphome.codegen as cg
from esphome.components import web_server_base
from esphome.components.esphome.ota import ESPHomeOTAComponent
from esphome.components.logger import request_log_listener
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_VERSION

DEPENDENCIES = ["sonos", "network"]
AUTO_LOAD = ["web_server_base"]

CONF_SONOS_ID = "sonos_id"
CONF_WIFI_AP = "wifi_ap"
CONF_DIAL = "dial"
CONF_OTA_ID = "ota_id"
CONF_UPDATE_ID = "update_id"

panel_settings_ns = cg.esphome_ns.namespace("panel_settings")
PanelSettings = panel_settings_ns.class_("PanelSettings", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)
UpdateEntity = cg.esphome_ns.namespace("update").class_("UpdateEntity")


def _log_listener(config):
    request_log_listener()
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(PanelSettings),
            cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
            cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
            cv.Optional(CONF_VERSION, default=""): cv.string,
            cv.Optional(CONF_WIFI_AP, default=False): cv.boolean,
            cv.Optional(CONF_DIAL, default=False): cv.boolean,
            cv.Optional(CONF_OTA_ID): cv.use_id(ESPHomeOTAComponent),
            cv.Optional(CONF_UPDATE_ID): cv.use_id(UpdateEntity),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _log_listener,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_sonos(await cg.get_variable(config[CONF_SONOS_ID])))
    cg.add(var.set_base(await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])))
    cg.add(var.set_version(config[CONF_VERSION]))
    cg.add(var.set_wifi_ap(config[CONF_WIFI_AP]))
    cg.add(var.set_dial(config[CONF_DIAL]))
    if CONF_OTA_ID in config:
        cg.add(var.set_ota(await cg.get_variable(config[CONF_OTA_ID])))
    if CONF_UPDATE_ID in config:
        cg.add(var.set_update(await cg.get_variable(config[CONF_UPDATE_ID])))
