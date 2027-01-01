"""Sonos control over UPnP (port 1400), with no Home Assistant.

The core (http, xml, soap, discovery, topology, didl, services, gena, model,
controller) is plain C++ shared with the Mac test program in tools/sonosctl.
This file and sonos_component.{h,cpp} are the thin ESPHome layer: they run the
controller on a worker task and hand its changes to the main loop as
callbacks and triggers.
"""

from esphome import automation
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TRIGGER_ID

DEPENDENCIES = ["network"]

CONF_DISCOVERY_INTERVAL = "discovery_interval"
CONF_EVENT_PORT = "event_port"
CONF_MAX_ROOMS = "max_rooms"
CONF_POLL_INTERVAL = "poll_interval"
CONF_TASK_STACK_SIZE = "task_stack_size"
CONF_OFFLINE_AFTER = "offline_after"

sonos_ns = cg.esphome_ns.namespace("sonos")
SonosComponent = sonos_ns.class_("SonosComponent", cg.Component)
ChangeTrigger = sonos_ns.class_(
    "ChangeTrigger", automation.Trigger.template(cg.std_string, cg.std_string)
)
Change = cg.global_ns.namespace("sonos_core").enum("Change", is_class=True)

# YAML trigger -> sonos_core::Change. Each trigger gets `id` (coordinator,
# room uuid or household) and `text` (set for on_command_failed).
TRIGGERS = {
    "on_topology_change": "TOPOLOGY",
    "on_group_change": "GROUP",
    "on_room_volume_change": "ROOM_VOLUME",
    "on_favorites_change": "FAVORITES",
    "on_alarm_started": "ALARM_STARTED",
    "on_alarm_ended": "ALARM_ENDED",
    "on_command_failed": "COMMAND_FAILED",
}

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
        # The rooms of all Sonos systems that are on. With more, the second
        # system starts as off. One system never has more than 32.
        cv.Optional(CONF_MAX_ROOMS, default=32): cv.int_range(min=1, max=64),
        # State poll for groups whose event subscription failed.
        cv.Optional(
            CONF_POLL_INTERVAL, default="10s"
        ): cv.positive_time_period_milliseconds,
        # The last limit: a room with no activity (events, replies, SSDP alive)
        # this long is offline. Most rooms go offline sooner: at once with an
        # SSDP byebye, and about 40 s after the power goes, because a quiet room
        # is asked after 30 s, and again 5 s after a request with no answer.
        cv.Optional(
            CONF_OFFLINE_AFTER, default="270s"
        ): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_TASK_STACK_SIZE, default=16384): cv.int_range(
            min=8192, max=65536
        ),
        **{
            cv.Optional(name): automation.validate_automation(
                {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(ChangeTrigger)}
            )
            for name in TRIGGERS
        },
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_discovery_interval(config[CONF_DISCOVERY_INTERVAL]))
    cg.add(var.set_event_port(config[CONF_EVENT_PORT]))
    cg.add(var.set_max_rooms(config[CONF_MAX_ROOMS]))
    cg.add(var.set_poll_interval(config[CONF_POLL_INTERVAL]))
    cg.add(var.set_offline_after(config[CONF_OFFLINE_AFTER]))
    cg.add(var.set_task_stack_size(config[CONF_TASK_STACK_SIZE]))
    for name, kind in TRIGGERS.items():
        for conf in config.get(name, []):
            trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID], var, getattr(Change, kind))
            await automation.build_automation(
                trigger, [(cg.std_string, "id"), (cg.std_string, "text")], conf
            )
