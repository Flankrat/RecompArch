# Controllers, motion and Kinect

## Just plug it in

Xbox, PlayStation, Switch Pro and most other controllers work by USB or Bluetooth, also when you
connect them while playing. Buttons count by their **position**: the bottom button is always the
same one, whatever is printed on it. Keyboard and mouse work too.

The port is the player on every console: the controller in port 1 is player 1, port 2 is player 2 (on the
Wii U, port 1 is the GamePad). The first controller you connect is number 1, and each keeps its number, also in
the next game: with only controller 2 connected, you are player 2. **Options > Controllers...** changes which
controller a port uses.

To see what each button does in a GameCube or Wii game, open its **Properties > Settings**, under **Controllers**.

## Change the buttons

* **For one GameCube or Wii game:** in the same place, under **Buttons** and **Keyboard and mouse**.
* **For a controller port:** choose **Options > Controllers...** and press **Configure** beside the
  port. Click a control, then press the button you want. Right-click a control to add a second
  button or to clear it.

You can save a layout as a **profile** there and choose it in a game's settings.

## Keys while playing

| Key | Does |
|---|---|
| F11 or Alt+Enter | Fullscreen on and off |
| F10 | Pause and go on |
| F9 | Screenshot |
| Tab | Fast forward on and off (GameCube and Wii games) |

Change them in **Options > Hotkey Settings...**. If the keyboard does nothing in the game, click the
game's picture once: after a click elsewhere in the hub, the hub has the keyboard.

## Original controllers

* **GameCube controllers** work through a GameCube controller adapter for Wii U, or one that has a
  Wii U mode. If it isn't found, close other programs that use it, such as Steam or Dolphin.
* **Wii Remotes** are under **Options > Controllers...**. Set the player to **Real Wii Remote** and
  start the game, then connect the remote as the window explains. This has had little testing.

* **Skylanders portals and Disney Infinity bases:** a Wii game can use your real one. It needs some
  setup and hasn't been tested yet: see [the portal guide](../portals.md).

## Motion

Your normal controller stands in for the Wii Remote. The right stick or the mouse moves the pointer.
In games made around swinging the Remote like a sword, buttons can do the swings; **Controllers** in the game's settings
shows them.

For real motion from a controller or phone, RecompArch can read a motion program that offers a "DSU"
(also called "cemuhook") server. Turn on **DSU client (motion)** in **Options > Controllers...**.
On an Android phone, the game menu has **Turn motion controls on**, which uses the phone's own
sensors.

## Kinect games

You don't need a Kinect. Kinect games are played with a normal controller unless you choose something
else, and **Controllers** in the game's settings lists which button makes which movement.

If you want to use your body, open the game's **Properties > Settings** and look for
**Kinect input**:

| Choice | What it uses |
|---|---|
| **Controller (no camera)** | No camera at all. This is the normal setting |
| **Webcam** | An ordinary webcam finds your body. Your whole body, feet included, must be in the picture |
| **Kinect (Xbox 360 sensor)** or **(Xbox One sensor)** | A real Kinect. It needs some setup first: see [the Kinect guide](../kinect.md) |

RecompArch shows **Camera on** while a game uses a camera. Click it, or press Ctrl+Shift+C, to
turn the camera off at once. Pictures are never saved or sent.
