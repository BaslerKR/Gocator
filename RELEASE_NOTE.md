## Unreleased

- Give each frame the number of its stamp instead of a number counted by Playground.

- A uniform profile or surface whose message gives no X/Y distance is now a pixel grid instead of claiming a pitch of 1 mm, and point clouds no longer repeat a scale and offset beside their X/Y samples.

- Images and ranges now carry the exposure time of their message, the encoder value of the stamp, and the vendor, model and serial number of the sensor. The model and serial number stay empty when several sensors are visible. The timestamp unit remains unknown because the GoPxL SDK headers do not state it.

- Messages that only reached the console now go to the Playground log, and progress notices are gone. Consumers of the core library receive them through `Gocator::setLog()`.

- Port the Playground device plugin to Plugin SDK v1 (`sdk-v1` branch): one `playground_add_device_plugin()` package with the standard panel instead of the former controller/QML package. External setting changes now arrive by subscription and refresh the declared parameters (leaves that appear or vanish are redeclared; no polling, no stale cache), a lost connection ends the session through the GoSystem disconnect handler, typing an address or `address:port` connects directly, and a dataset that yields no frame fails Single at once with its reason. Device ids are model + serial with the address in the details. The repository now builds and tests standalone against an installed SDK, Qt and the bundled GoPxL SDK.

- Find the sensor behind an address typed without a port even when no search ran before, instead of opening the GoPxL service on the default port of that computer. This also holds after a search listed that service: the id of a virtual or serial-less device always contains its port.

- Show in the panel why the Scanner or Sensor parameters are missing, and log a problem once instead of every second.

- Add standalone core GitHub Actions validation across Linux, Windows and macOS (`core-validation.yml` and `.github/scripts/check_core.py`) covering the core CTest roster against the bundled GoPxL SDK.

- Publish immutable capture metadata and the matching package-scoped frame field dictionary on each Gocator `DeviceFrame`: stamp frame index and timestamp use the standard fields, while the GDP dataset identifier and controller delivery sequence use distinct vendor fields so neither is reported as a sensor frame ID or timestamp. `gocator.deliverySequence` is the dataset callback delivery index and still advances across a skipped dataset, while `DeviceFrame.frameSeq` counts only published frames.

- Implement optional read-only `IDeviceParameterQuery/1.0` on the Gocator controller: exact live connection and case-sensitive scope/name filters over System, Scanner and Sensor observations, bounded 128-descriptor pages with read-only failures, coherent non-wrapping inventory revision covering removed/added/reordered exact targets and reconnect (schema-only descriptor changes with unchanged values advance only the leaf revision) and failing closed on exhaustion, staged selected observations committed only after every selected scope reads (a later scope failure discards earlier reads instead of committing them under the previous revision), scoped resource observation without public-inventory fallback, and no selector or acquisition side effects.

- Deliver the frame payload and producer sequence through DeviceFrame in the device adapter. Retain an active frame callback until it returns when the consumer is cleared or replaced.

- Refuse synchronous stop or close from a Gocator's own grab callback before changing acquisition state. Calls from outside that callback keep their synchronous behavior.

- Preserve GoPxL integer values, bounds and increments at signed 64-bit precision. Refuse writes when a numeric integer constraint is outside that range.

- Remove the retired CLI's synchronous acquisition and conversion helper. Source consumers that directly include the non-installed `Internal/GocatorAcquisition.h` must migrate; the public `Gocator.h` facade and device package are unchanged.

- Share the Single acquisition event path for frame delivery, storage refusal, producer completion and explicit Stop. Keep generation checks, the first refusal reason and the distinction between Stop and normal completion.

- Scanner and Sensor observations now use sorted keys to detect removed parameters while preserving catalog order and independent revisions for the same path in each scope.

- Remove the unused pixel-count helper and OpenMP reduction macro from the graphics adapter.

- Reuse the scope key for parameter observations, remove an unused notification count accessor, and verify that removing and restoring a parameter preserves same-named parameters in other scopes.

- Ship the contract-2 full-panel QML (`ui/DevicePanel.qml`) composed from Playground.UI: target picker and lifecycle glyphs, System/Scanner/Sensor scope tabs with the feature tree, declared actions, read-only observations and the counter status bar over the Host `devicePanel` bridge. Prompts, faults, failures and active operations stay in the Host safety frame; the native panel remains the fallback.

- Implement `IDeviceRuntime::requestDeviceTargets` from the retained device discovery, so reading the sensor catalog no longer creates a Gocator session. Requires Core with the session-free catalog read in `IDeviceRuntime/8.0`.

- Fix a stack use-after-return in GocatorGraphicsFrameAdapterTests where a managed test allocation outlived its local TrackedContextSource, and share the live-allocation counter safely across allocation destruction.

- Stop rejecting frame data in `GocatorDataSetGraphicsFrameAdapter`: every image and range part is fitted into a valid GraphicsEngine layout and published (unknown or odd-width formats and unsupported sample item sizes as raw Mono8, short buffers zero-filled at their declared size, narrow strides and mismatched grids copied row by row, zero declared dimensions fitted to the delivered array), one bad part never removes another, only a part without bytes is absent, and every anomaly is counted in a fixed-capacity per-frame record reported through the existing range and image diagnostic sinks. A Single completes immediately with the refusal reason when the frame context refuses its frame (`ClassRefused`, `Capacity` or `ClassNotPrepared`) instead of waiting for the acquisition to end or the 30 s deadline.

- Drop a frame refused by the frame context (ClassRefused or Capacity) without latching a refusal so acquisition continues and the next frame asks again, and skip only the image or range whose size overflows the frame total while recording its diagnostic.

- Migrate `GocatorSourceController`, `GocatorGraphicsFrameStream`, and `GocatorDataSetGraphicsFrameAdapter` to `IFrameContextClient` (`org.playground.DeviceRuntime.FrameContextClient/1`) and `GraphicsFrameContextSource::beginFrame`, removing legacy `IFrameStorageClient`/`FrameStorage` paths, planning exact image+range destination bounds with `planGraphicsImageWrite`/`planGraphicsRangeWrite`, and handling `NoReadyCredit`, `ClassRefused`, cancellation, and stop/rearm run fencing.

- Drop the removed `GraphicsRangeFrameWriterFailure::MisalignedStorage` case and the unreachable `StorageMisaligned` range rejection in `GocatorDataSetGraphicsFrameAdapter` and adopt `DevicePluginSessionCapability::GraphicsViewer`.

- Publish immutable GraphicsFrame handles with builder-backed image and range spans while preserving single-lease frame storage and one-copy device conversion.

- Mark dependent `GoJson::Get<T>()` calls in the data-source helpers with `template` so the plugin compiles with Apple clang 21, which rejects the unmarked form.

- Plan a Gocator frame's range and image as one frame-storage request through the Playground `IFrameStorageProvider::acquireFrame()` contract, so a frame with both components is written once into one worker slot and published in place with a single admission. The adapter requires `Playground::DeviceRuntimeContract` and the frame-storage interface version 2.0.

- Complete Single only after the adapter hands off a usable frame and acquisition stops. Preserve Stop failures in the command result and release the local connection on Disconnect even when device Stop fails. Bind automatic finite-grab stops to their own acquisition.

- Report the full required image extent for short rows and store only declared image rows.

- Convert Gocator GDP image-only replay messages into owned GraphicsImage payloads for common Mono, Bayer, RGB/BGR and RGBA/BGRA formats, preserve word-aligned source bit widths, and report image anomaly evidence through the device image diagnostics contract.

- Support GoPxL PC and Emulator replay jobs without scan engines by selecting one authoritative GDP output, preferring profile range sources, falling back to surface range sources, and using an image source only when no range source exists. A dataset with a usable range candidate publishes the range together with the first valid image in one frame whose components share a single planned frame-storage lease and are published in place. A dataset whose image is damaged publishes the fitted image beside the range and still reports the anomaly, and an image-only dataset publishes the image alone. A refused storage plan drops the whole frame once, without retrying component by component.

- Encode non-default control ports in connection target IDs, keep same-address PC instances and Emulators distinct, refuse ambiguous port-less targets, and list only local discovery entries with an address, usable control and GDP ports, and no address conflict. Log every reported device.

- Retain discovered control ports for address-based Gocator connections and keep the default port only for unknown targets.

- Tolerate an already-running GoPxL system during acquisition start so Single and Live can attach to active Emulator replay without a duplicate Start refusal or output reconfiguration, while leaving replay started by another client running when local acquisition stops.

- Cover replay-source selection, malformed data-source links, profile-first fallback, image-only fallback, packed and word-aligned image layouts, ambiguous targets, cached control-port resolution, and external replay ownership with focused tests.

- Report GDP range assembly failures, destination storage failures, and retained range state through the optional range diagnostic sink.

- Report acquisition output preparation failures by stage through the optional operational diagnostic sink, with a concise warning when no sink is installed.
- Verify the three output failure diagnostic mappings when building the package and cover continuation after an output removal failure.

- Declare device panel presentation in package session metadata.

- Ship the package icon from this repository (`C++/Utility/PlaygroundAdapter/Package/icon.png`) instead of the SDK-installed Resources brand asset. Include `DeviceRuntime/Contract/DevicePluginSession.h` from the contract include root; the SDK no longer installs a `PlaygroundWidget` header path or vendor icons.

- Move to the widget-free session ABI: `discoverDevices` and `createSession` take only an error string and no longer exchange an opaque `QVariantMap`. Discovery retains its device catalog in a plugin-owned, mutex-guarded member that session creation consumes, and the session drops the obsolete `createDockWidgets`/dock override. The discovery serialization helpers are gone.

- Build against the widget-free device runtime SDK: the contract target is `Playground::DeviceRuntimeContract`, headers live under `DeviceRuntime/Contract`, and the interface is `IDeviceRuntime`. The plugin object derives directly from `QObject`/`IDeviceRuntime`, so the package needs neither the widget-side template nor Qt Widgets headers.

- Remove the Qt widget library and the widget tests. `QGocatorWidget`, `GocatorControlUi`, `GocatorAcquisitionSettings`, `GocatorQtWidget`, `GocatorPresentation` and `QGocatorWidgetTests` are gone; the plugin session creates no widget or dock and the host's common device panel owns the session UI. The scan settings the widget applied before a grab are exposed as typed parameters and written through the same `setParameterValue` route, including the former forced `exposureMode` value; no device behavior or parameter is lost. The package target links `Playground::DeviceRuntimeContract`, `Gocator::PlaygroundAdapter`, Qt Core and Qt Concurrent only: no Qt Widgets, Resources widget or dialog library, and no OpenGL.

- Drop favourites saved by the retired widget; the Host panel uses its package-level default `Plugins/gocator/Favorites` (owner decision https://github.com/Minu-Park/Playground/issues/440#issuecomment-6941202857).
- Expose the System, Scanner and Sensor parameter scopes as one typed tree: GoPxL schema labels, nested category paths, enum labels, numeric bounds, units, read-only access and per-parameter revisions. Scanner and sensor leaves write through JSON-pointer paths with an actual readback.
- Add module-owned parameter change subscriptions over the same tree. A bounded queue turns overflow into one explicit resync snapshot; observation runs on a module thread only while a subscription is active, so no GUI timer polls the sensor. Writability is re-observed after acquisition changes and after every write instead of being cached from a locked state.
- Delete `Gocator::configure`. The scan settings it applied are explicit parameter writes before `source.start`, including the former `exposureMode` value; output selection that acquisition needs moves into `grab()`.
- Accept an undiscovered address in `requestConnect` and report the SDK's refusal reason when GoPxL cannot reach it.
- Add the standard `device.single`, `device.live-start` and `device.live-stop` lifecycle over `grab(1)`, `grab()` and `stop()`. Single completes after its frame is delivered; Live and Single share one acquisition authority with `source.start`/`source.stop`, so neither path issues a second start. Single while Live is refused with "Stop Live before a single grab.", and a second Single is refused while the first is in flight; refusals carry their reason and have no effect.
- Cover the controller through the Playground parameter loopback codec and synthetic structure, notification, overflow, refusal and acquisition-setting tests.
- Give virtual and serial-less targets an index-free `address` identity attribute and drop exact duplicate discovery entries, so distinct sensors no longer collide in the Host's stable-target inventory. Real sensors keep their serial-based identity across DHCP address changes.

- Deliver 3D range frames through the GraphicsEngine range writer into Playground shared frame storage. A controller that provides storage gets every range channel stored once in its slot; an empty storage result drops the frame instead of copying it elsewhere.

## v0.3.0 (2026-11-13)

- Require Playground 0.6.6 or later; this package uses the device plugin interface introduced in that release.

- Implement the standard `IDeviceConnectionControl` lifecycle over the cached discovery catalog and a shared GUI/API control gate; discovery, connect and disconnect are callable while Single and Live remain unavailable in favor of `source.start`/`source.stop`. Stale connection ids and concurrent GUI work are refused before effects.

- Retain pending feature refreshes while a read is active, prioritize schema rebuilds, and recover the static System controls after an initial observation failure without reconnecting.

- Expose official GoSystem running-state and Quick Edit controls through the core facade, existing feature tree and typed System parameter capability, with connection/revision checks and actual readback.
- Fetch initial feature resources off the GUI thread; support plain strings, exact signed 64-bit integer values, escaped JSON-pointer keys and inherited read-only access without inventing trigger commands.
- Keep a failed acquisition start inactive until the producer reports an actual transition.

- Expose producer runtime diagnostics and log final counters after acquisition callbacks drain, including short runs.

- Show live producer telemetry in the device statusbar: an `fps` bubble over the delivered-frame delta and a warning `failed` bubble only when a grab callback failed. Counters reset when live acquisition starts, and both bubbles stay hidden while not grabbing.
- Treat an empty Gocator discovery as informational; a missing camera no longer appears as a System Logs warning.
- Take the binary display name from the package definition (`Gocator`).

## v0.2.1 (2026-10-20)

- Use the neutral LMI artwork for the package icon.

- Use the shared connect and disconnect artwork for connection controls.

- Use the shared refresh, single-grab, and live glyphs on the device toolbar.

- Publish the independently built device package with installed SDK validation.

- Document explicit Release-only installed SDK configuration.
- Build the standalone device plugin against an installed consumer SDK and stage its module-owned runtime package.

## v0.2.2 (2026-10-29)

- Show the next Live grab command with cameras/stop artwork in all pointer and focus states, and keep its tooltip and accessible name synchronized with acquisition state.

- Connect icons name the current state (`disconnected`/`connect`); a consumer theme can preview the other state on hover.

- Declare semantic layout, device-panel and action-density scopes through Qt properties; preserve independent plain-Qt builds without a theme dependency.

- Share the SDK-independent Qt control composition between the runtime widget and isolated presentation consumers.

## v0.2.0 (2026-10-08)

- Report acquisition lifecycle to consumers and retain opt-in stopped-device feature snapshots at the current selector state; expose parameter requests and operation outcomes through diagnostics without changing capture policy.

- Declare the Gocator display name, LMI GoPxL subtitle, and profile/surface acquisition summary in package metadata.

- Publish range output through the identified GraphicsFrame resource collection contract.

- Limit the control statusbar to Idle, Connected, and Live; route operation messages to application logs.

- Isolate status and grab callback exceptions so consumer failures cannot escape into the GDP acquisition thread.

- Publish the device controls through the generic host-managed plugin dock contract.

- Link `GocatorPlugin` only through `Gocator::QtWidget` and `Gocator::PlaygroundAdapter` so `libgocator_core.a` is not passed twice to the linker.

- Require ABI / Qt IID 5.0 and recompilation; older packages are rejected. Declare immutable GraphicsEngine + Script Editor capabilities directly on the session.

- Stage GoPxL dylibs in the Playground plugin `runtime` payload on macOS instead of the host `Contents/Frameworks` extra list.

- Link `Playground::DeviceRuntimeContract` for the `IDeviceRuntime` MODULE.
- Own package identity in `Utility/PlaygroundAdapter/Package/Package.cmake`; the host emits `plugin.json` from `DeviceRuntime.h`.
- Keep the session source controller in `Utility/PlaygroundAdapter/Source` as `GocatorSourceController`.
- Declare the Playground plugin runtime payload from this module; the host copies it into the package.
- Move the GraphicsFrame stream/adapter into `Utility/PlaygroundAdapter` as `Gocator::PlaygroundAdapter`.
- Publish GraphicsFrame through `GocatorGraphicsFrameStream`; the converter header stays in the adapter translation unit.

- Keep Gocator GDP adapters range-only; GraphicsEngine derives point-cloud and surface views from the authoritative range payload.
- Drain in-flight GraphicsFrame adapter callbacks before stream destruction and add an empty-dataset adapter test.
- Move GDP callback registration and GraphicsFrame conversion into the module adapter stream; the parent receives only owned GraphicsFrame values.
- Mark point-cloud range conversions as `ExplicitXY` when per-sample coordinates are supplied.
- Keep the GraphicsFrame adapter target independent of Qt GUI.
- Route Gocator 3D handoff through the host-owned `GraphicsFrame` payload contract.
- Make the module the single owner of GoPxL platform selection, resolve Debug libraries per configuration under multi-config generators, reject unsupported bundled architectures, and preserve explicit SDK directory overrides.
- Split the opt-in `Gocator::QtWidget` static target from `gocator_core`; Qt integration is now disabled by default and fails configuration explicitly when requested without Qt 6.

- Preserve Range and Intensity semantic field metadata, including the source bit depth for intensity payloads, in converted range frames.
- Updated the optional scene adapter to consume a neutral scene-contract target without inheriting the visualization runtime; range conversion output is unchanged.
- Replace the corrupted host-layout README and the inaccurate single-platform SDK note with standalone, code-aligned contracts.
- Expose scanner-resource root fields through the parameter API, settings snapshot, and optional Qt feature tree so firmware-provided motion and alignment settings can be edited and applied.
- Derive floating-point editor precision and increments from the resource schema so fine spacing values are not rounded or forced to a coarse default step.

## v0.1.1

- Use a manually edited IP address for connection attempts instead of stale discovered-device selection data.
- Declare millimeter output explicitly in the organized range scene adapter and use unit-tagged scale/offset fields.
