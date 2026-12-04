# NetBro: local commands and updates

`config/netbro.json` provides two application identities with inverse rights:

| Application ID | Publishes | Subscribes |
| --- | --- | --- |
| `netbro-app` | `netbro.commands` | `netbro.updates` |
| `netbro-client` | `netbro.updates` | `netbro.commands` |

These are ordinary msgserv topics. A topic does not need a separate creation
operation. The broker routes opaque payload bytes; it does not interpret JSON,
connect to NetBro or confirm changes to the game state.

## Use with applications

Register both identities in the input `applications.json` first. Use the actual
identifiers of the application and network client consistently in that catalogue,
their `AppConfig.application_id`, and this permissions file. Merge any unrelated
existing application rights into the selected configuration.

For real PUNos programs, registration also requires matching `native_apps`
entries in `platform_registry.json` and the actual executables in the image.
The profile does not register placeholder executable paths. The two test peers
are registered only in the temporary catalogue used by the acceptance test.

For a standalone brouk checkout:

```sh
make vendor
make all CONFIG=config/netbro.json METADATA=/absolute/path/to/applications.json
```

For the integrated PUNos snapshot:

```sh
make -C System/SystemServices/msgserv all CONFIG=config/netbro.json
```

Keep the same profile selected when rebuilding the entire image. From the PUNos
root, after registering the real applications and their secrets:

```sh
CONFIG="$(pwd)/System/SystemServices/msgserv/config/netbro.json" \
  ./System/scripts/build-initramfs.sh
```

The absolute `CONFIG` environment value reaches recursive Make invocations.
Selecting a profile for one manual msgserv build does not change the default
profile of a later image build. Alternatively, merge the NetBro permissions
into `System/SystemServices/msgserv/config/messaging.json`, used by default.

The integrated build reads `System/SystemServices/applications.json`. The build
generates `build/generated/environment.json` inside the msgserv directory. Add
each generated `PUNOS_MSG_SECRET=...` entry to the corresponding application's
environment and rebuild appserv/the image. Use the same `secret.salt` for the
broker and application secrets. Never commit generated secrets or the salt.

In both programs, call `app_msg_start` with their environment and event/link
handlers. The application subscribes with
`app_msg_subscribe(app, "netbro.updates", ...)` and publishes commands with
`app_msg_publish(app, "netbro.commands", payload, ...)`. The network client
subscribes to commands and publishes received updates using the inverse topics.
Wait for successful subscription before relying on incoming events. Callback
payloads are borrowed; copy them before retaining them. A successful publish
callback means delivery to broker queues, not acceptance by the NetBro server.
After reconnect/gaps, the application/client must recover the authoritative
snapshot; msgserv does not persist or replay messages.

## Verify the local exchange

```sh
make check-netbro
# Or, against an integrated PUNos checkout:
make check-netbro PUNOS_DIR=/absolute/path/to/PUNos
```

The test builds the real broker and two real static appframework ELF processes
on Linux x86_64. The existing generator supplies their secrets and compiles the
shipped NetBro profile. It checks command/update bytes, UTF-8, large messages,
sender identity, inverse permissions, missing/wrong secrets and reconnect.
It also runs as part of `make check`. Standalone brouk CI calls `check-netbro`
explicitly; PUNos CI reaches it through the system-service `make check` target.

The participants are test programs. The test does not implement a graphical
application, the WebSocket bridge, or database persistence. The default empty
`config/messaging.json` remains available for an image with no registered apps;
the NetBro profile is selected explicitly once the corresponding apps exist.
