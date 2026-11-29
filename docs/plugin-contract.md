# The plugin contract

What the CLAP and VST3 specifications require of a host, for every call tinydaw makes into a plugin
and every call a plugin makes into tinydaw: which thread, in which state, in which order. Taken from the
CLAP 1.2.10 headers' annotations (`third_party/clap/include`) and, for VST3, the `\note [...]`
annotations in Steinberg's `pluginterfaces` (VST 3.8) and the call order of its reference host
(`public.sdk/source/vst/hosting/plugprovider.cpp`, `public.sdk/samples/vst-hosting/audiohost`).

A debug build (`make TRACE=1`) checks every call against these rules at run time (`src/plug_trace.h`);
see "Checking" at the end.

## Threads

- **Main thread** (CLAP "main-thread", VST3 "UI-thread"): tinydaw's interface thread. The same OS
  thread for a plugin's whole life.
- **Audio thread** (CLAP "audio-thread", VST3 "processing-thread"): a role, not an OS thread. For the
  live mixer it's SDL's audio callback. For an export or a bounce it's whichever thread renders.
  CLAP allows the main thread to take the role, "as long as only one OS thread is the audio-thread at a
  time in a plugin instance"; a plugin asking `clap_host_thread_check.is_audio_thread()` must then be
  told yes. tinydaw marks the role explicitly (`plug_audio_enter`/`plug_audio_leave`): a thread has it
  only while it runs a mixer.

## CLAP: calls into the plugin

| Function | Thread | State |
|---|---|---|
| `clap_plugin_entry.init`, `deinit` | main (once per file) | |
| `clap_plugin_entry.get_factory` | any | after `init` |
| `clap_plugin_factory.get_plugin_count`, `get_plugin_descriptor`, `create_plugin` | any | |
| `clap_plugin.init` | main | right after create |
| `clap_plugin.get_extension` | any | after `init` |
| `clap_plugin.activate` | main | **inactive** |
| `clap_plugin.deactivate` | main | **active, not processing** (see below) |
| `clap_plugin.destroy` | main | **inactive** |
| `clap_plugin.start_processing` | **audio** | active, not processing |
| `clap_plugin.stop_processing` | **audio** | active, processing |
| `clap_plugin.reset` | audio | active |
| `clap_plugin.process` | **audio** | active, processing |
| `clap_plugin.on_main_thread` | main | after the plugin asked (`request_callback`) |
| `clap_plugin_params.count`, `get_info`, `get_value`, `value_to_text` | main | |
| `clap_plugin_params.flush` | **audio if active**, else main | never during `process` |
| `clap_plugin_state.save`, `load` | main | any |
| `clap_plugin_latency.get` | main | being activated, or active |
| `clap_plugin_tail.get` | main or audio | active |
| `clap_plugin_render.set` | main | (set before activating: tinydaw's rule) |
| `clap_plugin_audio_ports.count`, `get` | main | |
| `clap_plugin_note_ports.count`, `get` | main | |
| `clap_plugin_gui.*` (`is_api_supported`, `create`, `destroy`, `get_size`, `can_resize`, `adjust_size`, `set_size`, `set_parent`, `suggest_title`, `show`, `hide`) | main | `set_parent`/`set_size`/`can_resize`/`adjust_size` embedded only; `suggest_title` floating only |
| `clap_plugin_timer_support.on_timer` | main | a registered timer |
| `clap_plugin_posix_fd_support.on_fd` | main | a registered fd |

`deactivate` while processing: the header only says "[main-thread & active]", but processing is a
sub-state of active and `stop_processing` is the only way out of it, so a host must stop processing
(on the audio thread) before deactivating. The reference plugin helpers treat the other way as host
misbehaviour.

## CLAP: calls into tinydaw

| Function | Thread the plugin may call it from |
|---|---|
| `clap_host.get_extension` | any |
| `clap_host.request_restart`, `request_process`, `request_callback` | any |
| `clap_host_log.log` | any |
| `clap_host_thread_check.is_main_thread`, `is_audio_thread` | any |
| `clap_host_params.rescan`, `clear` | main (a rescan of values is read back at the next idle, and the audio copy follows) |
| `clap_host_params.request_flush` | any, but not audio |
| `clap_host_state.mark_dirty` | main |
| `clap_host_latency.changed` | main, while being activated |
| `clap_host_note_ports.supported_dialects`, `rescan` | main |
| `clap_host_gui.resize_hints_changed`, `request_resize`, `request_show`, `request_hide` | any |
| `clap_host_gui.closed` | main |
| `clap_host_timer_support.register_timer`, `unregister_timer` | main |
| `clap_host_posix_fd_support.register_fd`, `modify_fd`, `unregister_fd` | main |

## CLAP: order

1. `create_plugin` → `init` (main).
2. Optionally `render.set`, `state.load`, then `activate(rate, min, max)` (main). From here until
   `deactivate`, latency and ports are fixed.
3. On the audio thread: `start_processing` → `process`* → `stop_processing`. This may repeat (a
   plugin may be stopped while silent).
4. `deactivate` (main), only once processing has stopped.
5. `destroy` (main), only when inactive.

**A restart** (`request_restart`: latency or ports changed): the main thread asks the audio thread to
stop processing, then `deactivate` → `activate` → the audio thread starts processing again.

## VST3: calls into the plugin

States, as Steinberg names them: Created → Initialized → Connected (component and controller know each
other) → Setup Done (`setupProcessing`) → Activated (`setActive(true)`) → Processing
(`setProcessing(true)`).

| Function | Thread | State |
|---|---|---|
| `GetPluginFactory`, `ModuleEntry`/`InitDll` | main | once per module |
| `IPluginFactory.countClasses`, `getClassInfo`, `getFactoryInfo`, `createInstance`; `IPluginFactory2.getClassInfo2` | main | |
| `IComponent.initialize` / `IEditController.initialize` | UI | Created |
| `IComponent.getControllerClassId` | UI | Created or later |
| `IConnectionPoint.connect` | UI | Initialized |
| `IConnectionPoint.disconnect` | UI | Connected |
| `IEditController.setComponentHandler` | UI | Initialized |
| `IComponent.getBusCount`, `getBusInfo` | UI | Initialized |
| `IAudioProcessor.setBusArrangements` | UI | Initialized, Connected or Setup Done (not active) |
| `IAudioProcessor.getBusArrangement` | UI | any |
| `IComponent.activateBus` | UI | Setup Done (inactive) |
| `IAudioProcessor.setupProcessing` | UI | Initialized or Connected, **inactive** |
| `IComponent.setActive` | UI | Setup Done |
| `IAudioProcessor.setProcessing` | **UI or processing** | Activated |
| `IAudioProcessor.process` | **processing** | Processing |
| `IAudioProcessor.getLatencySamples`, `getTailSamples` | UI | Setup Done or later |
| `IComponent.getState`, `setState` | UI | Initialized or later |
| `IEditController.setComponentState`, `setState`, `getState` | UI | Connected |
| `IEditController.getParameterCount`, `getParameterInfo`, `getParamNormalized`, `setParamNormalized`, `getParamStringByValue`, `createView` | UI | Connected |
| `IPlugView.*` (`isPlatformTypeSupported`, `setFrame`, `attached`, `removed`, `getSize`, `onSize`, `canResize`, `checkSizeConstraint`) | UI | a view |
| `Linux::IEventHandler.onFDIsSet`, `Linux::ITimerHandler.onTimer` | UI | registered |
| `IComponent.terminate` / `IEditController.terminate` | UI | after disconnect, inactive |

## VST3: calls into tinydaw

| Function | Thread |
|---|---|
| `IComponentHandler.beginEdit`, `performEdit`, `endEdit`, `restartComponent` | UI (`kParamValuesChanged` is read back at the next idle) |
| `IHostApplication.getName`, `createInstance` | UI |
| `IPlugInterfaceSupport.isPlugInterfaceSupported` | UI (yes for `IComponent`, `IAudioProcessor`, `IEditController`, `IConnectionPoint`, `IPlugView`) |
| `IConnectionPoint.notify` (through tinydaw's proxy) | UI; a message sent from another thread is refused, as the SDK's `ConnectionProxy` does |
| `IPlugFrame.resizeView` | UI |
| `Linux::IRunLoop.registerEventHandler`, `unregisterEventHandler`, `registerTimer`, `unregisterTimer` | UI |
| `IParameterChanges`, `IParamValueQueue`, `IEventList` (in `ProcessData`) | processing, inside `process` |
| `IBStream`, `IMessage`, `IAttributeList` | the caller's thread (UI in practice) |

## VST3: order

The reference host's (`plugprovider.cpp`, `audioclient.cpp`):

1. Component `initialize(host)`. The controller: the component itself, or a separate class created
   from `getControllerClassId` and `initialize(host)`d.
2. If separate: `connect` both ways, each through a proxy of tinydaw's (as the reference host's
   `ConnectionProxy`), never the two directly. Then sync the controller to the component: component
   `getState` → controller `setComponentState`.
3. Restoring a song: component `setState`, then controller `setComponentState` (same bytes), then
   controller `setState`.
4. `setBusArrangements`, `activateBus`, then `setupProcessing` (inactive), then `setActive(true)`,
   then `setProcessing(true)`, then `process`*.
5. Stopping: `setProcessing(false)` → `setActive(false)`.
6. A restart (`restartComponent` with `kLatencyChanged` or `kIoChanged`): stop as in 5, re-read the
   latency, then as in 4.
7. Ending: `disconnect` both ways → `terminate` (controller, then component) → release.

## Rules tinydaw adds

- **Parameter and note changes** from the interface reach the audio thread through a lock-free
  single-producer single-consumer queue per plugin (`plug_set_ui`, `plug_note_ui`). The audio thread
  never waits for the interface to hand them over.
- **A plugin's parameter values** have two copies: the interface's and the audio thread's. Changes the
  plugin reports while processing come back to the interface through a second queue.
- **Offline instances** (export, bounce) are opened in the format's offline mode, rendered on one
  thread holding the audio role, and never touched by the interface.
- **Macro links** name a parameter by the plugin's own id, so they survive a plugin update that
  reorders its parameters.
- **Automation** reaches a plugin at its frame: at every automation point, and along a ramp at every
  song frame that's a multiple of 16. The grid is the song's, not the block's, so the same changes
  arrive however the blocks fall, live or exported. At a block's start a plugin is only sent what it
  should already hold.
- **Time.** `projectTimeSamples` (VST3) and the transport (CLAP) carry the song's exact frame. While
  the timeline plays they advance by exactly each block's length; while stopped they hold still. An
  export is "playing".
- **Delay compensation** reads ahead by the largest latency and delays every other track by the
  difference. A start or a jump pre-rolls that many frames into the delay lines (unheard), so the first
  frame heard is in time on every track.
- **Notes.** Each plugin's sounding keys are counted; a jump or stop releases exactly those, and a
  note-off for a key that isn't on is dropped.
- **Before an export renders,** its instances process a block of silence (with their main-thread
  callbacks run), and any restart they ask for is done: some plugins only apply their state, and learn
  their latency, once they process.
- **An export's length:** at least every plugin's reported tail (with its latency); with plugins it then
  goes on until a second of silence, at most a minute (real plugins often report no tail at all).
- **Scanning** runs each plugin file in a child process (`tinydaw --scan-plugin FILE`) with a 10 s
  limit. A crash or a hang there puts the file on a blocklist in the cache (`plugins.cache` in the
  config folder) until the file changes.

## Checking

`make TRACE=1` builds tinydaw with every host↔plugin call routed through `plug_trace.h`:

- Each call is logged (instance, function, OS thread, role, nanoseconds) into a lock-free ring, and
  written to `$TINYDAW_TRACE` on exit.
- Each call is checked against the tables above (thread role and state), and violations are counted
  and printed.
- A violation by tinydaw (a call into the plugin) is a bug to fix. A violation by a plugin (a call into
  tinydaw on the wrong thread) is reported but isn't tinydaw's to fix.

Other checks, each a developer's tool (none of them is proof on its own; see `tests/judges/`):

- `make SAN=realtime` / `make SAN=thread`: RealtimeSanitizer (the audio callback is a real-time region)
  and ThreadSanitizer, run over `tinydaw --stress-plugins SECONDS` (real plugins from `CLAP_PATH` and
  `VST3_PATH`; `TINYDAW_STRESS_ONLY="Name:vst3[:inst],..."` for others, such as Steinberg's HostChecker).
- `make FUZZ=1 fuzz`: libFuzzer on the project loader's plugin lines and state, through the state
  streams of the test plugins (seeds in `tests/fuzz-seeds/`).
- `tinydaw --null-tests DIR` then `tests/judges/null.py DIR`: renders that must cancel (state saved and
  loaded, a latent plugin added, offline against real time).
- `tinydaw --reference DIR` with `tests/judges/ardour-reference.lua`, then `tests/judges/reference.py DIR`:
  the same plugins and automation rendered by Ardour.
