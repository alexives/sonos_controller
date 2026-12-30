"""Test version of web_server_base. sonos_dial_ui names its class for GET /ui,
which this build does not have."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CONF_WEB_SERVER_BASE_ID = "web_server_base_id"

WebServerBase = cg.esphome_ns.namespace("web_server_base").class_("WebServerBase")

CONFIG_SCHEMA = cv.Schema({cv.GenerateID(): cv.declare_id(WebServerBase)})


async def to_code(config):
    cg.new_Pvariable(config[CONF_ID])
