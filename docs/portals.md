# Playing with a real Skylanders portal or Disney Infinity base

On Windows and Linux, a Wii game can use your real portal or base with your own figures on it.

**This hasn't been tested with a real portal or base yet.** The advice about drivers and portals below
comes from [Cemu's guide](https://wiki.cemu.info/wiki/Skylanders_Portal_FAQ), which is about the
Skylanders portal in Cemu. If you try it here, please tell us how it went.

## Does yours fit?

RecompArch goes by the USB ID and offers only these two:

| Portal | USB ID |
|---|---|
| Skylanders portal for Wii, Wii U, PlayStation 3 or 4 | `1430:0150` |
| Disney Infinity base | `0e6f:0129` |

**Portals for Xbox consoles don't work.** They have other IDs.

On Windows you find the ID in Device Manager: open the device, then **Details > Hardware Ids**. It says
`VID_1430&PID_0150`.

## Turn it on

1. Plug it in.
2. In the hub, open **Tools > Skylanders Portal...** or **Tools > Infinity Base...**.
3. Press **Use the real portal** or **Use the real base**.

RecompArch never takes it without that click. The emulated one is turned off, because a game expects only
one. Now put your figures on the real one. The game saves its progress on the figure itself, as on a Wii.

**Stop using the real portal** gives it back to your computer. So does turning the emulated one on, or ending
the game. If a game crashed, unplug the portal and plug it in again.

## Windows: the driver

A Skylanders portal needs the **WinUSB** driver, says Cemu's guide. (If you have the **libusbK** driver on it, or **UsbDk**
installed, leave that as it is.) You set that once with
[Zadig](https://zadig.akeo.ie). For a Disney Infinity base we expect the same, but don't know it.

1. Plug in the portal and start Zadig.
2. Choose **Options > List All Devices**.
3. Pick the portal in the list. Check that the USB ID beside it is the one in the table above. The wrong
   device, such as your keyboard, would stop working.
4. Choose **WinUSB**, then **Replace Driver**.
5. Unplug the portal and plug it in again.

Programs that need Windows' own driver no longer see the portal then. To go back, open Device Manager,
choose **Uninstall device** for the portal with the box for deleting the driver ticked, and plug it in again.

## Linux: a udev rule

Your user needs permission to open the portal. Save this as `/etc/udev/rules.d/51-portals.rules`:

```
# Skylanders portal and Disney Infinity base
SUBSYSTEM=="usb", ATTR{idVendor}=="1430", ATTR{idProduct}=="0150", TAG+="uaccess"
SUBSYSTEM=="usb", ATTR{idVendor}=="0e6f", ATTR{idProduct}=="0129", TAG+="uaccess"
```

Then run `sudo udevadm control --reload-rules` and plug the portal in again.

## If it doesn't work

* **The window doesn't show it:** try another USB port, without a hub, and compare the USB ID.
* **"couldn't be opened":** close other programs that may use it, such as Cemu, Dolphin or RPCS3.
* **Anything else:** [send a report](players/problems.md#sending-a-report) and say which portal you have.

Android can't use a real portal or base yet.
