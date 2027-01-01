"""Test version of dial_art: it has no picture, so the UI draws its colored
tiles, until a test gives it one. ../../parts has the tests of the real one."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["lvgl"]

DialArt = cg.esphome_ns.namespace("dial_art").class_("DialArt", cg.Component)

CONFIG_SCHEMA = cv.Schema({cv.GenerateID(): cv.declare_id(DialArt)}).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
