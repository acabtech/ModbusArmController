#include "ModbusHandler.h"
#include <Arduino.h>

ModbusHandler* ModbusHandler::instance = nullptr;

ModbusHandler::ModbusHandler(ServoManager* sm, RelayManager* rm, BME280Reader* sr)
    : servoMgr(sm), relayMgr(rm), sensor(sr), lastSensorRead(0), initialized(false) {
    instance = this;
    // Initialize buffers
    for (int i = 0; i < 20; i++) {
        holdingRegs[i] = 0;
    }
    for (int i = 0; i < NUM_RELAYS; i++) {
        coilStates[i] = false;
    }
}

ModbusHandler::~ModbusHandler() {
}

bool ModbusHandler::init() {
    Serial.begin(MODBUS_BAUD_RATE);
    usbSlave.begin(&Serial, -1);
    usbSlave.slave(MODBUS_SLAVE_ID);
    usbSlave.addReg(COIL(0), (uint16_t)0, (uint16_t)NUM_RELAYS);
    usbSlave.addReg(HREG(0), (uint16_t)0, (uint16_t)NUM_SERVOS);
    usbSlave.addReg(HREG(TEMP_REG_ADDR), (uint16_t)0, (uint16_t)4);

    // Seed servo holding registers to the default position so a Modbus master
    // reads a state that matches the hardware (servos are commanded to
    // SERVO_DEFAULT_POSITION in ServoManager::init()).
    for (int i = 0; i < NUM_SERVOS; i++) {
        usbSlave.Reg(HREG(i), SERVO_DEFAULT_POSITION);
    }

    // Callbacks for writes to relays and servos
    usbSlave.onSet(COIL(0), [](TRegister* reg, uint16_t val) -> uint16_t {
        bool state = val != 0;
        instance->relayMgr->setRelay(reg->address.address, state);
        return val;
    }, NUM_RELAYS);

    usbSlave.onSet(HREG(0), [](TRegister* reg, uint16_t val) -> uint16_t {
        int index = reg->address.address;
        if (index < NUM_SERVOS) {
            instance->servoMgr->setPosition(index, val);
            // Echo back the clamped value actually applied so the register
            // reflects the real servo command, not the unclamped request.
            return (uint16_t)constrain(val, 0, 180);
        }
        return val;
    }, NUM_SERVOS);

    // Ignore writes to sensor registers
    auto ignoreWrite = [](TRegister* reg, uint16_t val) -> uint16_t {
        (void)reg;
        return val; // Accept internal Reg() publishes; master writes overwritten next cycle.
    };
    usbSlave.onSet(HREG(TEMP_REG_ADDR), ignoreWrite, 1);
    usbSlave.onSet(HREG(HUMIDITY_REG_ADDR), ignoreWrite, 1);
    usbSlave.onSet(HREG(PRESSURE_REG_ADDR), ignoreWrite, 1);
    usbSlave.onSet(HREG(ALTITUDE_REG_ADDR), ignoreWrite, 1);

    Serial1.setTX(MODBUS_UART_TX_PIN);
    Serial1.setRX(MODBUS_UART_RX_PIN);
    Serial1.begin(MODBUS_BAUD_RATE);
    slave.begin(&Serial1, MODBUS_DE_PIN, true);
    slave.slave(MODBUS_SLAVE_ID);
    slave.addReg(COIL(0), (uint16_t)0, (uint16_t)NUM_RELAYS);
    slave.addReg(HREG(0), (uint16_t)0, (uint16_t)NUM_SERVOS);
    slave.addReg(HREG(TEMP_REG_ADDR), (uint16_t)0, (uint16_t)4);

    // Seed servo holding registers to the default position so a Modbus master
    // reads a state that matches the hardware (servos are commanded to
    // SERVO_DEFAULT_POSITION in ServoManager::init()).
    for (int i = 0; i < NUM_SERVOS; i++) {
        slave.Reg(HREG(i), SERVO_DEFAULT_POSITION);
    }

    // Callbacks for writes to relays and servos
    slave.onSet(COIL(0), [](TRegister* reg, uint16_t val) -> uint16_t {
        bool state = val != 0;
        instance->relayMgr->setRelay(reg->address.address, state);
        return val;
    }, NUM_RELAYS);

    slave.onSet(HREG(0), [](TRegister* reg, uint16_t val) -> uint16_t {
        int index = reg->address.address;
        if (index < NUM_SERVOS) {
            instance->servoMgr->setPosition(index, val);
            // Echo back the clamped value actually applied so the register
            // reflects the real servo command, not the unclamped request.
            return (uint16_t)constrain(val, 0, 180);
        }
        return val;
    }, NUM_SERVOS);

    // Ignore writes to sensor registers
    auto ignoreWriteRS485 = [](TRegister* reg, uint16_t val) -> uint16_t {
        (void)reg;
        return val; // Accept internal Reg() publishes; master writes overwritten next cycle.
    };
    slave.onSet(HREG(TEMP_REG_ADDR), ignoreWriteRS485, 1);
    slave.onSet(HREG(HUMIDITY_REG_ADDR), ignoreWriteRS485, 1);
    slave.onSet(HREG(PRESSURE_REG_ADDR), ignoreWriteRS485, 1);
    slave.onSet(HREG(ALTITUDE_REG_ADDR), ignoreWriteRS485, 1);

    initialized = true;
    return true;
}

void ModbusHandler::task() {
    if (!initialized) return;

    usbSlave.task();
    slave.task();

    // Update sensor data periodically
    if (millis() - lastSensorRead > SENSOR_READ_INTERVAL_MS) {
        float temp, hum, press, alt;
        if (sensor->readSensor(temp, hum, press, alt)) {
            usbSlave.Reg(HREG(TEMP_REG_ADDR), (uint16_t)(int16_t)(temp * 10));
            usbSlave.Reg(HREG(HUMIDITY_REG_ADDR), (uint16_t)(hum * 10));
            // Adafruit_BME280::readPressure() returns Pa (~101325); scale to
            // integer hPa (fits uint16_t) before casting. Altitude in m*10
            // (decimetres) also fits in a holding register.
            usbSlave.Reg(HREG(PRESSURE_REG_ADDR), (uint16_t)(press / 100.0f + 0.5f));
            usbSlave.Reg(HREG(ALTITUDE_REG_ADDR), (uint16_t)(int16_t)(alt * 10.0f));

            slave.Reg(HREG(TEMP_REG_ADDR), (uint16_t)(int16_t)(temp * 10));
            slave.Reg(HREG(HUMIDITY_REG_ADDR), (uint16_t)(hum * 10));
            slave.Reg(HREG(PRESSURE_REG_ADDR), (uint16_t)(press / 100.0f + 0.5f));
            slave.Reg(HREG(ALTITUDE_REG_ADDR), (uint16_t)(int16_t)(alt * 10.0f));
        }
        lastSensorRead = millis();
    }
}


