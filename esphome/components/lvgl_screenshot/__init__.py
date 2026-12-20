"""GET /screenshot: the LVGL screen as a BMP, for remote layout checks.

    lvgl_screenshot:
      pages: [page_home, page_training, ...]   # ?page=N picks pages[N-1]
                                               # ?top gives LVGL's top layer
"""

import esphome.codegen as cg
from esphome.components import web_server_base
from esphome.components.lvgl import defines as df
from esphome.components.lvgl.types import lv_page_t
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["lvgl", "network"]
AUTO_LOAD = ["web_server_base"]

CONF_PAGES = "pages"

lvgl_screenshot_ns = cg.esphome_ns.namespace("lvgl_screenshot")
LvglScreenshot = lvgl_screenshot_ns.class_("LvglScreenshot", cg.Component)


def _use_snapshot(config):
    # lv_conf.h is written at the end of the lvgl to_code; ask for the
    # snapshot module during validation so it is there in time.
    df.add_lv_use("snapshot")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(LvglScreenshot),
            cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(
                web_server_base.WebServerBase
            ),
            cv.Optional(CONF_PAGES, default=[]): cv.ensure_list(cv.use_id(lv_page_t)),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
    _use_snapshot,
)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    for page_id in config[CONF_PAGES]:
        page = await cg.get_variable(page_id)
        cg.add(var.add_page(page))
