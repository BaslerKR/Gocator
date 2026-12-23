# Gocator

Gocator is a C++17 acquisition and configuration facade for LMI Gocator sensors using the GoPxL SDK.

## Capabilities

- Discover sensors and open a connection by IP address or `address:port` target.
- Receive `GoDataSet` image, profile or surface payloads through registered callbacks.
- Configure scan length, scan mode, exposure, intensity, and uniform spacing.
- Read parameter schemas and values or write individual scanner and sensor parameters through the REST resources; scanner resources include firmware-exposed motion and alignment settings.
- Preserve schema-provided numeric precision and increments in the typed parameter descriptors consumed by the host device panel, including sub-unit spacing values.
- Ship a Playground Plugin SDK v1 device package (`playground_add_device_plugin()`): the standard host panel shows System/Scanner/Sensor parameters with their schema groups, levels and units, and capture runs Live or as a Single dataset.
- Subscribe the Scanner and Sensor resources while connected: setting changes made by another client (or a scan-mode change that adds/removes leaves) refresh the declared parameters instead of being read from a stale cache.

## Requirements

- CMake 3.20 or newer and a C++17 compiler.
- A GoPxL SDK whose headers and libraries match the target operating system, architecture, compiler, and build configuration.
- The installed Playground Plugin SDK and a Qt 6.12.0 kit when the Playground device plugin is built. Plugin code includes no Qt header; Qt is needed only to build the SDK runtime part and the tests.

The repository-local SDK layout is documented in [GoPxL-SDK/README.md](GoPxL-SDK/README.md). Set `GOPXL_SDK_DIR` to another compatible SDK root when necessary. Automatic selection supports only the architectures represented by the bundled directories and resolves Debug separately under multi-config generators. `GOPXL_PLATFORM_DIR` overrides the automatic directory for every configuration; the caller is then responsible for supplying a configuration-compatible SDK directory.

Consumers that stage SDK runtimes can read `GOCATOR_GOPXL_SDK_DIR`, `GOCATOR_GOPXL_PLATFORM_DIR`, `GOCATOR_GOPXL_PLATFORM_DIR_DEBUG`, and `GOCATOR_GOPXL_PLATFORM_DIR_RELEASE` from the `gocator_core` target. These properties are the module-owned selection result; consumers must not duplicate the platform map.

## Integration

```cmake
add_subdirectory(path/to/Gocator/C++ Gocator-build)
target_link_libraries(consumer PRIVATE gocator_core)
```

Configuring the core never searches for or links Qt. There is no widget target: the Playground device package is widget-free and the host device panel owns discovery, connect, Single, Live and feature browsing. The scan settings the retired widget applied before a grab are ordinary typed parameters; a consumer writes them through the same `setParameterValue` route before `source.start`.

The optional Playground adapter is disabled by default. Enable `GOCATOR_BUILD_PLAYGROUND_ADAPTER` only when the neutral GraphicsEngine contract target is available (the installed Plugin SDK provides it). Consumers that want owned frames link `Gocator::PlaygroundAdapter` and call `GocatorDataSetGraphicsFrameAdapter::fillFrame()` on a `GraphicsFrameBuilder`; GDP conversion stays there.

The Playground device plugin is built against the installed Plugin SDK v1 with one `playground_add_device_plugin()` call in `C++/CMakeLists.txt`. Enable `GOCATOR_BUILD_PLAYGROUND_PLUGIN` (which enables the adapter) and point `CMAKE_PREFIX_PATH` at the installed SDK and Qt. The plugin sources include only `<Playground/DevicePlugin.h>`, the neutral GraphicsEngine headers and vendor headers; the SDK owns the device thread, Single, busy refusal, lifetimes and log limits.

## Acquisition Contract

```cpp
#include "Gocator.h"

Gocator sensor;
const auto devices = sensor.discoverDevices();
if (!devices.empty()) {
    const auto& target = devices.front();
    const std::string targetId = target.address + ":" + std::to_string(target.controlPort);
    if (sensor.open(targetId)) {
        sensor.setScanMode(Gocator::SurfaceMode);
        sensor.registerGrabCallback(
            [](const GoPxLSdk::GoDataSet& dataSet, std::size_t sequence) {
                // Consume dataSet during this callback.
            });
        sensor.grab();
    }
}
```

Grab callbacks run on the module's receive path. Keep callbacks bounded and dispatch connection or acquisition commands to another thread so the receive path can finish before Stop or Disconnect drains it. Avoid synchronous logging or GUI access there. `grab()` returns whether reception started, including finite grabs that finish before the caller observes the grabbing state. Disconnect settles the local connection and GDP state before publishing status changes. If device Stop fails, `close(true)` reports that failure after disconnecting. A timed-out Stop is never resent during teardown. Frame delivery snapshots an immutable atomically replaced `FrameConsumer` slot at the delivery point, so clearing or replacing the consumer does not destroy captures retained by an invocation already in flight; only installation allocates.

Each delivered `GraphicsFrame` carries its capture facts in the frame itself: `metadata.frameId` is the stamp frame index (falling back to the primary message dataset id), every resource capture time is the raw stamp timestamp in its native tick unit (`GraphicsClock::Device`, ticks only), and the frame attributes `gocator.datasetId` and `gocator.deliverySequence` hold the primary message dataset identifier and the zero-based dataset callback delivery index. Stamp facts are present only when the dataset contains a stamp message; absent values stay unset and valid zero values are retained. The delivery sequence advances for every received GoPxL dataset, including a skipped dataset that produces no published frame. A dataset identifier is never reported as the sensor frame ID or timestamp, and host time is never substituted.

Parameter schema, data, and write methods perform synchronous REST requests. A GUI or latency-sensitive consumer must move those calls off its event thread and define its own timeout and cancellation behavior.

## SDK coverage and control semantics

The module follows the bundled GoPxL SDK public contracts. It does not infer
software-trigger REST routes from other Gocator SDK generations.

| GoPxL capability | Module integration |
| --- | --- |
| Discovery, connect/disconnect, GDP reception, `Start`/`Stop` | Existing acquisition facade and controls. Live keeps reception active; the configured sensor trigger source determines when data arrives. |
| `RunningState` | `systemState()` and the read-only System / Running state tree field. This is the sensor state, distinct from the local GDP grabbing flag. |
| `QuickEditEnabled`, `EnableQuickEdit`, `DisableQuickEdit` | `systemState()`, `setQuickEditEnabled()` and System / Quick edit. This suppresses recalculation of existing scan data during edits; it is not a trigger or acquisition mode. No automatic enable/disable is performed. |
| Resource schema/data/`SetJson` | Scanner and Sensor feature trees; boolean, signed 64-bit integer, floating-point, string and enumeration values. Object read-only access is inherited and JSON-pointer tokens are escaped. |
| `Client`, managed `Resource`/`ResourceManager`, `SensorPath`, disconnect handlers | SDK infrastructure; arbitrary resource traversal, subscriptions, multi-sensor selection and automatic disconnect recovery are not exposed as consumer commands by this facade. |
| Software trigger | No dedicated command in the supported `GoSystem` API. No inferred REST endpoint or simulated trigger is added. |

The Plugin SDK v1 device declares three parameter scopes with the same names and JSON-pointer parameter names as before: `System` (`runningState`, read-only choice `ready`/`running`/`conflict`, and `quickEditEnabled`, a writable boolean that suppresses recalculation of existing scan data during edits; it is not a trigger or acquisition mode, and no automatic enable/disable is performed), `Scanner` and `Sensor` (every schema leaf with its group path, visibility level, unit, bounds, step and enum choices; read-only leaves, inherited or direct, cannot be written). There are no commands: GoSystem exposes no software trigger, and none is inferred. Parameters and writes work during Live and Single; the sensor decides whether a write is accepted while running, and a refused write keeps the GoPxL reason (an uncertain dispatch is reported as failed with unknown effect).

While connected, the plugin subscribes the Scanner and Sensor resources (and, best-effort, `/system`). A notification arrives on a vendor thread under a vendor lock; the plugin only queues a refresh with `runLater()` on its device thread, drops the vendor cache, and redeclares that scope, so leaves that appear or vanish (for example after a scan-mode change) and values changed by another client are picked up without polling. Unsubscribing happens before `close()` returns, and a disconnect reported by `GoSystem::SetDisconnectHandler` ends the session as lost; a close or stop the plugin started itself is not reported as a loss. The scan engine id is detected once per connection and cached, and parameter reads take values from the cached resource document with `GoJson::At` (one fetch per scope per read sweep) instead of re-reading the engine or re-parsing per parameter. If the first schema read of a scope fails or is empty, declaration retries once a second until leaves appear; subscriptions drive everything after that.

Discovery dedupes endpoints exactly as before and publishes a stable device id from model and serial number (the address alone for virtual or serial-less sensors), with the connect address (including a non-default control port) in the details. Typing an `address` or `address:port` that discovery cannot reach resolves through `findDevice()`: the plugin connects once, reads the sensor identity, disconnects, and returns the same catalog entry. Acquisition follows the SDK lifecycle over the same facade: Live and Single both call `grab()`; the SDK ends a Single at the first delivered frame or failed frame and then stops. A dataset with no usable image or range fails that frame with the reason instead of leaving Single waiting. An already-running GoPxL system is attached without changing its GDP output configuration, and stop only stops the sensor when this session started it, so a second client (or emulator replay started elsewhere) keeps running. Output preparation, enable and registration failures that do not stop the capture are log warnings naming the stage; a preparation failure still fails the grab with its reason.

When a GoPxL PC instance or Emulator replays data without a scan engine, output setup selects one authoritative data source instead of a scanner output. It prefers profile range sources, falls back to surface range sources, and uses an image source only when no range source exists. When a dataset contains a usable range candidate and a valid image, the adapter publishes both in one `GraphicsFrame` whose components share one planned frame-storage lease; with a damaged image the fitted image is published beside the range. The adapter never drops data for a validation reason: every image and range part of a dataset is fitted into a valid GraphicsEngine layout and published (the first of each kind as `image` and `range`, further ones as `image-N` and `range-N`, at most eight per kind), and a refused storage plan (`ClassRefused`, `Capacity`, `NoReadyCredit`) drops the whole frame once. Common Mono, Bayer, RGB/BGR and RGBA/BGRA formats map to their GraphicsEngine formats, including the GEV 12-packed Mono and Bayer layouts; any other format, an odd-width 4:2:2 image, or an array whose item size is not a supported range sample publishes its raw bytes as Mono8 with one source row per image row. A short buffer is planned at its declared size, the bytes that exist are copied and the rest is zero-filled (range samples are zero and marked invalid); a narrow or padded stride is copied row by row into a valid stride; a sample grid that differs from the declared grid is copied where the two overlap; declared dimensions of zero fit the delivered array. Only a part with no bytes at all is absent. Word-aligned Mono and Bayer samples retain their declared bit width and alignment. Discovered control ports are retained for address-based connections; an unknown address uses the GoPxL default control port, while an address with multiple non-default endpoints requires an explicit port.

Every anomaly is counted in a fixed-capacity per-dataset record (`GocatorFrameAnomalies`, eight observations per side plus per-reason overflow counters, no per-frame allocation) and logged as a warning by the device plugin: a dataset without a supported range message, an absent part, a part that was fitted (unsupported format, short buffer, stride or grid mismatch, odd width, wrong pixel size) and a refused destination. The retained flags tell whether the frame, image and range were published. Single reports each observed anomaly; Live samples the first and every hundredth occurrence per reason. These observations are independent of output setup failures.

## Validation

`GOCATOR_BUILD_TESTS=ON` builds the core tests (output preparation, selection, connection state), the frame-conversion tests and the plugin-logic tests (parameter tree flattening/encoding, catalog identity, anomaly-warning admission, closed-device subscription calls). All tests run offscreen and need no sensor. A successful build establishes only compile/link compatibility; discovery, REST configuration, profile/surface payloads, subscription delivery, reconnect behavior, and throughput require validation with the intended SDK package and sensor firmware (or the GoPxL emulator on Windows).

## Emulator validation on Windows

No GoPxL emulator runs on macOS or Linux here, so the sensor paths are proven
on a Windows machine with the GoPxL emulator (a virtual 4021-class sensor).
Build and test first (next section), then:

1. Start the emulator, load a recording and press Play so datasets flow. Note
   the emulator address the GoPxL tools show for this instance.
2. In Playground, add the Gocator plugin. Discovery should list the virtual
   sensor once; if the emulator is not reachable by broadcast discovery, type
   its `address` (or `address:port` for a non-default control port) instead.
   Expected: one entry named after model/serial, address in the details, and
   opening it succeeds within the vendor connect timeout. A wrong port or a
   silent address ends as "not found" after that timeout (up to about two
   minutes for a silently dropping address, fast for a refused port).
3. Open the session and check the parameters: System shows the running state
   and Quick edit; Scanner and Sensor show their schema leaves grouped with
   units and bounds. Change the exposure in the emulator/second client.
   Expected: the Playground value follows within about a second without
   reopening the session. Change the scan mode in the second client.
   Expected: leaves that only exist in the other mode appear or vanish in the
   panel; the session stays open.
4. Start Live. Expected: range (and image, if the recording has one) frames
   arrive and the 3D view updates. Stop the emitter in the second client;
   expected: no new frames and a warning in the log, the session stays open
   until the connection itself drops, which ends it as lost. Local Stop must
   never pause the emulator replay owned by the second client.
5. Stop Live, then Single. Expected: exactly one dataset is delivered and
   capture stops by itself. Pause the replay before a Single with a dataset
   that contains no usable image or range; expected: the Single fails at once
   with that reason instead of waiting for the 30 s timeout.
6. Open a second Playground session to the same emulator while the first is
   Live. Expected: it attaches without a duplicate-start refusal, and stopping
   it leaves the first session (and the replay) running.
7. Write one harmless Scanner parameter (for example the exposure) and read it
   back; restore the original value afterwards. Expected: the write is
   accepted while Live is running or refused with the GoPxL reason, and the
   readback shows the sensor state. Never write firmware, applets, network
   settings or user sets during this check.

## Installed consumer SDK plugin build

Build the plugin project using this repository alone, an installed Plugin
SDK, the matching Qt kit and its (bundled) vendor SDK. No Playground checkout
or consumer source tree is needed; every test in the repository runs in this
configuration.

```sh
cmake -S C++ -B build/plugin -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=<PluginSDK>;<Qt-prefix>" -DGOCATOR_BUILD_PLAYGROUND_PLUGIN=ON -DGOCATOR_BUILD_TESTS=ON
cmake --build build/plugin --parallel 4
QT_QPA_PLATFORM=offscreen ctest --test-dir build/plugin --output-on-failure
```

Supply the existing vendor SDK options when it is not in the documented default
location. The generated package is `build/plugin/packages/Release/plugins/gocator/current`.
It includes the manifest, icon, SDK identity and the GoPxL runtime libraries
under `runtime/`; the former package-only `ui/DevicePanel.qml` is gone because
the SDK standard panel replaces it, and the release-only build stages the
Release vendor libraries. Use a fresh build directory or explicitly update
`PlaygroundPluginSDK_DIR` when selecting another SDK. This Release software
gate does not establish physical-device, Debug or cross-platform acceptance.
Set `CMAKE_BUILD_TYPE=Release` for a single-configuration generator. The staged
package links no Qt Widgets, `Playground::UI` (DesignSystem) library or OpenGL; check
its binaries with `otool -L` on macOS, `readelf -d` on Linux or `dumpbin` on
Windows.
