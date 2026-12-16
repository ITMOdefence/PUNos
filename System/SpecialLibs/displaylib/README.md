# displaylib

Special Lib of PUNos (`special/display`): graphics backend access, output
configuration and frame presentation for `displayserv`.

Specification: `DevDoc/GUI/Display/displaylib.md`.

## Build and test

From the repository root:

```bash
make -C System/SpecialLibs/displaylib check
```

## Usage

```c
#include <special/display.h>

String backend_name;
DisplayBackendConfig config = { NULL, NULL, NULL };
DisplayBackendHandle backend = NULL;

string_from_c_str("software", &backend_name);
config.backend_name = &backend_name;
display_backend_open(&config, &backend);

DisplayOutputInfoList outputs;
display_backend_list_outputs(backend, &outputs);

DisplayFrameDescriptor descriptor = {
    1080, 1920, 4320, DISPLAY_PIXEL_XRGB8888, 8294400
};
DisplayFrameHandle frame = NULL;
display_frame_import(backend, &descriptor, frame_fd, &frame);

DisplayDamage damage = { NULL, 0, true };
display_output_present(backend, outputs.items[0].backend_output_id,
                       frame, &damage, 1);

DisplayEventStatus status;
DisplayBackendEvent event;
display_backend_next_event(backend, &status, &event);
if (status == DISPLAY_EVENT_READY &&
    event.type == DISPLAY_BACKEND_EVENT_PRESENT_COMPLETE) {
    display_frame_destroy(&frame);
}
display_output_info_list_destroy(&outputs);
display_backend_close(&backend);
string_destroy(&backend_name);
```

## What the library provides

- **Backend operations.** `display_backend_open`, `display_backend_get_fd`,
  `display_backend_list_outputs`, `display_output_info_list_destroy`,
  `display_output_configure`, `display_backend_next_event`,
  `display_backend_close`.
- **Frame operations.** `display_frame_import`, `display_output_present`,
  `display_frame_destroy`.
- **Formats.** `DISPLAY_PIXEL_XRGB8888`, `DISPLAY_PIXEL_ARGB8888`.
- **Backend events.** Output added/removed/changed, present complete/failed
  and backend lost, mapped from the system graphics ABI.
- **Backend states.** `Open` → `Lost` → `Closed`.

## Implementation decisions

- **Uses the public system graphics ABI (`libgraphics`).** No direct syscalls
  or driver internals are used.
- **v1 backend is `software`.** Unknown backend names return
  `CORE_UNSUPPORTED`; `Open` does not select or switch backends later.
- **Optional `capture_path`.** When set on `DisplayBackendConfig`, it is passed
  to `libgraphics` for deterministic PPM frame capture (used by the GUI image
  profile and tests); `NULL` disables capture.
- **Output list is an owning snapshot.** `display_backend_list_outputs`
  allocates the item array, name and mode array; destroy them exactly once with
  `display_output_info_list_destroy`.
- **Frame ownership follows `libgraphics`.** A frame passed to
  `display_output_present` stays queued until `PresentComplete`/`PresentFailed`;
  destroying it while queued returns `CORE_INVALID_STATE`.
- **Backend loss is sticky.** After a device-lost graphics event,
  `display_backend_next_event` reports `DISPLAY_EVENT_BACKEND_LOST` and other
  operations return `CORE_INVALID_STATE` until `display_backend_close`.

## Tests

- `tests/abi_compile.c`: compile-time checks of public types, handles,
  constants and structure sizes.
- `tests/display_runtime.c`: runtime checks of opening the software backend,
  event fd, output enumeration, frame import and present, rejection of
  destroying a queued frame, completion event delivery and cleanup.
- Mutation check: allowing `display_frame_destroy()` to free a queued frame is
  detected by check 9 (`../testing/check_mutations.py`).
- The runtime test is also installed as `/punos/bin/display-selftest` in the
  smoke initramfs and checked by the QEMU boot test.
