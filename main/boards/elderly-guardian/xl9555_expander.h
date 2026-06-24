#ifndef XL9555_EXPANDER_H
#define XL9555_EXPANDER_H

#include "i2c_device.h"

#include <driver/i2c_master.h>

#include <cstdint>
#include <mutex>

enum Xl9555Key : uint8_t {
    kXl9555KeyNone = 0,
    kXl9555Key0 = 1,
    kXl9555Key1 = 2,
    kXl9555Key2 = 3,
    kXl9555Key3 = 4,
};

class Xl9555Expander : public I2cDevice {
public:
    explicit Xl9555Expander(i2c_master_bus_handle_t i2c_bus);

    void SetOutputState(uint8_t bit, uint8_t level);
    uint8_t ScanKey();

private:
    uint16_t ReadInputStateLocked();
    static bool IsPressed(uint16_t state, uint8_t bit);

    std::mutex mutex_;
};

#endif  // XL9555_EXPANDER_H
