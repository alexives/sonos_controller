"""Album art for the M5 Dial, which has no PSRAM.

Downloads run on their own task and decode the file while it arrives (JPEG or
PNG, any size) to a 96 px picture. The home art is one picture in RAM. The
favorites art is kept in a flash partition and drawn from there, so it needs
no RAM and no wait for HTTPS.
"""

import esphome.codegen as cg
from esphome.components import esp32, runtime_image
import esphome.config_validation as cv
from esphome.const import CONF_ID, PLATFORM_ESP32, PLATFORM_HOST
from esphome.core import CORE

DEPENDENCIES = ["network", "lvgl"]
AUTO_LOAD = ["runtime_image"]

CONF_BACKGROUND = "background"

dial_art_ns = cg.esphome_ns.namespace("dial_art")
DialArt = dial_art_ns.class_("DialArt", cg.Component)

# The name and sizes in dial_art.cpp. 704 KB for one download (a 3000 px
# JPEG), then 20 KB for each of 41 pictures. Another size: flash over USB.
PARTITION = "dial_art"
PARTITION_SIZE = 704 * 1024 + 41 * 20 * 1024

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DialArt),
            # The page color behind the rounded corners.
            cv.Optional(CONF_BACKGROUND, default=0x0E1433): cv.hex_uint32_t,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    # The host platform is for tests/ui, which has its own HTTP client and flash.
    cv.only_on([PLATFORM_ESP32, PLATFORM_HOST]),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_background(config[CONF_BACKGROUND]))
    # ESPHome's version of JPEGDEC. PNG files have png_small.cpp.
    runtime_image.enable_format("JPEG")
    if CORE.is_esp32:
        esp32.request_http_client()
        esp32.require_certificate_bundle()
        # art_http.cpp has its own connection, which can stop at any time.
        esp32.include_builtin_idf_component("tcp_transport")
        esp32.add_idf_sdkconfig_option("CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT", True)
        esp32.add_partition(PARTITION, "data", 0x80, PARTITION_SIZE)
