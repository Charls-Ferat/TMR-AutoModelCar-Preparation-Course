#include <Arduino_FreeRTOS.h>
#include <task.h>
#include <event_groups.h>
#include <semphr.h>

#include <avr/io.h>
#include <avr/interrupt.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <util/atomic.h>

#include "src/MeNewRGBLed.h"
#include "src/MeCollisionSensor.h"
#include <MeMegaPi.h>

// ======================= Constants =========================================
// UART protocol: [SYNC][SPEED][STEER][FLAGS][CRC]
// This is a fixed-size, framed protocol -- much easier to recover from
// noise/garbage on the wire than "read until newline".
#define BAUD_RATE               115200
#define SYNC_BYTE               0xAA
#define PACKET_SIZE             5
#define COMM_TIMEOUT_MS         500UL     // no valid packet in this long -> treat as "host is gone"

// Motor control
#define MAX_TURN_CORRECTION     120
#define TURN_SPEED              120
#define TURN_180_TIME           2900
#define STOP_TIME               300
#define MIN_MOTOR_SPEED         60

// Event bits: a FreeRTOS event group is just a shared bitfield that tasks
// can wait on, set, and clear -- cheaper than a mutex+bool when all you
// need is "has condition X happened?".
#define EVENT_COLLISION         (1 << 0)
#define EVENT_COMMS_OK          (1 << 1)

// ======================= Shared data structures =============================

// One decoded command from the host computer (e.g. your Week 3/4 steering
// model running on a laptop/Jetson, see ../host_side/).
typedef struct {
  uint8_t speed;
  int8_t steer;
  uint8_t flags;
} Packet;

// ---- Hardware objects ----
MeNewRGBLed rgbled_67(67, 4);
MeNewRGBLed rgbled_68(68, 4);

MeMegaPiDCMotor motor_1(1);
MeMegaPiDCMotor motor_9(9);
MeMegaPiDCMotor motor_2(2);
MeMegaPiDCMotor motor_10(10);

MeCollisionSensor collision_65(65);
MeCollisionSensor collision_66(66);

// ---- FreeRTOS objects ----
// `latestPacket` is written by vUARTTask and read by vMotionTask -- two
// different tasks touching the same variable is a classic race condition,
// so every access to it is wrapped in packetMutex.
Packet latestPacket = {0, 0, 0};
SemaphoreHandle_t packetMutex;

// All motor writes go through motorMutex. Two tasks could otherwise try to
// drive the motors at the same moment (e.g. Motion driving forward while
// Collision is mid-U-turn) and fight each other.
SemaphoreHandle_t motorMutex;

// Our one event group, holding both EVENT_COMMS_OK and EVENT_COLLISION bits.
EventGroupHandle_t systemEvents;

// Time base = FreeRTOS tick (~15 ms on this port, watchdog-driven).
// Plenty of resolution for a 500 ms comms timeout. No hardware timer
// or ISR of our own, so nothing can clash with the Makeblock Servo ISRs.
// TickType_t may be >8 bits, so reads/writes shared between tasks are
// wrapped in ATOMIC_BLOCK (avr-libc, not Arduino).
volatile TickType_t lastPacketTick = 0;

void markPacketReceived() {
  TickType_t now = xTaskGetTickCount();
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    lastPacketTick = now;
  }
}

// Unsigned subtraction stays correct across tick-counter rollover.
TickType_t packetAgeTicks() {
  TickType_t now = xTaskGetTickCount();
  TickType_t last;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    last = lastPacketTick;
  }
  return now - last;
}

// ======================= Small math helpers =================================

int16_t mapValue(
    int16_t x,
    int16_t inMin,
    int16_t inMax,
    int16_t outMin,
    int16_t outMax) {
  return (int16_t)(
      ((int32_t)(x - inMin) * (outMax - outMin))
      / (inMax - inMin)
      + outMin);
}

int16_t constrainValue(int16_t x, int16_t minVal, int16_t maxVal) {
  if (x < minVal) {
    return minVal;
  }

  if (x > maxVal) {
    return maxVal;
  }

  return x;
}

// DC motors often stall or buzz instead of turning below some minimum PWM.
// This snaps any nonzero-but-too-small command up to that minimum so "a
// little bit of correction" doesn't turn into "no correction at all".
int16_t applyDeadzone(int16_t value) {
  if (value == 0) {
    return 0;
  }

  if (value > 0 && value < MIN_MOTOR_SPEED) {
    return MIN_MOTOR_SPEED;
  }

  if (value < 0 && value > -MIN_MOTOR_SPEED) {
    return -MIN_MOTOR_SPEED;
  }

  return value;
}

// ======================= Motor control (plain code, no RTOS here) ===========
// Nothing in this section talks to FreeRTOS -- it's just wiring. Keeping
// hardware control free of scheduling logic makes both halves easier to
// reason about and test independently.

void motorForwardLeftRun(int16_t speed) {
  motor_10.run(-speed);
}

void motorForwardRightRun(int16_t speed) {
  motor_1.run(speed);
}

void motorBackLeftRun(int16_t speed) {
  motor_2.run(-speed);
}

void motorBackRightRun(int16_t speed) {
  motor_9.run(speed);
}

void stopMotors() {
  motorForwardLeftRun(0);
  motorForwardRightRun(0);
  motorBackLeftRun(0);
  motorBackRightRun(0);
}

void rotateInPlace(int16_t speed) {
  motorForwardLeftRun(speed);
  motorBackLeftRun(speed);
  motorForwardRightRun(-speed);
  motorBackRightRun(-speed);
}

// Blocking by design: this is only ever called from inside vCollisionTask
// while motorMutex is held, so "blocking" here means "this task waits",
// not "the whole system freezes" -- other tasks keep running normally.
void performUTurn() {
  stopMotors();
  vTaskDelay(pdMS_TO_TICKS(STOP_TIME));

  rotateInPlace(TURN_SPEED);
  vTaskDelay(pdMS_TO_TICKS(TURN_180_TIME));

  stopMotors();
  vTaskDelay(pdMS_TO_TICKS(STOP_TIME));
}

// Differential-drive steering: `steer` in [-40, 40] gets rescaled to a
// motor-speed correction, added to one side and subtracted from the other.
void lineFollowDrive(int16_t speed, int8_t steer) {
  int16_t correction = mapValue(
      steer,
      -40,
      40,
      -MAX_TURN_CORRECTION,
      MAX_TURN_CORRECTION);

  int16_t leftSpeed = constrainValue(speed + correction, -255, 255);
  int16_t rightSpeed = constrainValue(speed - correction, -255, 255);

  leftSpeed = applyDeadzone(leftSpeed);
  rightSpeed = applyDeadzone(rightSpeed);

  motorForwardLeftRun(leftSpeed);
  motorBackLeftRun(leftSpeed);
  motorForwardRightRun(rightSpeed);
  motorBackRightRun(rightSpeed);
}

// ======================= UART (Arduino Serial, interrupt-driven RX) =========
// TEACHING POINT -- why not raw UCSR0/UDR0 registers?
//   * The AVR UART hardware holds only ~2 received bytes.
//   * Arduino_FreeRTOS ticks off the watchdog timer: 1 tick = ~15 ms
//     (WDTO_15MS default), so vTaskDelayUntil(&lastWake, 1) in vUARTTask
//     is a ~15 ms period, NOT 1 ms.
//   * A 5-byte packet at 115200 baud arrives in ~0.4 ms. If it arrives
//     back-to-back (the ESP32 bridge does exactly that) and we only poll
//     the hardware every ~15 ms, bytes 3-5 are overwritten -> CRC fails.
//   * Serial.begin() enables the RX interrupt, which copies every byte
//     into a 64-byte ring buffer, so the task can poll as slowly as it
//     likes. The UART_* wrappers below keep the rest of the code unchanged.

void UART_init(void) {
  Serial.begin(BAUD_RATE);
}

void UART_sendChar(char c) {
    Serial.write(c);
}

void UART_sendString(const char *str) {
    while (*str) {
        UART_sendChar(*str++);
    }
}

uint8_t UART_available(void) {
    return Serial.available() > 0;
}

uint8_t UART_readByte(void) {
    return (uint8_t)Serial.read();
}

// ======================= Packet decoder ======================================
// XOR checksum: simple, cheap, and enough to catch the kind of single/few
// -bit corruption you get from a noisy wire -- not cryptographically
// strong, which is fine for a trusted wired link between board and host.
uint8_t computeCRC(const uint8_t *data, uint8_t length) {
  uint8_t crc = 0;

  for (uint8_t i = 0; i < length; i++) {
    crc ^= data[i];
  }

  return crc;
}

// If a CRC check fails, the sync byte we thought we found may actually be
// data from the *middle* of a packet. This scans the rest of the buffer
// for another SYNC_BYTE candidate instead of throwing everything away,
// so we resynchronize faster after noise on the line.
uint8_t resyncPacketBuffer(uint8_t *buffer) {
  for (uint8_t position = 1; position < PACKET_SIZE; position++) {
    if (buffer[position] == SYNC_BYTE) {
      uint8_t remaining = PACKET_SIZE - position;
      memmove(buffer, &buffer[position], remaining);
      return remaining;
    }
  }

  return 0;
}

// A tiny state machine: fill `buffer` byte by byte until we have a full
// packet, validate it, and reset. `static` locals keep this state alive
// between calls without needing a global or a struct passed around.
bool receivePacket(Packet *packet) {
  static uint8_t buffer[PACKET_SIZE];
  static uint8_t index = 0;

  while (UART_available()) {
    uint8_t value = UART_readByte();

    if (index == 0) {
      if (value == SYNC_BYTE) {
        buffer[0] = value;
        index = 1;
      }
      continue; // not a sync byte while hunting for one -> just discard it
    }

    buffer[index++] = value;

    if (index < PACKET_SIZE) {
      continue;
    }

    uint8_t receivedCRC = buffer[PACKET_SIZE - 1];
    uint8_t calculatedCRC = computeCRC(buffer, PACKET_SIZE - 1);

    if (receivedCRC == calculatedCRC) {
      packet->speed = buffer[1];
      packet->steer = (int8_t)buffer[2];
      packet->flags = buffer[3];
      index = 0;
      return true;
    }

    index = resyncPacketBuffer(buffer);
  }

  return false;
}

// ======================= FreeRTOS tasks ======================================
// Five tasks, each owning one clear responsibility. Shared state
// (latestPacket, motors, event bits) is the only thing that crosses task
// boundaries, and always through a mutex or the event group -- never a
// bare shared variable.

// Reads raw bytes off UART, decodes complete packets, and publishes the
// latest one under packetMutex. Also "pets the watchdog" by recording
// when the last good packet arrived.
void vUARTTask(void *pvParameters) {
  UART_sendString("UART");
  (void)pvParameters;
  Packet packet;
  TickType_t lastWake = xTaskGetTickCount();

  while (1) {
    uint8_t packetsProcessed = 0;

    // Drain up to 8 packets per pass so a burst of queued bytes doesn't
    // starve the other tasks of CPU time before we yield.
    while (receivePacket(&packet)) {
      if (xSemaphoreTake(packetMutex, portMAX_DELAY) == pdTRUE) {
        latestPacket = packet;
        xSemaphoreGive(packetMutex);
      }

      markPacketReceived();
      xEventGroupSetBits(systemEvents, EVENT_COMMS_OK);

      packetsProcessed++;
      if (packetsProcessed >= 8) {
        break;
      }
    }

    // vTaskDelayUntil (not vTaskDelay) keeps this task on a precise,
    // drift-free period regardless of how long the loop body took.
    vTaskDelayUntil(&lastWake, 1);
  }
}

// Purely cosmetic status indicator -- deliberately low priority and a
// slow (200ms) period, since LEDs never need to be timing-critical.
void vLEDTask(void *pvParameters) {
  UART_sendString("LEDs");
  (void)pvParameters;
  TickType_t lastWake = xTaskGetTickCount();

  while (1) {
    // Reading event bits needs no mutex: xEventGroupGetBits is itself
    // safe to call from any task/ISR context.
    EventBits_t bits = xEventGroupGetBits(systemEvents);

    if (bits & EVENT_COMMS_OK) {
      rgbled_67.setColor(2, 211, 211, 211); // white-ish = "connected"
      rgbled_68.setColor(2, 0, 0, 0);
    } else {
      rgbled_67.setColor(2, 0, 0, 0);
      rgbled_68.setColor(2, 211, 32, 32);   // red = "no host signal"
    }

    rgbled_67.show();
    rgbled_68.show();

    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(200));
  }
}

// The watchdog: if no valid packet has arrived recently, declare comms
// lost and force the motors to stop -- regardless of whatever stale
// command vMotionTask might otherwise still be holding onto.
void vSafetyTask(void *pvParameters) {
  UART_sendString("Safety");
  (void)pvParameters;
  TickType_t lastWake = xTaskGetTickCount();

  while (1) {
    if (packetAgeTicks() > pdMS_TO_TICKS(COMM_TIMEOUT_MS)) {
      xEventGroupClearBits(systemEvents, EVENT_COMMS_OK);

      // Non-blocking take (timeout 0): safety must never get stuck
      // waiting for a mutex someone else is holding -- if it can't get
      // the mutex *right now*, it just tries again next tick.
      if (xSemaphoreTake(motorMutex, 0) == pdTRUE) {
        stopMotors();
        xSemaphoreGive(motorMutex);
      }
    }

    vTaskDelayUntil(&lastWake, 1);
  }
}

// Turns the latest host command into actual motor output -- but only
// when comms are healthy and no collision override is active.
void vMotionTask(void *pvParameters) {
  UART_sendString("Motion");
  (void)pvParameters;
  Packet packet = {0, 0, 0};
  TickType_t lastWake = xTaskGetTickCount();

  while (1) {
    EventBits_t bits = xEventGroupGetBits(systemEvents);

    if ((bits & EVENT_COMMS_OK) && !(bits & EVENT_COLLISION)) {
      if (xSemaphoreTake(packetMutex, portMAX_DELAY) == pdTRUE) {
        packet = latestPacket;
        xSemaphoreGive(packetMutex);
      }

      if (xSemaphoreTake(motorMutex, portMAX_DELAY) == pdTRUE) {
        // Re-check the safety state AFTER acquiring motorMutex: the
        // world could have changed (comms dropped, collision started)
        // during however long we waited for the mutex.
        bits = xEventGroupGetBits(systemEvents);
        if ((bits & EVENT_COMMS_OK) && !(bits & EVENT_COLLISION)) {
          lineFollowDrive(packet.speed, packet.steer);
        } else {
          stopMotors();
        }
        xSemaphoreGive(motorMutex);
      }
    }

    vTaskDelayUntil(&lastWake, 1);
  }
}

// Highest-priority task (see setup() below): a collision must be able to
// preempt line-following immediately, regardless of what Motion is doing.
void vCollisionTask(void *pvParameters) {
  UART_sendString("Collision");
  (void)pvParameters;
  TickType_t lastWake = xTaskGetTickCount();

  while (1) {
    if (collision_65.isCollision() || collision_66.isCollision()) {
      xEventGroupSetBits(systemEvents, EVENT_COLLISION);

      if (xSemaphoreTake(motorMutex, portMAX_DELAY) == pdTRUE) {
        performUTurn();
        xSemaphoreGive(motorMutex);
      }

      xEventGroupClearBits(systemEvents, EVENT_COLLISION);
    }

    vTaskDelayUntil(&lastWake, 1);
  }
}

// ======================= Setup and loop ======================================

void setup() {
  UART_init();
  UART_sendString("Setup");

  stopMotors();                          // motors off before anything else can touch them

  packetMutex = xSemaphoreCreateMutex();
  motorMutex = xSemaphoreCreateMutex();
  systemEvents = xEventGroupCreate();

  // Fail loudly (and safely) if RTOS object creation ran out of heap,
  // rather than limping along with a NULL handle that will crash later.
  if (packetMutex == NULL || motorMutex == NULL || systemEvents == NULL) {
    stopMotors();
    while (1) {
    }
  }

  rgbled_67.fillPixelsBak(0, 2, 1);
  rgbled_68.fillPixelsBak(0, 2, 1);

  // PWM timer configuration for the motor driver outputs.
  TCCR1A = _BV(WGM10);
  TCCR1B = _BV(CS11) | _BV(WGM12);

  TCCR2A = _BV(WGM21) | _BV(WGM20);
  TCCR2B = _BV(CS21);

  rgbled_67.setColor(0, 0, 0, 0);
  rgbled_67.show();
  rgbled_68.setColor(0, 0, 0, 0);
  rgbled_68.show();

  xEventGroupClearBits(systemEvents, EVENT_COMMS_OK);
  markPacketReceived();

  // Priority 2 for Collision, priority 1 for everything else: FreeRTOS
  // will always run a ready higher-priority task over a lower-priority
  // one, so a collision event preempts line-following almost instantly
  // instead of waiting its turn in a round-robin.
  bool tasksCreated =
      xTaskCreate(vCollisionTask, "Collision", 256, NULL, 2, NULL) == pdPASS
      && xTaskCreate(vUARTTask, "UART", 256, NULL, 1, NULL) == pdPASS
      && xTaskCreate(vSafetyTask, "Safety", 256, NULL, 1, NULL) == pdPASS
      && xTaskCreate(vMotionTask, "Motion", 256, NULL, 1, NULL) == pdPASS
      && xTaskCreate(vLEDTask, "LED", 192, NULL, 1, NULL) == pdPASS;

  if (!tasksCreated) {
    UART_sendString("failed");
    stopMotors();
    while (1) {
    }
  }

  vTaskStartScheduler();

  // vTaskStartScheduler() only returns if the scheduler couldn't start
  // (e.g. out of heap for the idle task) -- this line should be
  // unreachable on a correctly configured board.
  stopMotors();
  UART_sendString("scheduler failed to start");
  while (1) {
  }
}

void loop() {
  // Intentionally empty: FreeRTOS's scheduler owns the CPU after
  // vTaskStartScheduler(), so Arduino's loop() never actually runs.
}
