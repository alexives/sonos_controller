"""Test version of wifi for the host platform, which has none. The UI only asks
if the setup AP is on, and for its name and password."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_USE_ADDRESS

# ESPHome itself reads use_address from the config of wifi.
CONFIG_SCHEMA = cv.Schema({cv.Optional(CONF_USE_ADDRESS, default="127.0.0.1"): cv.string})


async def to_code(config):
    cg.add_global(cg.RawStatement('#include "esphome/components/wifi/wifi_component.h"'))


def check_placeholder_credentials(config):
    """ESPHome calls this before each compile."""
