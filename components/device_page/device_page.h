#pragma once
// Serves a gzipped HTML page from flash at one URL (default /app), next to the ESPHome page at /.
#include "esphome/core/component.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include <string>

namespace esphome {
namespace device_page {

class DevicePage : public Component, public AsyncWebHandler {
 public:
  explicit DevicePage(web_server_base::WebServerBase *base) : base_(base) {}

  void set_page(const uint8_t *data, size_t size) {
    data_ = data;
    size_ = size;
  }
  void set_url(const std::string &url) { url_ = url; }

  void setup() override;
  void dump_config() override;
  // After WiFi, like the other web_server_base handlers
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  bool canHandle(AsyncWebServerRequest *request) override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  web_server_base::WebServerBase *base_;
  const uint8_t *data_{nullptr};
  size_t size_{0};
  std::string url_{"/app"};
};

}  // namespace device_page
}  // namespace esphome
