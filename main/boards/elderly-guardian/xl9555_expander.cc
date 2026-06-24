#include "xl9555_expander.h"

#include "config.h"

Xl9555Expander::Xl9555Expander(i2c_master_bus_handle_t i2c_bus)
    : I2cDevice(i2c_bus, XL9555_I2C_ADDRESS) {
    WriteReg(0x06, 0x03);
    WriteReg(0x07, 0xF0);
}

void Xl9555Expander::SetOutputState(uint8_t bit, uint8_t level) {
    std::lock_guard<std::mutex> lock(mutex_);
    uint8_t reg = bit < 8 ? 0x02 : 0x03;
    uint8_t index = bit < 8 ? bit : (bit - 8);
    uint8_t data = ReadReg(reg);
    data = (data & ~(1U << index)) | (level << index);
    WriteReg(reg, data);
}

uint8_t Xl9555Expander::ScanKey() {
    std::lock_guard<std::mutex> lock(mutex_);
    uint16_t state = ReadInputStateLocked();
    if (IsPressed(state, XL9555_KEY0_BIT)) {
        return kXl9555Key0;
    }
    if (IsPressed(state, XL9555_KEY1_BIT)) {
        return kXl9555Key1;
    }
    if (IsPressed(state, XL9555_KEY2_BIT)) {
        return kXl9555Key2;
    }
    if (IsPressed(state, XL9555_KEY3_BIT)) {
        return kXl9555Key3;
    }
    return kXl9555KeyNone;
}

uint16_t Xl9555Expander::ReadInputStateLocked() {
    uint8_t data[2] = {0};
    ReadRegs(0x00, data, sizeof(data));
    return static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
}

bool Xl9555Expander::IsPressed(uint16_t state, uint8_t bit) {
    return (state & (1U << bit)) == 0;
}
