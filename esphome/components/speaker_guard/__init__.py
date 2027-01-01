"""Test builds only (panel-guard.yaml, dial-guard.yaml): commands go only to the
speakers on a list. The rules are in guard.cpp."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["sonos"]

CONF_KEEP_QUEUE = "keep_queue"
CONF_SONOS_ID = "sonos_id"
CONF_SPEAKERS = "speakers"

SpeakerGuard = cg.esphome_ns.namespace("speaker_guard").class_("SpeakerGuardComponent", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)

# The two lists are checked on the device: with a fault in one of them, no
# speaker is permitted, and the log says why.
CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SpeakerGuard),
        cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
        # "<ID>@<address>", with a comma between them.
        cv.Required(CONF_SPEAKERS): cv.string,
        # IDs with a comma between them, or "none".
        cv.Required(CONF_KEEP_QUEUE): cv.string,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # The test hooks of the sonos component (http.h).
    cg.add_build_flag("-DSONOS_SPEAKER_GUARD")
    sonos = await cg.get_variable(config[CONF_SONOS_ID])
    var = cg.new_Pvariable(config[CONF_ID], sonos, config[CONF_SPEAKERS], config[CONF_KEEP_QUEUE])
    await cg.register_component(var, config)
