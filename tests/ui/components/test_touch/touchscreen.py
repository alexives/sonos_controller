import esphome.codegen as cg
from esphome.components import touchscreen
import esphome.config_validation as cv
from esphome.const import CONF_ID

TestTouch = cg.esphome_ns.namespace("test_touch").class_("TestTouch", touchscreen.Touchscreen)

CONFIG_SCHEMA = touchscreen.TOUCHSCREEN_SCHEMA.extend({cv.GenerateID(): cv.declare_id(TestTouch)})


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await touchscreen.register_touchscreen(var, config)
