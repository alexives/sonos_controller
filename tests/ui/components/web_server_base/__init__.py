"""Test version of web_server_base: it listens on no port, and a test gives it
requests (web_server_base.h)."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CONF_WEB_SERVER_BASE_ID = "web_server_base_id"

WebServerBase = cg.esphome_ns.namespace("web_server_base").class_("WebServerBase")

CONFIG_SCHEMA = cv.Schema({cv.GenerateID(): cv.declare_id(WebServerBase)})


async def to_code(config):
    cg.new_Pvariable(config[CONF_ID])
