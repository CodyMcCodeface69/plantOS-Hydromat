"""device_page: serves the custom web page (ui/app.html) from flash at /app.

The ESPHome page at / stays unchanged (service and debug view). The HTML is read at build
time, gzipped and stored in flash; the page talks to the same REST/SSE API as the ESPHome page.
Touches no actuator.

  device_page:
    path: ui/app.html   # relative to plantOS.yaml
    url: /app
"""
import gzip

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import CONF_ID, CONF_PATH, CONF_URL
from esphome.core import CORE

AUTO_LOAD = ["web_server_base"]
DEPENDENCIES = ["web_server"]

device_page_ns = cg.esphome_ns.namespace("device_page")
DevicePage = device_page_ns.class_("DevicePage", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(DevicePage),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.Optional(CONF_PATH, default="ui/app.html"): cv.file_,
        cv.Optional(CONF_URL, default="/app"): cv.All(cv.string_strict, cv.Length(min=2)),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)

    path = CORE.relative_config_path(config[CONF_PATH])
    with open(path, "rb") as f:
        data = gzip.compress(f.read(), compresslevel=9, mtime=0)
    arr = ", ".join(str(b) for b in data)
    cg.add_global(cg.RawExpression(f"const uint8_t DEVICE_PAGE_GZ[{len(data)}] PROGMEM = {{{arr}}}"))
    cg.add(var.set_page(cg.RawExpression("DEVICE_PAGE_GZ"), len(data)))
    cg.add(var.set_url(config[CONF_URL]))
