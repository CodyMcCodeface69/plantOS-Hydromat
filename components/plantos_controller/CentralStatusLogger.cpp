#include "CentralStatusLogger.h"
#include <cstdio>

void CentralStatusLogger::updateI2CHardwareStatus(const std::vector<I2CDeviceInfo> &devices) {
    i2c_devices_ = devices;
    i2c_scanned_ = true;
}

void CentralStatusLogger::formatI2C(char *buf, size_t size) const {
    if (size == 0) return;
    buf[0] = '\0';
    if (!i2c_scanned_) {
        snprintf(buf, size, "I2C not scanned");
        return;
    }
    size_t len = snprintf(buf, size, "I2C");
    for (const auto &d : i2c_devices_) {
        if (!d.found && !d.critical) continue;
        if (len >= size) break;
        len += snprintf(buf + len, size - len, " 0x%02X %s %s", d.address, d.name.c_str(), d.found ? "ok" : "MISSING");
    }
    if (i2c_devices_.empty() && len < size) snprintf(buf + len, size - len, " none found");
}
