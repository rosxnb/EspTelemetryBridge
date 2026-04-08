#pragma once
// Application context: the long-lived objects every task needs, created once in app_main.

#include "hw/button.hpp"
#include "hw/oled.hpp"
#include "hw/status_led.hpp"
#include "node_state.hpp"
#include "sensors/sensor_hub.hpp"
#include "tb/link_fsm.hpp"

struct App {
    NodeState state;
    SensorHub sensors;
    StatusLed led;
    Oled oled;
    Button button;
};

App& app();

/// Apply a state-machine transition everywhere it is visible: log, shared state, LED.
void publishTransition(const tb::LinkTransition& t, uint32_t now_ms);
/// Re-evaluate the LED pattern after a mode or state change.
void refreshLed();

void startSensorTask();
void startUiTask();
void startDemoTask();
