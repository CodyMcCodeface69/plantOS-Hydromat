#ifndef CENTRAL_STATUS_LOGGER_H
#define CENTRAL_STATUS_LOGGER_H

// The I2C scan result that i2c_scanner reports in, for the status report line "Hardware: ... I2C ...".
// The alert book that lived here moved to components/alert_service (2026-11-30); the status report
// itself is PlantOSController::printStatusReport() (status_report.cpp).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// One I2C device as i2c_scanner reports it (interface to components/i2c_scanner).
struct I2CDeviceInfo {
    uint8_t address;
    std::string name;
    bool found;
    bool critical;

    I2CDeviceInfo(uint8_t addr, const std::string &n, bool f, bool c) : address(addr), name(n), found(f), critical(c) {}
};

class CentralStatusLogger {
public:
    // From i2c_scanner (after each scan)
    void updateI2CHardwareStatus(const std::vector<I2CDeviceInfo> &devices);
    // Report line part: "I2C 0x76 BME280 ok" (empty before the first scan)
    void formatI2C(char *buf, size_t size) const;

private:
    std::vector<I2CDeviceInfo> i2c_devices_;
    bool i2c_scanned_{false};
};

#endif  // CENTRAL_STATUS_LOGGER_H
