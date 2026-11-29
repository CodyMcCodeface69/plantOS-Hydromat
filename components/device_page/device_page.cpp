#include "device_page.h"
#include "esphome/core/log.h"

namespace esphome {
namespace device_page {

static const char *const TAG = "device_page";

void DevicePage::setup() {
  this->base_->init();
  this->base_->add_handler(this);
}

void DevicePage::dump_config() {
  ESP_LOGCONFIG(TAG, "Device page at %s (%u bytes gzipped)", this->url_.c_str(), (unsigned) this->size_);
}

bool DevicePage::canHandle(AsyncWebServerRequest *request) {
  if (request->method() != HTTP_GET)
    return false;
  const std::string url = request->url();
  return url == this->url_ || url == this->url_ + "/";
}

void DevicePage::handleRequest(AsyncWebServerRequest *request) {
  AsyncWebServerResponse *response = request->beginResponse_P(200, "text/html", this->data_, this->size_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

}  // namespace device_page
}  // namespace esphome
