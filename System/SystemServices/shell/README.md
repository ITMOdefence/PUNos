# shell

Minimal persistent console shell for PUNos. It is a native `appframework`
application supervised by `initserv` as the enabled `shell` System Service in
`platform_registry.json` (`/punos/bin/shell`, restart on failure,
non-critical, terminates on SIGTERM). It uses the console inherited from
`/init` and retries `app_apps_list` until `appserv` is reachable.

When `appserv` answers, it prints:

```text
PUNos shell: ready
PUNos shell: type 'help' for commands
punos>
```

Commands:

- `help` — list commands.
- `apps` — list applications registered in `applications.json`.
- `gui` — launch `system-panel` through `appserv`; prints
  `PUNos shell: launched system-panel (instance N)`.
- `run <application>` — launch any registered application.
- `status [instance|gui]` — query an instance state.
- `stop <instance|gui>` — request an instance stop.
- `echo <text>` — print text.
- `clear` — clear the terminal.

EOF on stdin closes the console source with
`PUNos shell: console input closed; service remains resident`; the process stays
alive until `initserv` sends SIGTERM, so it does not get respawned in a loop.
Outstanding appserv requests finish or are cancelled on shutdown.

Build from the repository root:

```bash
make -C System/SystemServices shell
```

The GUI initramfs profile (`PUNOS_GUI_PROFILE=1`) installs it as
`/punos/bin/shell` and no longer starts `gui-launcher`, so `system-panel` is
launched from the shell (`gui` or `run system-panel`). Automated capture is done
by `System/scripts/run-qemu-graphics.sh`, which waits for `PUNos shell: ready`
and sends `gui` to the console. For an interactive session with a persistent
data image use `System/scripts/run-qemu-live.sh`.
