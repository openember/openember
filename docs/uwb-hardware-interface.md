# UWB Hardware Interface

UWB follows the IMU layering: `IUwb` sensor interface → model/protocol driver → HI endpoint → Link `sensor.v1.UwbObservation`. The HI process owns the serial port; a Web page or motion consumer must subscribe through Link rather than open it again.

## Implementation and extension

- `components/sensor/include/openember/sensor/uwb.hpp`: sensor-domain samples, validity, capabilities and cancellable reads, without Protobuf or Link dependencies.
- `components/sensor/uwb`: explicit `UwbDriverRegistry`. Built-ins are `mock` and optionally `one1000`; no USB-based protocol guessing or silent fallback.
- `components/sensor/drivers/one1000`: independent native C++ V3 TLV decoder and Linux/LPIO read-only UART driver.
- `services/hardware_interface/.../uwb_endpoint_factory.hpp`: `MakeUwbEndpoint(config, context, unique_ptr<IUwb>)`. Products can inject a different driver or register a `(type, driver)` endpoint factory without modifying the HI owner.

Configure model and protocol separately. A shared vendor name or USB converter is not evidence of protocol compatibility. Public observations use SI units and an anchor measurement frame. Optional settings and upgrade capabilities are currently false. Future implementations should add separate optional interfaces executed by the same owner, serialize reads and maintenance, stop acquisition during upgrade, and start a new observation clock domain after restart. No configuration/upgrade RPC or persistence API is promised by this version.

## ONE1000 / UT200-TD profile

`driver: one1000`, `protocol: one1000-v3`, `model: ONE1000` (also accepts the documented ONE1000-B1 V3 profile). The serial host defaults to **115200, 8N1, no flow control**. UT200-TD is the remote tag, not the local UART sensor model.

The device must already be bound and ranging, using its supported self-start configuration or external BLE negotiation. This driver sends no binding, ranging, configuration, reset or upgrade commands. Heartbeats alone do not produce observations. Opening the UART configures host termios, flushes prior host RX input, obtains flock/TIOCEXCL ownership, and restores host settings on stop; this does not save settings to the device.

V3 framing is `55 AA | seq8 | TLV length LE16 | TLVs | CRC BE16`. CRC16-XMODEM covers only TLV bytes. Limits: 4096 TLV bytes/frame, 128 queued observations, 64 peer/protocol progress records; overflow is counted. Invalid CRC resynchronizes, invalid TLV boundaries discard the entire batch, incomplete input expires after 500 ms idle. Malformed data never refreshes measurement validity.

| TLV | Observation |
| --- | --- |
| C5 | Range and azimuth; optional vendor pitch becomes `elevation = 90° − pitch`, following the vendor's `distance*sin(pitch)` horizontal projection. Invalid/missing pitch does not become elevation=0. C5 index is not assumed to be an anchor ID; optional configured anchor_id fills the missing ID. Tag ID 0 is legitimate. |
| C8 | Native XY is preserved independently of range/azimuth; elevation/Z remain unavailable. States 0 and −1 are usable; −2, −3 and undocumented states remain invalid. The vendor example's state=1 is deliberately **not** considered valid; its numeric state appears in the driver warning. |
| 59 | Running-state notification counted diagnostically; not a target measurement. |

Device send-time milliseconds and C5 index are used only for duplicate/regression filtering; send time is not an acquisition timestamp. Receive time is captured at the serial read, public sequence advances for accepted observations, and each start creates a new host clock domain. The 8-bit envelope sequence is not used as freshness proof. Counter wrap is handled; an unexpected device reset/regression requires an explicit owner restart rather than replaying cached values. Serial disconnect is terminal until restart; no automatic reconnect is implemented.

## Coordinate application

The driver converts native units and pitch semantics into canonical SI. HI applies the configured angle signs/offsets **once**, derives XYZ only from a complete valid spherical measurement, or rotates/reflects native XY without replacing it with a range projection. `angles.unit` describes wire input; ONE1000 requires degrees and does not convert an already normalized sample a second time.

The published frame remains `uwb_link` at the anchor origin. HI validates mounting metadata and stamps its revision but **does not apply the robot mounting transform**. Consumers may use `p_body = R * p_sensor + t` with the product extrinsics. Never rename a frame without transforming its coordinates or feed an HI-normalized observation back through raw angle conversion. Native XY without Z cannot in general be transformed into a full body-frame point for an arbitrary 3D mounting.

## Build and run

Enable `OPENEMBER_SENSOR_ONE1000`, `OPENEMBER_HARDWARE_ENDPOINT_UWB` with the sensor, LPIO, Link, messages, YAML and HI service dependencies. Product Kconfig exposes `PRODUCT_BUILD_REAL_UWB` to select the driver and endpoint; it does not enable or launch hardware automatically. Local development requires the sibling openember-msgs revision containing native Cartesian validity (UWB contract capability 2); there is no incompatible renumbering of existing fields.

From a configured standalone core build:

```bash
cmake -S . -B build-regression \
  -DOPENEMBER_MSGS_SOURCE=LOCAL \
  -DOPENEMBER_MSGS_LOCAL_SOURCE=../openember-msgs \
  -DOPENEMBER_SENSOR_ONE1000=ON \
  -DOPENEMBER_HARDWARE_ENDPOINT_UWB=ON
cmake --build build-regression --target openember_hardware_interface test_one1000_uwb test_uwb_endpoint --parallel 4
ctest --test-dir build-regression -R '^(one1000_|uwb_endpoint)' --output-on-failure
```

Tests require the repository's normal native test configuration. They use vendor golden frames and PTYs: fragmentation, CRC/TLV recovery, invalid/missing channels, unknown C8 states, exclusive ownership/no device TX, duplicates/wrap, cancellation/disconnect, UART restoration, configuration rejection, and UART → driver → HI → Link publication. No physical module or motion acceptance is claimed.

Product runtime configuration and commands: [quadruped UWB](../../openember-quadruped/docs/uwb-coordinates.md). Keep one device owner; do not run GeekUWB against the same UART simultaneously. The first integration should be read-only with the tag placed in known front/left/above directions, independently of motor control.

## Sources

Protocol implementation is based on the local vendor documents provided for this task:

- `robot-docs/static/file/UWB/2.全迹机器人UWB资料/锚点：ONE1000/软件/串口通信协议和解析参考/ONE1000_AOA定位和雷达_串口协议_V3.3_261020.pdf`, C5/C8 sections.
- The same ONE1000 software directory, `极坐标和XY坐标转换/ONE1000极坐标换算到XY坐标_V0.1_20260114.pdf`.
- Cross-check: `Tools/GeekUWB/crates/geekuwb-core/src/one.rs`, `docs/protocol_drivers.md`, `docs/data_and_coordinates.md` (Apache-2.0 project). This is a native C++ implementation, not a runtime dependency on GeekUWB. Its physical-device evidence does not replace OpenEmber hardware acceptance.

Settings, firmware upgrades, BLE binding, Web visualization, target tracking and following remain future work.

The HI executable accepts `--connect <locator>` (default tcp/127.0.0.1:7447)
and notifies launch_manager after configured endpoints have started. Product
P05W provides a separate UWB-only Web preview launch; see the product UWB guide.
