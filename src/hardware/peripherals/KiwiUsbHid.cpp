#include "hardware/peripherals/KiwiUsbHid.h"

#if defined(ARDUINO_USB_MODE) && !ARDUINO_USB_MODE
#include <USB.h>
#include <USBHIDConsumerControl.h>
#include <USBHIDKeyboard.h>
#include <USBHIDSystemControl.h>
#include <esp32-hal-tinyusb.h>
#include <tusb.h>
#include <atomic>
#endif

#if defined(ARDUINO_USB_MODE) && !ARDUINO_USB_MODE && defined(CONFIG_TINYUSB_HID_ENABLED) && CONFIG_TINYUSB_HID_ENABLED

// Constructed before app_main() so USB.begin() registers Keyboard (Boot/Wake)
// + Consumer Control + System Control on a single composite HID interface.
static USBHIDKeyboard s_usbKbd;
static USBHIDConsumerControl s_usbConsumer;
static USBHIDSystemControl s_usbSysCtrl;

static std::atomic<bool> s_usbSuspended{false};
static std::atomic<bool> s_usbInitialized{false};

extern "C" {
esp_err_t __real_tinyusb_init(tinyusb_device_config_t *config);
esp_err_t __wrap_tinyusb_init(tinyusb_device_config_t *config) {
  if (config) {
    // Advertise Remote Wakeup capability so Windows enables USB Wake-on-HID
    config->usb_attributes |= TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP;
    config->product_name = "Kiwi Desk Buddy";
    config->manufacturer_name = "Kiwi";
  }
  return __real_tinyusb_init(config);
}
}

static void onUsbLifecycleEvent(void *arg, esp_event_base_t base, int32_t id,
                                void *data) {
  (void)arg;
  (void)base;
  (void)data;
  if (id == ARDUINO_USB_SUSPEND_EVENT) {
    s_usbSuspended = true;
  } else if (id == ARDUINO_USB_RESUME_EVENT || id == ARDUINO_USB_STARTED_EVENT) {
    s_usbSuspended = false;
  }
}

void initUsbHid() {
  if (s_usbInitialized.exchange(true))
    return;
  s_usbKbd.begin();
  s_usbConsumer.begin();
  s_usbSysCtrl.begin();
  USB.onEvent(onUsbLifecycleEvent);
}

bool isUsbHostSuspended() { return s_usbSuspended.load() || tud_suspended(); }

bool isUsbHidReady() { return tud_mounted() || isUsbHostSuspended(); }

static bool sendSystemControlPulse(uint8_t code, uint16_t holdMs = 50) {
  if (!tud_mounted())
    return false;
  s_usbSysCtrl.press(code);
  delay(holdMs);
  s_usbSysCtrl.release();
  return true;
}

static bool sendConsumerPulse(uint16_t usage, uint16_t holdMs = 35) {
  if (!tud_mounted())
    return false;
  s_usbConsumer.press(usage);
  delay(holdMs);
  s_usbConsumer.release();
  return true;
}

bool usbHidSleepHost() {
  if (!tud_mounted())
    return false;
  return sendSystemControlPulse(SYSTEM_CONTROL_STANDBY, 60);
}

bool usbHidWakeHost() {
  if (isUsbHostSuspended()) {
    tud_remote_wakeup();
    uint32_t t0 = millis();
    while (isUsbHostSuspended() && (millis() - t0 < 450)) {
      delay(15);
    }
    delay(40);
  }
  if (!tud_mounted()) {
    return false;
  }
  // Send HID System Wake + harmless Shift tap so both S3 sleep and S0ix Modern Standby wake up
  s_usbSysCtrl.press(SYSTEM_CONTROL_WAKE_HOST);
  delay(40);
  s_usbSysCtrl.release();
  s_usbKbd.press(KEY_LEFT_SHIFT);
  delay(30);
  s_usbKbd.releaseAll();
  return true;
}

bool usbHidLockHost() {
  if (!tud_mounted())
    return false;
  s_usbKbd.press(KEY_LEFT_GUI);
  s_usbKbd.press('l');
  delay(45);
  s_usbKbd.releaseAll();
  return true;
}

bool usbHidMediaPlayPause() {
  return sendConsumerPulse(CONSUMER_CONTROL_PLAY_PAUSE, 40);
}

bool usbHidMediaNext() {
  return sendConsumerPulse(CONSUMER_CONTROL_SCAN_NEXT, 40);
}

bool usbHidMediaPrev() {
  return sendConsumerPulse(CONSUMER_CONTROL_SCAN_PREVIOUS, 40);
}

bool usbHidHostMute() { return sendConsumerPulse(CONSUMER_CONTROL_MUTE, 40); }

bool usbHidHostVolUp() {
  if (!tud_mounted())
    return false;
  for (int i = 0; i < 3; i++) {
    sendConsumerPulse(CONSUMER_CONTROL_VOLUME_INCREMENT, 25);
    delay(15);
  }
  return true;
}

bool usbHidHostVolDown() {
  if (!tud_mounted())
    return false;
  for (int i = 0; i < 3; i++) {
    sendConsumerPulse(CONSUMER_CONTROL_VOLUME_DECREMENT, 25);
    delay(15);
  }
  return true;
}

#else

void initUsbHid() {}
bool isUsbHostSuspended() { return false; }
bool isUsbHidReady() { return false; }
bool usbHidSleepHost() { return false; }
bool usbHidWakeHost() { return false; }
bool usbHidLockHost() { return false; }
bool usbHidMediaPlayPause() { return false; }
bool usbHidMediaNext() { return false; }
bool usbHidMediaPrev() { return false; }
bool usbHidHostMute() { return false; }
bool usbHidHostVolUp() { return false; }
bool usbHidHostVolDown() { return false; }

#endif

bool executeUsbPcAction(const String &actionIn) {
  String act = actionIn;
  act.trim();
  act.toLowerCase();

  if (act == "sleep" || act == "standby" || act == "suspend")
    return usbHidSleepHost();
  if (act == "wake" || act == "wakeup" || act == "on")
    return usbHidWakeHost();
  if (act == "lock")
    return usbHidLockHost();
  if (act == "play" || act == "pause" || act == "play_pause" ||
      act == "playpause" || act == "resume")
    return usbHidMediaPlayPause();
  if (act == "next" || act == "skip")
    return usbHidMediaNext();
  if (act == "prev" || act == "previous" || act == "back")
    return usbHidMediaPrev();
  if (act == "mute" || act == "unmute")
    return usbHidHostMute();
  if (act == "vol_up" || act == "volup" || act == "volume_up")
    return usbHidHostVolUp();
  if (act == "vol_dn" || act == "voldown" || act == "volume_down" ||
      act == "vol_down")
    return usbHidHostVolDown();
  return false;
}
