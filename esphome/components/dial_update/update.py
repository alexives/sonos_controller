import esphome.codegen as cg
from esphome.components import update
import esphome.config_validation as cv
from esphome.const import CONF_SOURCE, CONF_VERSION, PLATFORM_ESP32

AUTO_LOAD = ["json"]
DEPENDENCIES = ["dial_art", "network", "ota", "sonos"]

CONF_ART_ID = "art_id"
CONF_SONOS_ID = "sonos_id"

DialUpdate = cg.esphome_ns.namespace("dial_update").class_("DialUpdate", update.UpdateEntity, cg.Component)
DialArt = cg.esphome_ns.namespace("dial_art").class_("DialArt", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)

CONFIG_SCHEMA = cv.All(
    update.update_schema(DialUpdate)
    .extend(
        {
            cv.GenerateID(CONF_ART_ID): cv.use_id(DialArt),
            cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
            cv.Required(CONF_SOURCE): cv.url,
            cv.Required(CONF_VERSION): cv.string_strict,
        }
    )
    .extend(cv.COMPONENT_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
)


async def to_code(config):
    var = await update.new_update(config)
    await cg.register_component(var, config)
    cg.add(var.set_art(await cg.get_variable(config[CONF_ART_ID])))
    cg.add(var.set_sonos(await cg.get_variable(config[CONF_SONOS_ID])))
    cg.add(var.set_source(config[CONF_SOURCE]))
    cg.add(var.set_version(config[CONF_VERSION]))
