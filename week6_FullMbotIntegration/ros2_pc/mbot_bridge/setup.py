from setuptools import setup

package_name = "mbot_bridge"

setup(
    name=package_name,
    version="0.1.0",
    packages=[package_name],
    data_files=[
        ("share/ament_index/resource_index/packages", ["resource/" + package_name]),
        ("share/" + package_name, ["package.xml"]),
    ],
    install_requires=["setuptools"],
    zip_safe=True,
    maintainer="TMR course instructor",
    maintainer_email="you@example.com",
    description="Publishes the MBot 5-byte steering packet over ROS 2",
    license="MIT",
    entry_points={
        "console_scripts": [
            "packet_publisher = mbot_bridge.packet_publisher:main",
        ],
    },
)
