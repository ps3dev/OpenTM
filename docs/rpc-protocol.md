# OpenTM server protocol

`opentm_server` holds console sessions so several clients can share them. The kit tracks protocol registration per TCP connection, so two processes cannot each open their own session to one console; anything wanting concurrent access goes through the server.

One server holds many sessions, so a single client can drive several consoles, and several clients can each drive any of them.

```
opentm_server --port 4300 [--local opentm] [--allow-mutating] [--quiet]
```

Listens on `127.0.0.1` by default. `--local` additionally opens a named pipe (Windows) or Unix domain socket, whichever the platform provides.

## Framing

One JSON object per line, both directions. No length prefix, so a socket tool or any language's standard library is enough.

**Request**

```json
{"id": 1, "method": "target.connect", "params": {"target": "decr"}}
```

`id` is echoed back and may be omitted for fire-and-forget. `params` is optional.

**Reply**

```json
{"id": 1, "ok": true,  "result": {...}}
{"id": 1, "ok": false, "error": "no open target named 'decr'"}
```

**Event** - unsolicited, no `id`, always tagged with its target:

```json
{"event": "tty", "target": "decr", "params": {"text": "..."}}
```

## Naming a target

`target.open` creates a session and returns its **handle**. Every subsequent call passes that handle as `target`:

```json
-> {"id":1,"method":"target.open","params":{"target":"decr","host":"10.0.0.5"}}
<- {"id":1,"ok":true,"result":{"target":"decr","name":"decr","host":"10.0.0.5","port":8530}}
-> {"id":2,"method":"target.connect","params":{"target":"decr"}}
```

Omitting `target` is allowed only when exactly one session is open; convenient for single-console scripting, an error otherwise rather than guess at which console to drive.

### Handles and names

A client that tracks its own identity passes `id`, and that becomes the handle; the display name travels separately as `target`/`name`. Clients that don't (the CLI, ad-hoc scripts) get the name as their handle.

The distinction matters because **the handle is stable and the name is not**. The GUI sends its stored target id, so renaming a target keeps driving the same session.

Resolution tries the handle first, then falls back to matching a display name, so `{"target":"decr"}` keeps working from a shell.

### Pushing a full record

`target.open` also takes a whole `record` object (the `target_record` JSON), which is how a front-end pushes edited properties into a live session:

```json
-> {"id":1,"method":"target.open","params":{"record":{
     "id":"6f1c7b2e-…","name":"decr","host":"10.0.0.5","port":8530,
     "type":"PS3_DEH_TCP","mac":"00:11:22:33:44:55",
     "reset_mode":3,"reset_boot_value":"81","reset_boot_mask":"17"}}}
```

The server drives resets, Wake on LAN and file serving from *its own* copy of the record, so anything omitted silently reverts to a default on the server side. That is what made a configured reset mode look ignored and Wake on LAN report no MAC when only the flat keys were sent. 64-bit reset values travel as strings because a `QJsonValue` only carries a double.

`target.open` defaults the name to `host:port` if none is given, defaults the port from `type` (`PS3_DEH_TCP` -> 8530, `PS3_DBG_DEX` -> 1000), and is idempotent: re-opening the same handle returns the existing session, updating its name and record on the way, which is how a restarted front-end re-attaches. A handle already bound to a *different* endpoint is an error.

`target.close` drops the session and disconnects it. Closing is explicit, a client disconnecting from the server does not end anyone's session.

## Requests acknowledge; data arrives as events

Anything that asks the *target* for data replies immediately with an acknowledgement, and the data follows as an event. That mirrors the underlying protocol, which is asynchronous throughout: a listing is a request on the wire and a reply frame some time later.

```json
-> {"id":7,"method":"fs.list","params":{"target":"decr","path":"/dev_hdd0/"}}
<- {"id":7,"ok":true,"result":{"requested":"/dev_hdd0/"}}
<- {"event":"directory","target":"decr","params":{"path":"/dev_hdd0/","entries":[...]}}
```

Every client gets the event. In `directory`, `processes`, `file_op`, `transfer_finished`, `transfer_failed`, `load_reply` and `install_reply` the parameter `yours` tells whether this client asked for it. For the per-process queries correlate on `target`, the event name and `pid`.

## Power control does not need a session

`target.power_on`, `target.power_off`, `target.power_kill` and `target.reset` work on a target that has never been connected. The server brings up a control-only channel to the communications processor (DECR-1000 only), sends the verb and drops it again, which is what the vendor tool does - a console that is off never sees a debug session opened and closed on it.

The consequence for a client: after one of these the target is **not** connected, so a follow-up that needs a session (`fs.list`, `process.list`, ...) still has to `target.connect` first.

## Events

| event | when |
|---|---|
| `target_opened` / `target_closed` | a session appeared or went away |
| `target_renamed` | display name changed - `name`; the handle is unchanged |
| `server_shutdown` | the server is exiting - `reason`; sent untagged, before the socket closes |
| `conn_state` | socket state changed - `state` is the `tcp_connection` enum |
| `session_ready` | handshake complete; carries `token`, `sub_token` |
| `session_lost` | session reaped or connection dropped |
| `connection_ended` | the connection is gone, and the server does not try to bring it back |
| `file_op` | result of `fs.delete`, `fs.rename`, `fs.mkdir`, `fs.chmod` or `fs.utime` - `op`, `status` |
| `transfer_finished` / `transfer_failed` | end of `fs.upload` or `fs.download` / it was refused - `result`, or `0xffffffff` if the console dropped it. It does one transfer at a time: a new one, of any client, replaces the one before |
| `debug_agent_ready` | the kit's debug agent came up |
| `sdk_version` / `cp_version` | versions harvested during the handshake |
| `directory` | reply to `fs.list` - `path`, `entries[]` |
| `processes` | reply to `process.list`, which leaves out the log lines with `quiet` |
| `objects` | reply to any `process.*` drill-down - `kind`, `pid`, `items[]` |
| `tty` | console output as it arrives |
| `tty_stream` | the same, split by stream number - `stream`, `text`, and in `data` the bytes as the console sent them, in base64 |
| `clear_console` | a load asked for the console to be cleared |
| `load_reply` / `install_reply` | LV2 status of a load or install; `load_reply` also has the `pid` of the program, 0 if it was refused |
| `install_progress` / `install_finished` | percent, then the install path |
| `process_ended` | a program has ended - `pid`, `killed`, `exit_code`. It comes for every program, while `processes` only has those that are fake-signed; for the others `exit_code` is always 0 |
| `debug_process` | the debugger looks at another process - `pid` |
| `debugger_taken_over` | only to the client that debugged the console: another one does now |
| `debugger_show` | only to the client that debugs the console: it is to show its window - `token` |
| `debug_memory` / `debug_memory_failed` | reply to `debug.read_memory` - `address`, `data` as hex, shorter if the end cannot be read / `status` |
| `debug_memory_written` | reply to `debug.write_memory` - `address`, `status` |
| `debug_registers` | reply to `debug.read_registers` - `thread`, `pc`, `lr`, `ctr`, `cr`, `xer`, `fpscr`, `gpr[]`, `fpr[]`, `vscr`, `vmx[]` (the vector registers, each as 32 hex digits); `gpr_mask`, `fpr_mask`, `spr_mask` and `vmx_mask` say which of them the console delivered |
| `debug_registers_written` | reply to `debug.write_gpr` - `thread`, `status` |
| `debug_breakpoint_added` / `debug_breakpoint_removed` | `address`, `status` |
| `debug_watchpoint` | `address`, `mode` (0 = removed, 5 = read, 6 = write, 7 = access), `status` |
| `debug_stopped` | a thread stopped - `thread`, `address`, `reason`, `reason_name` |
| `debug_running` | the process runs or stands - `running` |
| `debug_halted` | reply to `debug.halt` - `status` |
| `debug_spu_groups` | `pid`, `groups[]`: each with `id`, `name`, `priority`, `state` (1 = not running: not started yet, or its threads have ended; 2 = running; 7 = stopped; others are not known), `state_name` and `threads[]` with `id`, `name` and the `file` the SPU program was built as |
| `debug_spu_registers` | reply to `debug.read_spu_registers` - `thread`, `pc`, `gpr[]` (r0 to r127, each as 32 hex digits, empty if the console has not delivered it). While the group runs `pc` is missing and all are empty |
| `debug_local_store` | reply to `debug.read_local_store` - `thread`, `address`, `data` as hex, `status`; shorter if the end cannot be read |
| `log` / `wire` | human-readable session log / frame log line |
| `status` | short status text, as the GUI status bar shows |
| `error` | something failed outside a request |

`objects.kind` is one of `threads`, `modules`, `mutexes`, `lwmutexes`, `conds`, `event_queues`, `containers`.

Events go to every connected client. Filter on `target` if you only care about one console.

## Methods

Call `server.methods` for the live list - each entry reports whether it mutates, whether it needs an open target, and whether that target needs a handshaked session. That is enough to build a tool manifest without hardcoding anything.

**Always available**

| method | notes |
|---|---|
| `server.methods` | introspection |
| `server.version` | build time, commit and path of the server; a client compares the commit with its own to spot a server left from another build |
| `server.status` | target count, client count, mutation permission |
| `server.own` | claim ownership; with `--exit-with-owner` the server quits when this client disconnects |
| `target.open` | `host`, `[target\|name]`, `[port]`, `[type]`, `[serve_dir]`, `[serve_dir_after]`. With `serve_dir_after`, `serve_dir` is only served until this client disconnects, and then the one from before; `serve_dir_after` itself is that one if the target was not open yet, and can be empty |
| `target.list` | every open session and its state |

**Need an open target**

| method | notes |
|---|---|
| `target.close` | |
| `target.status` | host/port/type/state, tty cursor; `agent_up` is false also if the console did not tell; `debugger` is the `id` of the client that debugs it, or empty |
| `debug.claim` | `id`, `[take]` -> `claimed`: this client debugs the console from now on, until it disconnects. If another one does, `claimed` is false, unless `take` takes over from it |
| `debug.show` | `[token]` -> `asked`: asks the client that debugs the console to show its window, with a `debugger_show` event. `asked` is false if there is none. Once it has, `debugger_shown` comes; if that does not come, the client hangs |
| `debug.shown` | the answer to `debugger_show`, from the client that debugs the console |
| `target.connect` | |
| `target.disconnect` | |
| `target.serve_dir` | `dir` - the host directory exposed as `/app_home/` |
| `tty.read` | `since` -> `lines[]`, `cursor` |

**Need a session** (open *and* handshaked)

`fs.list`, `process.list`, `process.threads`, `process.modules`, `process.mutexes`, `process.lwmutexes`, `process.conds`, `process.event_queues`, `process.containers`, `debug.read_memory`, `debug.read_registers`, `debug.spu_groups`, `debug.read_spu_registers`, `debug.read_local_store`.

The per-process calls take `pid`, accepted either as a number or as a `"0x01010400"` string.

**Mutating** - refused unless the server was started with `--allow-mutating`

`process.load`, `package.install`, `process.pause`, `process.resume`, `process.terminate`, `process.core_dump`, `target.reset`, `target.power_on`, `target.power_off`, `target.power_kill`, `target.wake_on_lan`, `settings.refresh`, `settings.apply`, `settings.commit`, and every other `debug.*` method.

`target.reset` uses the target's configured `reset_mode` and `reset_kind` unless the call has its own `mode` (0 debug, 1 system software, 2 release, 3 the target's boot parameters, or `current`) or `kind` (0 full soft, 1 full hard, 2 quick soft, 3 quick hard). The `options` of `process.load` take `reset_kind` and `reset_mode` as well, for `reset_target`.

**Debugging** - one process per target, shared by all clients

`debug.claim` keeps other debuggers away that ask for it as well; the other calls work without it. `debug.attach` comes first. If the process is attached already, `debug_breakpoint_added` and `debug_watchpoint` tell what is set in it. Addresses, thread ids and values are hex strings; a `status` in the events is the result of the console, 0 = it worked.

| method | parameters |
|---|---|
| `debug.attach` | `pid` |
| `debug.read_memory` | `address`, `[length]`: 1 to 1048576 bytes, 256 if not given |
| `debug.write_memory` | `address`, `data`: two hex digits per byte |
| `debug.read_registers` | `thread` |
| `debug.write_gpr` | `thread`, `index` 0 to 31, `value` |
| `debug.set_breakpoint`, `debug.clear_breakpoint` | `address` |
| `debug.set_watchpoint` | `address`, `[access]`: `write` (default), `read` or `access`. There is only one and it covers 8 aligned bytes |
| `debug.clear_watchpoint` | |
| `debug.resume`, `debug.halt` | `threads[]` |
| `debug.step` | `thread`, `addresses[]`: every place it can come to, `[others[]]`: threads that go on as well |
| `debug.spu_groups` | answers with `debug_spu_groups`, which from then on also comes whenever a group starts for the first time, stops, continues or is gone. The console does not report that the threads of a group have ended, or that it is started once more: call it again to see that |
| `debug.halt_spu_group`, `debug.resume_spu_group` | `group`. SPU threads stop and run as a group only; `debug.halt` does not stop them, `debug.resume` continues all groups |
| `debug.read_spu_registers` | `thread`, whose group has to be stopped |
| `debug.read_local_store` | `thread`, `address`, `[length]`: 1 to 262144 bytes, 256 if not given; also while it runs |

After a lost connection the breakpoints and the attached process are forgotten: call `debug.attach` again, also for the same `pid`. That also removes the breakpoints that are still in the program from before.

## Safety

Mutating verbs are off by default. This drives real hardware - a loop with a bug can power-cycle a console or reset it mid-write - so the permission is opt-in per server process rather than per request. `format_hdd` is deliberately not exposed at all.

Both listeners are local-only. The TCP listener binds to loopback, never `0.0.0.0`: this is a control channel for hardware and does not belong on a network.

## TTY

TTY is a stream, but the request/response surface would make a blocking tail hang a client. Lines are buffered per target (5000 max) and read by cursor:

```json
-> {"id":1,"method":"tty.read","params":{"target":"decr","since":0}}
<- {"id":1,"ok":true,"result":{"lines":["..."],"cursor":42}}
```

Pass the returned `cursor` as the next `since`. Clients that prefer push can ignore this and consume `tty` events instead.

## Who starts the server?

Normally `opentm_tray` does, and owns it: it starts the server with `--allow-mutating --exit-with-owner`, then calls `server.own`, repeating it until the server answers, so being killed outright still takes the server down rather than leaving it holding consoles. Its control channel is a separate local socket (`opentm-supervisor-<user>`) taking one line of JSON per connection - `status`, `ensure_server`, `stop_server`, `open_gui`, `quit`.

`opentm_app --server 127.0.0.1:4300` (or `--server-local <name>`) points the window at a server you started yourself instead. `opentm_app --standalone` runs with no server at all, owning its sessions in-process.

## Testing

`tools/test/rpc_contract.py` exercises the surface without a console - introspection, both guards, argument validation, target resolution, the cursor. `tools/test/rpc_multiclient.py` covers session sharing between clients. Both start the server themselves; set `OPENTM_SERVER` to point at a specific binary.
