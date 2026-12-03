# Week 5 — Robotics: MBot MegaPi + FreeRTOS

## Learning goals
- Read and extend a real multi-task FreeRTOS program: tasks, mutexes,
  event groups, priorities.
- Understand a framed UART protocol with a checksum, and why that's more
  robust than "just read bytes".
- Build the task graph that turns a host computer's steering commands
  into actual motor output on the MBot MegaPi, safely.
- Drive the car with the exact steering model trained in
  Week 3/4, closing the loop from the whole course.

## Folder layout

```text
week5_robotics_mbot/
├── README.md                              
├── MbotCode/    
│   ├── instructor_reference_mbot_firmware.ino
│   └── src/
├── host_side/                             <- optional: laptop -> MBot over a USB serial cable
│   ├── mbot_serial.py
│   ├── live_steering_demo.py
│   └── requirements.txt
├── ros2_pc/mbot_bridge/                   <- WIRELESS, PC side: ROS 2 package publishing the packet
├── esp32_microros_bridge/                 <- WIRELESS, car side: ESP32 micro-ROS sketch -> UART -> MBot
└── tests/packet_compat.sh                 <- checks PC encoder and ESP32 validator agree (needs g++, python3)
```

## Why this design

Your original firmware already demonstrates everything worth teaching
in one week of FreeRTOS: shared-state protection (mutexes), a binary
system condition shared across tasks (event groups), priority-based
preemption (the collision override), a framed protocol with a checksum,
and a software watchdog. Rewriting it would add risk for no pedagogical
benefit, so:

- **The low-level code is reused as-is**: UART framing, CRC, packet
  decoding, motor primitives, the 1ms timer, and the math helpers
  (`mapValue`, `constrainValue`, `applyDeadzone`) are complete and
  identical in both sketches.
- **The task graph is the exercise.** `vSafetyTask`, `vMotionTask`,
  `vCollisionTask`, and the task-creation/priority lines in `setup()`
  are left as a guided TODO in `student_mbot_toolbox.ino` — this is
  where the actual FreeRTOS concepts (mutex discipline, event-driven
  behavior, priority preemption) get practiced, not just read about.

## Setup 

### 1. Arduino IDE
Install the Arduino IDE (2.x) from https://www.arduino.cc/en/software

### 2. Board support for MegaPi
The Makeblock MegaPi is an Arduino Mega2560-compatible board.
- In Arduino IDE: **Tools → Board → Boards Manager**, install
  "Arduino AVR Boards" if not already present.
- Select **Tools → Board → Arduino Mega or Mega 2560**.
- Select the correct **Tools → Port** for your board.

### 3. FreeRTOS for Arduino
Install the **Arduino_FreeRTOS_Library** (by Richard Barry / feilipu):
- Arduino IDE: **Tools → Manage Libraries...**, search `Arduino FreeRTOS`,
  install the one named **"Arduino_FreeRTOS_Library"**.
- Alternative: GitHub — https://github.com/feilipu/Arduino_FreeRTOS_Library
  — download/clone into your Arduino `libraries/` folder.

### 4. MeMegaPi library (Makeblock)
Install Makeblock's **MeMegaPi** library the same way (Library Manager,
search `MeMegaPi`), or from
https://github.com/Makeblock-official/Makeblock-Libraries if you need a
specific version matching your hardware.

### 5. Important: where this folder must live
Arduino only looks for a sketch's `src/` folder *inside that sketch's
own folder* — which is already how this repository is laid out. If you
ever copy just the `.ino` file out on its own (instead of its whole
containing folder), bring `src/` along with it, in the same parent
directory as the `.ino` file, or the `#include "src/MeNewRGBLed.h"`
line will fail to find it.

### 6. Verify
Open either `.ino` file (**File → Open**, pick the whole folder), hit
**Verify/Compile** (checkmark icon). The student sketch should compile
immediately, even with every TODO left blank — it is written to compile
and run safely (motors stay stopped) before any exercise is done.

## Running the exercise in class

1. Open `student_mbot_toolbox/student_mbot_toolbox.ino`.
2. Read the file top to bottom once — everything above the `TODO`
   section is ready-made library code to call, not to rewrite.
3. **Bench-test with the wheels off the ground first.** Send test
   packets from a laptop (see `host_side/mbot_serial.py`) and confirm:
   - motors respond to speed/steer as expected,
   - unplugging the serial cable mid-drive stops the motors within
     `COMM_TIMEOUT_MS` (500 ms),
   - tripping a collision sensor triggers the U-turn and then resumes.
4. Only then test on the ground/track.

## Wireless link: ROS 2 → WiFi → ESP32 (micro-ROS) → UART → MBot

```text
 your PC                                                  on the car
 ───────────────────────────────────────────────────     ───────────────────────────────
 /steering (Float32, -1..1)                                           
   │                                                                   
   ▼                                                                   
 packet_publisher ──/mbot/cmd_packet──▶ micro-ROS agent ══WiFi/UDP══▶ ESP32 ──UART──▶ MBot MegaPi
 (ros2_pc/mbot_bridge)  UInt8MultiArray   (UDP port 8888)             (esp32_microros_bridge)  (firmware)
                        [AA speed steer flags crc]                    checks SYNC+CRC, forwards
```

Design decisions: the packet travels as a standard `std_msgs/UInt8MultiArray`
(a custom message type would mean rebuilding the micro-ROS library); the PC
builds the packet and the ESP32 only validates and forwards it, so the wire
format lives in one place (`mbot_bridge/packet.py`) and the ESP32 stays dumb;
QoS is best-effort with depth 1 because a late steering command is worse than
a dropped one. **Failsafe chain:** PC node loses its input → publishes
`speed=0`; WiFi/agent/PC dies → ESP32 stops forwarding → the MBot's Safety
task stops the motors after 500 ms. (The `ros2 param`/stale-input logic and
the reconnection state machine are the only non-trivial code; everything else
is plumbing.)

### 1. PC: build and run the publisher (ROS 2 Humble or newer)

```bash
cd week5_robotics_mbot/ros2_pc
colcon build --packages-select mbot_bridge
source install/setup.bash
ros2 run mbot_bridge packet_publisher          # waits for /steering; sends STOP until it arrives
```

Feed it a steering value (any node publishing `std_msgs/Float32` in [-1, 1]
works, e.g. one wrapping the Week 3/4 model):

```bash
ros2 topic pub -r 10 /steering std_msgs/msg/Float32 "{data: 0.5}"
ros2 topic echo /mbot/cmd_packet               # data: [170, 120, 20, 0, 198]
ros2 param set /mbot_packet_publisher speed 80 # live speed tuning (0-255)
```

`steering 0.5` × `steer_scale 40` = steer 20; the 5th byte is the XOR CRC.
Parameters: `speed`, `steer_scale`, `rate_hz` (keep above 2 Hz), `input_timeout_s`.

### 2. PC: run the micro-ROS agent (the WiFi endpoint the ESP32 talks to)

```bash
# Docker (replace humble with your ROS distro):
docker run -it --rm --net=host microros/micro-ros-agent:humble udp4 --port 8888 -v4
# or, if you built micro_ros_agent in your workspace:
ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888
```

PC and ESP32 must be on the same WiFi network, UDP 8888 allowed through the
PC firewall, and the agent should use the same `ROS_DOMAIN_ID` as the publisher.

### 3. ESP32: install and flash

1. Arduino IDE → Boards Manager → install **esp32** (Espressif). Board: *ESP32 Dev Module*.
2. Install **micro_ros_arduino** from https://github.com/micro-ROS/micro_ros_arduino
   (use the release/branch matching your ROS distro, and follow its README for the
   ESP32 core version it expects; the agent and the library must be the same distro).
3. Open `esp32_microros_bridge/esp32_microros_bridge.ino` (keep `mbot_packet.h` next to it).
4. Edit the block marked `EDIT THESE`: `WIFI_SSID`, `WIFI_PASS`, `AGENT_IP` (the PC's IP, `ip a` / `ipconfig`).
5. Upload. The on-board LED turns on when the agent connection is up; the USB serial
   monitor (115200) prints `agent:connected forwarded:N dropped:N` once per second.

### 4. Wire the ESP32 to the MBot

| ESP32 | MBot MegaPi |
|---|---|
| GPIO17 (TX2) | UART0 RX (Arduino pin 0 / RX0) |
| GND | GND |
| GPIO16 (RX2) | **leave unconnected**: the MBot's TX is 5 V, the ESP32 is 3.3 V |

The firmware's UART is UART0, the same one the USB programming cable uses, so:
**disconnect the ESP32 TX wire while uploading firmware to the MBot** (a driven
RX0 breaks uploads), and don't have the USB serial monitor open while the car runs.
Check your MegaPi's pinout for where UART0 RX is exposed. A 3.3 V TX into a 5 V
AVR RX is generally read as a valid high, but verify on your board.

### 5. Bring-up order (each step proves one link; wheels off the ground)

1. Publisher + `ros2 topic echo /mbot/cmd_packet` → packets visible on the PC.
2. Agent + ESP32 only (MBot not wired) → serial monitor shows `forwarded` counting up with `dropped:0`.
3. Wire to the MBot, publish `/steering` → LEDs go white (comms OK), wheels follow steering.
4. Stop `ros2 topic pub` → wheels stop within ~0.5 s (stale input). Kill the agent → wheels stop and LEDs go red.

| Symptom | Likely cause |
|---|---|
| ESP32 monitor stays `waiting` | agent not running, wrong `AGENT_IP`/port, firewall, different WiFi network, ROS distro mismatch |
| `dropped` counts up | something else publishes on `/mbot/cmd_packet`, or the payload isn't exactly 5 bytes |
| `forwarded` counts up, MBot LEDs stay red | wiring/GND, baud mismatch, or ESP32 TX not on the MBot's UART0 RX |
| Works, then motors stutter | WiFi jitter: lower `rate_hz` only if the link is overloaded; keep it above 2 Hz |


## Connecting back to the rest of the course 

`host_side/` is the wired alternative (laptop → USB serial → MBot, no ROS) showing how a laptop running
the exact steering CNN from Week 3/4 can drive this car for real:

```bash
cd week5_robotics_mbot/host_side
pip install -r requirements.txt
python3 live_steering_demo.py --model ../../week3_steering_model/data/steering_cnn.pt --port /dev/ttyUSB0
```

`mbot_serial.py`'s `build_packet`/`compute_crc` are a byte-for-byte match
to this firmware's `receivePacket`/`computeCRC` — verified against a
Python re-implementation of the firmware's decode logic across edge
cases (0, 255, -128, 127, etc.) before being included here.

This script is a demo to adapt, not a finished product — it drives at a
constant speed with only steering from the model; combining it with
real speed control, obstacle avoidance, etc. is further work.

## Safety notes
- Always test with wheels off the ground before a floor/track test.
- Keep a hand near the power switch during the first few runs of any
  new TODO implementation.
- The watchdog (`vSafetyTask`) only protects against *lost comms* — a
  bad model prediction that's still arriving on time will still be
  obeyed. Keep speeds low while validating a new model on real hardware.
