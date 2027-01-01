"""Test builds only (dial-fake.yaml, panel-fake.yaml): every speaker is a fake one on a computer
that runs tests/fake_speakers.cpp. No real speaker is found or contacted."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["sonos"]

CONF_HOST = "host"
CONF_SONOS_ID = "sonos_id"

SonosFake = cg.esphome_ns.namespace("sonos_fake").class_("SonosFake", cg.Component)
SonosComponent = cg.esphome_ns.namespace("sonos").class_("SonosComponent", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SonosFake),
        cv.GenerateID(CONF_SONOS_ID): cv.use_id(SonosComponent),
        # The address of the computer.
        cv.Required(CONF_HOST): cv.ipv4address,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # The test hooks of the sonos component (http.h).
    cg.add_build_flag("-DSONOS_FAKE_NETWORK")
    sonos = await cg.get_variable(config[CONF_SONOS_ID])
    var = cg.new_Pvariable(config[CONF_ID], sonos, str(config[CONF_HOST]))
    await cg.register_component(var, config)
