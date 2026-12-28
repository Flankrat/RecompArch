# Playing Kinect games with a real Kinect

Sonic Free Riders (Xbox 360) is played with a controller by default: RecompArch makes the
body the game wants to see from your controls, and no camera is used. If you have a real
Kinect, you can play with it instead.

| Sensor | Choose | Driver inside RecompArch |
|---|---|---|
| Kinect for Xbox 360 (model 1414 / 1473), or Kinect for Windows v1 | Kinect (Xbox 360 sensor) | libfreenect |
| Kinect for Xbox One, or Kinect for Windows v2 (with its USB 3 adapter) | Kinect (Xbox One sensor) | libfreenect2 |

RecompArch talks to the sensor through these open drivers. It never uses Microsoft's Kinect
for Windows runtime, and you don't need to install the Kinect SDK.

## Turning it on

1. In the hub, pick the game and open its own settings (Properties > Settings). Under
   **Kinect input**, set **Body** to **Kinect (Xbox 360 sensor)** or **Kinect (Xbox One
   sensor)**. The choice is per game; every other game keeps the controller.
2. Start the game. While the Kinect's cameras are on, the hub shows **Camera on (Kinect v1)**
   (or v2). One click there, or Ctrl+Shift+C, switches the cameras off at once: the game goes
   back to the controller for the rest of that session.

The cameras are on only while the game plays. Nothing they see is saved or sent anywhere.
The Kinect's microphones are not used (menu voice commands stay on the controller's buttons).
With the setting on Controller, RecompArch doesn't even look for a sensor: no USB device is
listed and the Kinect driver isn't loaded.

## Windows: the WinUSB driver (once)

The open drivers reach the sensor through libusb, which needs Windows' generic **WinUSB**
driver on the sensor instead of Microsoft's Kinect driver. You set that once with
[Zadig](https://zadig.akeo.ie):

1. Plug in the Kinect (with its power adapter) and start Zadig.
2. Options > **List All Devices**.
3. Kinect for Xbox 360: pick **Xbox NUI Camera** and choose **WinUSB**, then
   **Replace Driver** (or **Install Driver**). The motor and audio devices can stay as they
   are: RecompArch uses only the cameras.
   Kinect for Xbox One: pick **Xbox NUI Sensor (Composite Parent)** (or "Xbox NUI Sensor",
   interface 0) and choose **WinUSB**.
4. Unplug the sensor and plug it in again.

Zadig changes the driver of that one device only. Programs that use Microsoft's Kinect
runtime (the Kinect SDK's samples, Kinect Studio) won't see the sensor afterwards; to give it
back to them, open Device Manager, find the sensor under "Universal Serial Bus devices",
choose **Uninstall device** with "Delete the driver software" ticked, and plug it in again.

If the game says "The Kinect did not open (no-sensor ...)", the sensor isn't on WinUSB yet,
isn't powered, or (Xbox One sensor) isn't on a USB 3 port.

## Linux

libusb reaches the sensor directly. Your user needs access to it; with most distributions add a
udev rule, for example `/etc/udev/rules.d/51-kinect.rules`:

```
# Kinect for Xbox 360 (camera) and Kinect for Xbox One
SUBSYSTEM=="usb", ATTR{idVendor}=="045e", ATTR{idProduct}=="02ae", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="045e", ATTR{idProduct}=="02c4", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="045e", ATTR{idProduct}=="02d8", MODE="0666"
```

then `sudo udevadm control --reload-rules` and plug the sensor in again. The kernel's own
`gspca_kinect` driver may hold the Xbox 360 sensor's camera; if the game can't open it,
`sudo modprobe -r gspca_kinect` frees it.

## Android

Not yet: an Android app reaches USB devices through Android's own USB manager, which the open
drivers don't use. The controller works as before.

## How it works (for the curious)

The open drivers give the sensor's two cameras: a depth picture (how far each point is) and a
colour picture. A Kinect on the Xbox 360 also gives the console a skeleton, which the game
reads; without Microsoft's runtime RecompArch makes that skeleton itself, the way Free Riders
Recompiled does: a pose model finds the body's joints on the colour picture, and the depth
picture places each joint in the room. The player's pixels in the depth picture are marked
from that skeleton, and a Kinect for Xbox One's depth is redrawn as if an Xbox 360 Kinect saw
it, since that is the picture the game understands. The game's own Kinect code then reads the
skeleton and the depth picture as it would on a console.

The pose model is the same one the webcam option uses (ONNX Runtime and Google's MediaPipe pose
models, in the program's `pose` folder). Without it, a Kinect gives the game its depth picture
but no skeleton, and the hub says "no pose model".
