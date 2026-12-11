#pragma once
#include <Arduino.h>

// Initializes TinyUSB HID helpers (Keyboard, Consumer Control, System Control)
void initUsbHid();

// True if USB host is mounted or suspended (cable connected to PC/laptop)
bool isUsbHidReady();
bool isUsbHostSuspended();

// Host PC / Laptop control actions over USB HID
bool usbHidSleepHost();
bool usbHidWakeHost();
bool usbHidLockHost();
bool usbHidMediaPlayPause();
bool usbHidMediaNext();
bool usbHidMediaPrev();
bool usbHidHostMute();
bool usbHidHostVolUp();
bool usbHidHostVolDown();

// Unified dispatcher: "sleep", "wake", "lock", "play", "next", "prev", "mute", "vol_up", "vol_dn"
bool executeUsbPcAction(const String &action);
