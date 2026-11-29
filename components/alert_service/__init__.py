"""
AlertService ESPHome Component

The controller's alert book and event dispatch (see alert_service.h): raise / resolve / notify,
levels and titles from one table, log backend always, MQTT backend when `mqtt_topic` is set.

Usage in YAML:
  alert_service:
    id: alerts
    mqtt_topic: plantos/alerts   # optional: JSON events + retained <topic>/active snapshot
"""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CONF_MQTT_TOPIC = 'mqtt_topic'

alert_service_ns = cg.global_ns.namespace('alert_service')
AlertService = alert_service_ns.class_('AlertService', cg.Component)

CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(AlertService),
    cv.Optional(CONF_MQTT_TOPIC): cv.publish_topic,
}).extend(cv.COMPONENT_SCHEMA)

async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if CONF_MQTT_TOPIC in config:
        cg.add(var.set_mqtt_topic(config[CONF_MQTT_TOPIC]))
