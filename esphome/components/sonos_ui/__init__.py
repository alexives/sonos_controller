"""The panel's LVGL UI (docs/plans/2026-12-20-mockups.md).

Pages and fonts come from YAML (esphome/ui.yaml); the widgets on the pages
are made in sonos_ui.cpp.
"""

import esphome.codegen as cg
from esphome.components import light, lvgl, online_image, time as time_, web_server_base
from esphome.components.lvgl import defines as lv_defines
from esphome.components.lvgl.lv_validation import lv_font
from esphome.components.lvgl.types import lv_page_t
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TIME_ID, CONF_VERSION

DEPENDENCIES = ["lvgl", "network", "wifi", "sonos", "panel_settings"]
AUTO_LOAD = ["json"]

sonos_ui_ns = cg.esphome_ns.namespace("sonos_ui")
SonosUi = sonos_ui_ns.class_("SonosUi", cg.Component)
LvglComponent = lvgl.lvgl_ns.class_("LvglComponent")
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)
PanelSettings = cg.esphome_ns.namespace("panel_settings").class_("PanelSettings", cg.Component)

# Key: f<size><m|s|b> for Fredoka 500/600/700, n<size> numbers (700),
# d120 the alarm clock digits, i<size> icons.
FONTS = (
    "f14b", "f14m", "f15m", "f16s", "f17m", "f17s", "f18m", "f18s", "f19s", "f20s", "f21s", "f22s",
    "f24s", "f26s", "f28s", "f30s", "f32s", "f36s", "n18", "n20", "d120",
    "i14", "i18", "i20", "i24", "i26", "i34", "i56", "i88",
)
PAGES = ("home", "groups", "favorites", "settings", "setup")

CONF_LVGL_ID = "lvgl_id"
CONF_SONOS_ID = "sonos_id"
CONF_SETTINGS_ID = "settings_id"
CONF_ART = "art"
CONF_PHOTO = "photo"
CONF_FAVORITE_ART = "favorite_art"
CONF_FONTS = "fonts"
CONF_PAGES = "pages"
CONF_DEBUG_WEB = "debug_web"


def _use_lvgl_parts(config):
    # lv_conf.h holds only the LVGL parts that YAML widgets use; the C++
    # widgets need these too. Asked for during validation.
    lv_defines.add_lv_use("label", "bar", "slider", "image", "flex", "font", "qrcode", "canvas")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SonosUi),
            cv.GenerateID(CONF_LVGL_ID): cv.use_id(LvglComponent),
            cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
            cv.GenerateID(CONF_SETTINGS_ID): cv.use_id(PanelSettings),
            cv.Required(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
            cv.Required(CONF_ART): cv.use_id(online_image.image.OnlineImage),
            # The screensaver's photo, 480x800 (fit, so landscape photos get bands).
            cv.Optional(CONF_PHOTO): cv.use_id(online_image.image.OnlineImage),
            cv.Optional(CONF_FAVORITE_ART, default=[]): cv.ensure_list(
                cv.use_id(online_image.image.OnlineImage)
            ),
            cv.Required(CONF_FONTS): cv.Schema({cv.Required(k): lv_font for k in FONTS}),
            cv.Required(CONF_PAGES): cv.Schema({cv.Required(k): cv.use_id(lv_page_t) for k in PAGES}),
            cv.Optional(CONF_VERSION, default=""): cv.string,
            cv.Optional("backlight"): cv.use_id(light.LightState),
            # Development builds only: GET /ui works the pages without touch.
            cv.Optional(CONF_DEBUG_WEB, default=False): cv.boolean,
            cv.OnlyWith(web_server_base.CONF_WEB_SERVER_BASE_ID, "web_server_base"): cv.use_id(
                web_server_base.WebServerBase
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _use_lvgl_parts,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_lvgl(await cg.get_variable(config[CONF_LVGL_ID])))
    cg.add(var.set_sonos(await cg.get_variable(config[CONF_SONOS_ID])))
    cg.add(var.set_settings(await cg.get_variable(config[CONF_SETTINGS_ID])))
    cg.add(var.set_time(await cg.get_variable(config[CONF_TIME_ID])))
    cg.add(var.set_art(await cg.get_variable(config[CONF_ART])))
    if CONF_PHOTO in config:
        cg.add(var.set_photo(await cg.get_variable(config[CONF_PHOTO])))
    for art in config[CONF_FAVORITE_ART]:
        cg.add(var.add_favorite_art(await cg.get_variable(art)))
    for key in FONTS:
        cg.add(var.add_font(key, await cg.get_variable(config[CONF_FONTS][key])))
    for key in PAGES:
        cg.add(var.add_page(await cg.get_variable(config[CONF_PAGES][key])))
    cg.add(var.set_version(config[CONF_VERSION]))
    if "backlight" in config:
        cg.add(var.set_backlight(await cg.get_variable(config["backlight"])))
    if config[CONF_DEBUG_WEB]:
        cg.add_define("USE_SONOS_UI_DEBUG")
        base = await cg.get_variable(config[web_server_base.CONF_WEB_SERVER_BASE_ID])
        cg.add(var.set_debug_base(base))
