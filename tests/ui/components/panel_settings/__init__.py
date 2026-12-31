"""Test version of panel_settings: plain values in RAM that a test sets, no web
page. ../../parts has the tests of the real one."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

AUTO_LOAD = ["web_server_base"]

CONF_DEFAULT_ROOM = "default_room"

PanelSettings = cg.esphome_ns.namespace("panel_settings").class_("PanelSettings", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(PanelSettings),
        cv.Optional(CONF_DEFAULT_ROOM, default=""): cv.string,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_default_room(config[CONF_DEFAULT_ROOM]))
