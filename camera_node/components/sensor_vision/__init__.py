"""sensor_vision: checks on the camera picture whether the water level sensors are still in place.

Serves GET /check, /status and /measure on port 80 (contract: docs/camera-protocol.md).
Pure logic in vision_math.* and check_logic.* (host-tested); sensor_vision.* is the device part.
Touches no actuator.
The calibration page (camera_node/ui/calibrate.html) is served at /, gzipped into flash.
"""
import gzip
from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32_camera, time as time_, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import CONF_ID, CONF_TIME_ID

AUTO_LOAD = ["web_server_base"]
DEPENDENCIES = ["esp32_camera", "psram", "wifi"]

CONF_CAMERA_ID = "camera_id"

sensor_vision_ns = cg.global_ns.namespace("sensor_vision")
SensorVision = sensor_vision_ns.class_("SensorVision", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SensorVision),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.GenerateID(CONF_CAMERA_ID): cv.use_id(esp32_camera.ESP32Camera),
        cv.GenerateID(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    camera = await cg.get_variable(config[CONF_CAMERA_ID])
    clock = await cg.get_variable(config[CONF_TIME_ID])
    var = cg.new_Pvariable(config[CONF_ID], base, camera, clock)
    await cg.register_component(var, config)

    page = Path(__file__).parents[2] / "ui" / "calibrate.html"
    data = gzip.compress(page.read_bytes(), compresslevel=9, mtime=0)
    arr = ", ".join(str(b) for b in data)
    cg.add_global(cg.RawExpression(f"const uint8_t CALIBRATE_PAGE_GZ[{len(data)}] PROGMEM = {{{arr}}}"))
    cg.add(var.set_page(cg.RawExpression("CALIBRATE_PAGE_GZ"), len(data)))
