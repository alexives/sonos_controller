"""Panel settings in NVS: password, sign-in token, default room, return
timeout, hidden rooms and favorites. The web settings page is in
web_settings.{h,cpp}.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["sonos"]

CONF_SONOS_ID = "sonos_id"

panel_settings_ns = cg.esphome_ns.namespace("panel_settings")
PanelSettings = panel_settings_ns.class_("PanelSettings", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(PanelSettings),
        cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_sonos(await cg.get_variable(config[CONF_SONOS_ID])))
