"""Firmware updates for the M5 Dial from the manifest of a release.

    update:
      - platform: dial_update
        id: firmware_update
        name: Firmware
        source: https://<owner>.github.io/<repo>/manifest.json
        version: ${version}

As ESPHome's http_request update, which the Panel has, with the same manifest.
But the Dial has little RAM and one screen: a press stops the check, the
Sonos task waits while TLS needs its RAM, and an install has its own task, so
that the screen shows how far it is.
"""

import esphome.config_validation as cv
from esphome.const import PLATFORM_HOST

AUTO_LOAD = ["json"]

# Without the platform there is nothing to set up: only tests/ui does that.
CONFIG_SCHEMA = cv.All(cv.Schema({}), cv.only_on([PLATFORM_HOST]))


async def to_code(config):
    pass
