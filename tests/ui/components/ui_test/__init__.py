"""Runs the checks in ui_test.cpp against the real UI, then ends the process:
exit code 0 when all pass."""

import esphome.codegen as cg
from esphome.components import binary_sensor, sensor
from esphome.components.snapshot import Snapshot
from esphome.components.test_touch.touchscreen import TestTouch
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["lvgl", "sonos", "sonos_dial_ui"]

UiTest = cg.esphome_ns.namespace("ui_test").class_("UiTest", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(UiTest),
        cv.GenerateID("sonos_id"): cv.use_id(SonosComponent),
        cv.Required("display"): cv.use_id(Snapshot),
        cv.Required("touch"): cv.use_id(TestTouch),
        cv.Required("ring"): cv.use_id(sensor.Sensor),
        cv.Required("press"): cv.use_id(binary_sensor.BinarySensor),
    }
).extend(cv.COMPONENT_SCHEMA)


# Our own components: run.py reads their line counts with gcov.
COVERAGE_FLAGS = [
    "--coverage",
    "-fprofile-update=atomic",
    "-fprofile-filter-files=.*/components/(sonos|sonos_ui|sonos_dial_ui|panel_settings|dial_art|lvgl_screenshot)/.*",
]


async def to_code(config):
    for flag in COVERAGE_FLAGS:
        cg.add_build_flag(flag)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_sonos(await cg.get_variable(config["sonos_id"])))
    for key in ("display", "touch", "ring", "press"):
        cg.add(getattr(var, f"set_{key}")(await cg.get_variable(config[key])))
