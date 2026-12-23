// ESP32-C3 pins. Servo order follows JOINT_DEFS (joints_gen.h): lift, bend, roll, yaw.
// The four servo signals sit on one edge of a C3 SuperMini (GPIO 5, 6, 7, 10), the eye LED and the speaker amp's
// I2S on the other (GPIO 4; 0, 1, 3).
// Avoided: GPIO 2 / 8 / 9 (strapping; 8 is the SuperMini's blue LED, used for status), 18 / 19 (USB),
// 20 / 21 (UART0: the boot ROM prints on 21, which would twitch a servo), 11..17 (flash). That leaves no spare pin.
#pragma once
#include <stdint.h>

constexpr uint8_t SERVO_PINS[4] = {5, 6, 7, 10};   // lift, bend, roll, yaw: signal wires straight to the C3
constexpr uint8_t EYE_LED_PIN = 4;                  // single-colour eye LED through its series resistor
constexpr uint8_t STATUS_LED_PIN = 8;               // the SuperMini's blue LED, lit when the pin is low: status
constexpr uint8_t I2S_LRC_PIN = 0;                  // MAX98357A LRC (word select)
constexpr uint8_t I2S_BCLK_PIN = 1;                 // MAX98357A BCLK
constexpr uint8_t I2S_DIN_PIN = 3;                  // MAX98357A DIN
