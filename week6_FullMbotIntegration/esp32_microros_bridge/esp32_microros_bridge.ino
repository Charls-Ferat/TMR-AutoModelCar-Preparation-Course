/*
  ESP32 micro-ROS bridge:  ROS 2 (WiFi)  ->  ESP32  ->  UART  ->  MBot MegaPi

  Subscribes to /mbot/cmd_packet (std_msgs/UInt8MultiArray, 5 bytes, published by
  the PC node `mbot_bridge packet_publisher`), checks SYNC + CRC, and writes the
  same 5 bytes to the MBot on Serial2.

  Failsafe chain (nothing to program, just to know): if WiFi, the agent or the PC
  node dies, this sketch stops forwarding, the MBot receives no packets, and its
  Safety task stops the motors after COMM_TIMEOUT_MS (500 ms).

  Needs (see ../README.md):  ESP32 board package, micro_ros_arduino library, and a
  micro-ROS agent running on the PC (UDP, same port as AGENT_PORT below).

  Wiring (3.3 V logic, classic ESP32 DevKit):
      ESP32 GPIO17 (TX2)  ->  MBot UART0 RX
      ESP32 GND           ->  MBot GND
      Do NOT connect MBot TX to ESP32 RX: it is 5 V.
*/

#include <micro_ros_arduino.h>
#include <rcl/rcl.h>
#include <rclc/rclc.h>
#include <rclc/executor.h>
#include <rmw_microros/rmw_microros.h>
#include <std_msgs/msg/u_int8_multi_array.h>

#include "mbot_packet.h"

// ============================== EDIT THESE ==================================
char WIFI_SSID[] = "YOUR_WIFI_NAME";
char WIFI_PASS[] = "YOUR_WIFI_PASSWORD";
IPAddress AGENT_IP(192, 168, 1, 100);      // the PC running the micro-ROS agent
const uint16_t AGENT_PORT = 8888;

#define MBOT_BAUD    115200                // must match BAUD_RATE in the MBot firmware
#define MBOT_TX_PIN  17                    // Serial2 TX -> MBot RX
#define MBOT_RX_PIN  16                    // Serial2 RX, unused (leave unconnected)
// ============================================================================

#define PACKET_TOPIC "/mbot/cmd_packet"

rcl_allocator_t allocator;
rclc_support_t support;
rcl_node_t node;
rcl_subscription_t subscription;
rclc_executor_t executor;

std_msgs__msg__UInt8MultiArray msg;
static uint8_t rxBuffer[16];               // room for the message payload (we expect 5)

uint32_t forwarded = 0;
uint32_t dropped = 0;

// Called by the executor for every received message.
void onPacket(const void *msgin) {
  const std_msgs__msg__UInt8MultiArray *m = (const std_msgs__msg__UInt8MultiArray *)msgin;

  if (!mbotPacketValid(m->data.data, m->data.size)) {
    dropped++;
    return;
  }
  Serial2.write(m->data.data, MBOT_PACKET_SIZE);
  forwarded++;
}

bool createEntities() {
  allocator = rcl_get_default_allocator();
  if (rclc_support_init(&support, 0, NULL, &allocator) != RCL_RET_OK) return false;
  if (rclc_node_init_default(&node, "mbot_esp32_bridge", "", &support) != RCL_RET_OK) return false;

  // Best effort to match the publisher: a late packet is useless, don't retransmit it.
  if (rclc_subscription_init_best_effort(
          &subscription, &node,
          ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, UInt8MultiArray),
          PACKET_TOPIC) != RCL_RET_OK) return false;

  if (rclc_executor_init(&executor, &support.context, 1, &allocator) != RCL_RET_OK) return false;
  if (rclc_executor_add_subscription(&executor, &subscription, &msg, &onPacket, ON_NEW_DATA) != RCL_RET_OK) return false;
  return true;
}

void destroyEntities() {
  rmw_context_t *rmw_context = rcl_context_get_rmw_context(&support.context);
  (void)rmw_uros_set_context_entity_destroy_session_timeout(rmw_context, 0);

  rcl_subscription_fini(&subscription, &node);
  rclc_executor_fini(&executor);
  rcl_node_fini(&node);
  rclc_support_fini(&support);
}

// Reconnection state machine (WiFi/agent can come and go; the car must survive that).
enum State { WAITING_AGENT, AGENT_AVAILABLE, AGENT_CONNECTED, AGENT_DISCONNECTED };
State state = WAITING_AGENT;

// True once every `periodMs`; `last` is that caller's own timestamp.
bool every(uint32_t periodMs, uint32_t &last) {
  if (millis() - last < periodMs) return false;
  last = millis();
  return true;
}

void setup() {
  Serial.begin(115200);                                          // USB debug output
  Serial2.begin(MBOT_BAUD, SERIAL_8N1, MBOT_RX_PIN, MBOT_TX_PIN); // to the MBot
  pinMode(LED_BUILTIN, OUTPUT);

  set_microros_wifi_transports(WIFI_SSID, WIFI_PASS, AGENT_IP, AGENT_PORT);

  // Static storage for the incoming message (no malloc on the microcontroller).
  msg.data.data = rxBuffer;
  msg.data.size = 0;
  msg.data.capacity = sizeof(rxBuffer);
  msg.layout.dim.data = NULL;
  msg.layout.dim.size = 0;
  msg.layout.dim.capacity = 0;
  msg.layout.data_offset = 0;
}

void loop() {
  static uint32_t tPing = 0, tReport = 0;

  switch (state) {
    case WAITING_AGENT:
      if (every(500, tPing)) {
        state = (RMW_RET_OK == rmw_uros_ping_agent(100, 1)) ? AGENT_AVAILABLE : WAITING_AGENT;
      }
      break;

    case AGENT_AVAILABLE:
      state = createEntities() ? AGENT_CONNECTED : WAITING_AGENT;
      if (state == WAITING_AGENT) destroyEntities();
      break;

    case AGENT_CONNECTED:
      if (every(200, tPing)) {
        state = (RMW_RET_OK == rmw_uros_ping_agent(100, 1)) ? AGENT_CONNECTED : AGENT_DISCONNECTED;
      }
      if (state == AGENT_CONNECTED) rclc_executor_spin_some(&executor, RCL_MS_TO_NS(10));
      break;

    case AGENT_DISCONNECTED:
      destroyEntities();
      state = WAITING_AGENT;
      break;
  }

  digitalWrite(LED_BUILTIN, state == AGENT_CONNECTED);   // LED on = agent connected

  if (every(1000, tReport)) {
    Serial.printf("agent:%s forwarded:%lu dropped:%lu\n",
                  state == AGENT_CONNECTED ? "connected" : "waiting",
                  (unsigned long)forwarded, (unsigned long)dropped);
  }
}
