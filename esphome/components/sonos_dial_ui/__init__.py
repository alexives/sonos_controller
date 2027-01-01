"""The UI of the M5 Dial: one room, a ring, a press and swipes
with no lists.

Fonts and the one empty page come from YAML (esphome/dial-ui.yaml); the
widgets are made in sonos_dial_ui.cpp.
"""

import esphome.codegen as cg
from esphome.components import binary_sensor, light, lvgl, sensor, time as time_, web_server_base
from esphome.components.lvgl import defines as lv_defines
from esphome.components.lvgl.lv_validation import lv_font
from esphome.components.lvgl.types import lv_page_t
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TIME_ID

DEPENDENCIES = ["lvgl", "network", "wifi", "sonos", "panel_settings", "dial_art"]

sonos_dial_ui_ns = cg.esphome_ns.namespace("sonos_dial_ui")
SonosDialUi = sonos_dial_ui_ns.class_("SonosDialUi", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)
PanelSettings = cg.esphome_ns.namespace("panel_settings").class_("PanelSettings", cg.Component)
DialUpdate = cg.esphome_ns.namespace("dial_update").class_("DialUpdate", cg.Component)
DialArt = cg.esphome_ns.namespace("dial_art").class_("DialArt", cg.Component)

# m/s/b = Fredoka 500/600/700; n = digits only; i = icons.
FONTS = (
    "f14m", "f15m", "f15s", "f18s", "f19s", "f20s", "f22s",
    "n13", "n16", "n50", "n56", "n62", "i16", "i24", "i48",
)

CONF_SONOS_ID = "sonos_id"
CONF_SETTINGS_ID = "settings_id"
CONF_ART_ID = "art_id"
CONF_PAGE = "page"
CONF_RING = "ring"
CONF_PRESS = "press"
CONF_BACKLIGHT = "backlight"
CONF_FONTS = "fonts"
CONF_DEBUG_WEB = "debug_web"
CONF_UPDATE_ID = "update_id"


def _use_lvgl_parts(config):
    # lv_conf.h holds only the LVGL parts that YAML widgets use.
    lv_defines.add_lv_use("label", "image", "arc", "font", "qrcode", "canvas")
    # LVGL scales an RGB565 image (the side art) only with this one on;
    # without it the pixels are garbage.
    lv_defines.add_define("LV_DRAW_SW_SUPPORT_RGB565A8", "1")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SonosDialUi),
            cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
            cv.GenerateID(CONF_SETTINGS_ID): cv.use_id(PanelSettings),
            cv.GenerateID(CONF_ART_ID): cv.use_id(DialArt),
            cv.Required(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
            cv.Required(CONF_PAGE): cv.use_id(lv_page_t),
            cv.Required(CONF_RING): cv.use_id(sensor.Sensor),
            cv.Required(CONF_PRESS): cv.use_id(binary_sensor.BinarySensor),
            cv.Required(CONF_BACKLIGHT): cv.use_id(light.LightState),
            cv.Required(CONF_FONTS): cv.Schema({cv.Required(k): lv_font for k in FONTS}),
            # Release builds: the screen shows an install.
            cv.Optional(CONF_UPDATE_ID): cv.use_id(DialUpdate),
            # Development builds only: GET /ui works the UI and reads the
            # screen without a hand on the Dial (tools/dialshot.py).
            cv.Optional(CONF_DEBUG_WEB, default=False): cv.boolean,
            cv.GenerateID(web_server_base.CONF_WEB_SERVER_BASE_ID): cv.use_id(
                web_server_base.WebServerBase
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _use_lvgl_parts,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    for key, setter in (
        (CONF_SONOS_ID, var.set_sonos),
        (CONF_SETTINGS_ID, var.set_settings),
        (CONF_ART_ID, var.set_art),
        (CONF_TIME_ID, var.set_time),
        (CONF_PAGE, var.set_page),
        (CONF_RING, var.set_ring),
        (CONF_PRESS, var.set_press),
        (CONF_BACKLIGHT, var.set_backlight),
    ):
        cg.add(setter(await cg.get_variable(config[key])))
    for key in FONTS:
        cg.add(var.add_font(key, await cg.get_variable(config[CONF_FONTS][key])))
    if CONF_UPDATE_ID in config:
        update = await cg.get_variable(config[CONF_UPDATE_ID])
        cg.add(var.set_updating(cg.RawExpression(f"[]() {{ return {update}->installing(); }}")))
    if config[CONF_DEBUG_WEB]:
        cg.add_define("USE_SONOS_DIAL_UI_DEBUG")
        base = await cg.get_variable(config[web_server_base.CONF_WEB_SERVER_BASE_ID])
        cg.add(var.set_debug_base(base))
