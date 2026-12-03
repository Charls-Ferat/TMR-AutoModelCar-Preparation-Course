"""
packet_publisher -- turns a steering value into the MBot's 5-byte packet and
publishes it at a fixed rate for the ESP32 (micro-ROS) to forward over UART.

    /steering  (std_msgs/Float32, -1..1)  --->  [this node]  --->  /mbot/cmd_packet
                                                                    (std_msgs/UInt8MultiArray, 5 bytes)

Safety: if no /steering message arrived within `input_timeout_s`, the node keeps
publishing but with speed=0 (an explicit "stop"), so a crashed model node
stops the car instead of leaving the last command running.

Live-tunable:   ros2 param set /mbot_packet_publisher speed 80
"""
import rclpy
from rclpy.node import Node
from rclpy.qos import HistoryPolicy, QoSProfile, ReliabilityPolicy
from std_msgs.msg import Float32, UInt8MultiArray

from .packet import build_packet, steering_to_packet


class PacketPublisher(Node):
    def __init__(self):
        super().__init__("mbot_packet_publisher")

        self.declare_parameter("speed", 120)              # 0..255, forward speed
        self.declare_parameter("steer_scale", 40.0)       # steering 1.0 -> this many steer units
        self.declare_parameter("rate_hz", 20.0)           # packets per second (needs > 2 Hz: firmware timeout is 500 ms)
        self.declare_parameter("input_timeout_s", 0.5)    # no /steering for this long -> stop
        self.declare_parameter("steering_topic", "/steering")
        self.declare_parameter("packet_topic", "/mbot/cmd_packet")

        # Best effort + depth 1: an old steering command is worthless, never queue it.
        qos = QoSProfile(reliability=ReliabilityPolicy.BEST_EFFORT,
                         history=HistoryPolicy.KEEP_LAST, depth=1)
        self.publisher = self.create_publisher(
            UInt8MultiArray, self.get_parameter("packet_topic").value, qos)
        self.create_subscription(
            Float32, self.get_parameter("steering_topic").value, self.on_steering, 10)

        self.steering = 0.0
        self.last_input = None      # rclpy Time of the last /steering message
        self.was_stale = True       # to log only on state changes

        self.create_timer(1.0 / self.get_parameter("rate_hz").value, self.on_timer)
        self.get_logger().info(
            f"Waiting for {self.get_parameter('steering_topic').value} "
            f"-> publishing packets on {self.get_parameter('packet_topic').value}")

    def on_steering(self, msg: Float32):
        self.steering = msg.data
        self.last_input = self.get_clock().now()

    def input_is_stale(self) -> bool:
        if self.last_input is None:
            return True
        age_s = (self.get_clock().now() - self.last_input).nanoseconds / 1e9
        return age_s > self.get_parameter("input_timeout_s").value

    def on_timer(self):
        stale = self.input_is_stale()
        if stale != self.was_stale:
            self.get_logger().warn("No steering input: sending STOP") if stale \
                else self.get_logger().info("Steering input OK: driving")
            self.was_stale = stale

        if stale:
            packet = build_packet(speed=0, steer=0)
        else:
            packet = steering_to_packet(self.steering,
                                        self.get_parameter("speed").value,
                                        self.get_parameter("steer_scale").value)

        msg = UInt8MultiArray()
        msg.data = list(packet)
        self.publisher.publish(msg)


def main(args=None):
    rclpy.init(args=args)
    node = PacketPublisher()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == "__main__":
    main()
