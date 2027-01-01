"""Test versions of what our components use of the chip: the headers are in
../../chip, the code is here. chip.h and test_web.h say what a test can set."""

from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv

CONFIG_SCHEMA = cv.Schema({})

# Calls that go to the code here instead (the linker's --wrap), as the
# compiler names them. A call that is not there any more is no error of the
# linker: the tests in ../../parts/chip.cpp notice it.
WRAPPED = (
    "_ZN7esphome6millisEv",  # millis()
    "_ZN7esphome9millis_64Ev",  # millis_64()
    "_ZNK7esphome4host21HostPreferenceBackend4saveEPKhm",  # save(const uint8_t *, size_t)
    "_ZNK7esphome4host21HostPreferenceBackend4loadEPhm",  # load(uint8_t *, size_t)
    "_ZN7esphome4host15HostPreferences4syncEv",  # sync()
    "_ZN7esphome11Application11safe_rebootEv",  # App.safe_reboot()
    "getaddrinfo",
)


async def to_code(config):
    # First, so that they go before the headers of ESPHome.
    chip = Path(__file__).parents[2] / "chip"
    for folder in (chip, chip / "instead"):
        cg.add_build_flag(f"-I{folder}")
    for name in WRAPPED:
        cg.add_build_flag(f"-Wl,--wrap={name}")
