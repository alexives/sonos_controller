"""Sonos control over UPnP (port 1400), with no Home Assistant.

The protocol core (http, xml, soap, discovery, topology, didl, services, gena)
is plain C++ shared with the Mac test program in tools/sonosctl. This file and
sonos_component.{h,cpp} are the thin ESPHome layer: a worker task that finds
the speakers, reads their state, keeps the event subscriptions and runs queued
commands.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["network"]

CONF_DISCOVERY_INTERVAL = "discovery_interval"
CONF_EVENT_PORT = "event_port"
CONF_POLL_INTERVAL = "poll_interval"
CONF_TASK_STACK_SIZE = "task_stack_size"

sonos_ns = cg.esphome_ns.namespace("sonos")
SonosComponent = sonos_ns.class_("SonosComponent", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SonosComponent),
        # Full discovery runs at boot, then at this interval. Topology events
        # keep the room list current between runs.
        cv.Optional(
            CONF_DISCOVERY_INTERVAL, default="5min"
        ): cv.positive_time_period_milliseconds,
        # Port of the NOTIFY server that receives UPnP events.
        cv.Optional(CONF_EVENT_PORT, default=1401): cv.port,
        # State poll for groups whose event subscription failed.
        cv.Optional(
            CONF_POLL_INTERVAL, default="10s"
        ): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_TASK_STACK_SIZE, default=16384): cv.int_range(
            min=8192, max=65536
        ),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_discovery_interval(config[CONF_DISCOVERY_INTERVAL]))
    cg.add(var.set_event_port(config[CONF_EVENT_PORT]))
    cg.add(var.set_poll_interval(config[CONF_POLL_INTERVAL]))
    cg.add(var.set_task_stack_size(config[CONF_TASK_STACK_SIZE]))
