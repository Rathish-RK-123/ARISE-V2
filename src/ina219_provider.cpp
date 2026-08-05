#include "arise/ina219_provider.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/i2c-dev.h>
#include <iostream>

namespace arise {

INA219Provider::INA219Provider() {
    i2c_fd_ = open("/dev/i2c-1", O_RDWR);
    if (i2c_fd_ >= 0) {
        if (ioctl(i2c_fd_, I2C_SLAVE, 0x40) >= 0) {
            is_available_ = true;
            // Write calibration 0x1000 to register 0x05
            uint8_t buf[3] = {0x05, 0x10, 0x00};
            if (write(i2c_fd_, buf, 3) != 3) {
                is_available_ = false;
            }
        }
    }
}

INA219Provider::~INA219Provider() {
    if (i2c_fd_ >= 0) {
        close(i2c_fd_);
    }
}

std::optional<double> INA219Provider::read_power() {
    if (!is_available_) return std::nullopt;
    
    // Read power from register 0x03
    uint8_t reg = 0x03;
    if (write(i2c_fd_, &reg, 1) != 1) return std::nullopt;
    
    uint8_t data[2] = {0};
    if (read(i2c_fd_, data, 2) != 2) return std::nullopt;
    
    int16_t power_raw = (data[0] << 8) | data[1];
    // Scale varies based on calibration, assuming 1 LSB = 2mW for 0x1000 cal
    double power_w = static_cast<double>(power_raw) * 0.002;
    return power_w;
}

std::string INA219Provider::get_metadata() const {
    if (is_available_) return "INA219 I2C Power Sensor (0x40)";
    return "INA219 (Unavailable)";
}

} // namespace arise
