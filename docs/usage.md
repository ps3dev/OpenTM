# Using OpenTM

## The pieces

| | |
|---|---|
| `opentm_app` | the GUI |
| `opentm_cli` | runs a program on the console from the command line, and other one-shot actions for scripting |
| `opentm_server` | holds console sessions so several clients can share them |
| `opentm_tray` | tray icon supervisor; owns the server's lifetime |

Running `opentm_app` starts all three. Whichever you launch brings up the rest, so there is no wrong entry point - the window starts the tray with `--no-gui` because it is already the window.

```
opentm_tray ──┬── opentm_server     sessions, outlive the window
              └── opentm_app        the window
```

If a console is still connected when you close the window, it asks whether to keep the connection in the background or to disconnect and exit; Preferences can fix the answer. A kept connection stays with the tray, and reopening the window from there picks the session back up. With no console connected, the tray and the server end with the window, unless another program such as the debugger is using them. A second `opentm_app` raises the existing window instead of adding another. If that window does not respond, it offers to end it and start again. Quitting from the tray shuts the whole set down, and killing the tray outright still takes the server with it (`--exit-with-owner`), so nothing is left holding a console.

`opentm_app --standalone` skips all of that and owns its sessions in one process; they end when the window closes. The same switch lives in Preferences, for people who would rather nothing ran in the background.

The GUI drives one session per target, so several consoles can be connected at once and the panels follow whichever is selected. Output from the others is buffered and replayed when you switch back.

The debugger, `opentm_dbg`, goes through the same server. Tools > Select Target has the targets stored in the target manager and the consoles that are open on the server; "Other Address..." is for one that is neither. Choosing one only selects it, Attach connects. The window title shows it, and the next start has it selected again. `--target` attaches right away, with the name of a stored target or an address, and so does the only console that is open on the server. Targets are added and edited in the target manager only. The debugger also uses its console font. Closing the debugger asks about a connected console in the same way as the target manager, unless that or another program is using it as well.

A console has one debugger window. Starting `opentm_dbg` for a console that is being debugged already, also without any arguments, brings that window to the front and ends. If that window does not respond within two seconds, it asks whether to take over. With `--load` or `--process`, and when such a console is chosen or attached to in another debugger, it asks: "Show That Window", "Take Over" or "Cancel". Taking over detaches the other window. The program is not ended and keeps its breakpoints, which the new window then lists, and the connection to the console stays. Different consoles get a window each, with `--target`. A debugger with `--standalone`, or one that uses another session server, is not noticed.

The Variables pane has the arguments and local variables of the function the program has stopped in, for programs built with `-g` (in PSL1GHT `make DEBUG=1`). Structures, arrays and pointers can be opened, and so can `this` in a C++ method, for the members of the object. `std::string`, `std::vector` and `std::array` are shown by what they contain; **(raw)**, at the end of their rows, has their own members. "not valid" means that their members do not fit together, which is normal before the line that declares the variable has run. What has changed since the last stop is marked. The context menu shows a number in hexadecimal. "optimized out" means that the compiler has not kept the value at this place, which is common with `-O2`. If the caller still tells what an argument was when the function was called, that is shown too.

The Callstack pane has up to 255 callers. Select an entry in the Callstack pane to see the variables of that function, until the program stops again. A function that the compiler has inlined has an entry of its own there. In a caller, a variable that was only in a register can be "not available", if the functions it called have not kept it. **Globals**, at the end of the Variables pane, has the global variables of the source file and is only read when it is opened.

The View menu shows and hides the panes of the debugger. Registers and Disassembly are hidden at first, and Reset Layout goes back to that. Registers also has the vector registers, v0 to v31, as four words each; the tooltip has them as floats. Where the program stops at a place without a source file, the Source pane says so and has a button for the disassembly.

Step Into goes into every function whose source file is found. If you built the toolchain yourself and still have its build folder, that includes functions of the C library; Step Over runs through them.

The Threads pane also has the SPU thread groups of the program, with their threads. For a selected SPU thread the Registers pane shows the pc and r0 to r127, and the Memory pane its local store; the list beside the address switches between the local stores and the main memory. The registers can only be read while the thread is stopped. SPU threads stop and run as a group, with the button below the threads: Halt in the toolbar only stops the PPU threads, while Resume continues everything. "not running" is a group that has not been started yet or whose threads have ended. The console does not report that its threads have ended, or that it is started once more, so the list shows that only after the next stop or change. Where a stopped SPU thread stands is shown in the Source pane. For that the SPU program has to be built with `-g` (in PSL1GHT `make DEBUG=1`) and to be part of the .elf of the PPU program, as `bin2o` puts it there; the debugger recognizes it by the code in the local store. Call stack, variables and disassembly are still those of the PPU thread, and there are no breakpoints in SPU programs yet.

The debugger can load a program or pick a running one from the command line:

```sh
opentm_dbg --list-targets
opentm_dbg --target PS3Dev --load build/game.self --reset -- arg1 "arg 2"
opentm_dbg --target PS3Dev --process game
```

`--load` waits until the console is ready and stops at `main()`, or at the first instruction with `--stop-at-entry`. It asks before it ends a running program. `/app_home` is the folder of the program, unless `--serve` names another one it is in. `--reset` restarts the console first, in the way chosen at the Reset button. `--process` takes a file name, with or without the extension, or a process id, and waits for the program if it is not running yet. Without `--target`, both use the only console open on the server, or the one selected last.

The Console of the target manager and the TTY pane of the debugger are the same: "All" has everything, "Program" what a program prints (PPU, PPU (STDERR) and SPU), and any other stream gets a tab as soon as something arrives on it. The stdout of a PSL1GHT program arrives as PPU (STDERR), its stderr as SPU.

## One console, one owner

The console tracks protocol registration per TCP connection, and it will not give `DBGP` or `DFMP` to a second connection while a first one holds a session. While one program is connected directly, no other can have that console.

OpenTM says so plainly rather than hanging, the console's refusal is otherwise silent, and every later request just comes back `NOPROTO`.

Anything needing concurrent access - or a session that outlives a window - goes through `opentm_server`, which speaks line-delimited JSON over a local socket. See [the server protocol](rpc-protocol.md). Mutating verbs are refused unless it is started with `--allow-mutating`, which the tray does because the GUI cannot load, install, reset or power a console otherwise. Both listeners are loopback-only.

To point the GUI at a server you started yourself:

```sh
opentm_server --allow-mutating &
opentm_app --server 127.0.0.1:4300
```

A crashed client is harmless: the socket closes and the console frees everything. The awkward case is a client that stays connected and stops answering, a sleeping laptop, a partitioned network, which holds the console until the CP reaps the connection after some time.

## Scripting with `opentm_cli`

On macOS `opentm_cli`, like `opentm_server` and `opentm_dbg`, is inside the app, in `/Applications/OpenTM.app/Contents/MacOS/`.

`opentm_cli` does what it is asked, and exits. It says at the start which of the two ways it takes:

- If the session server of the tray runs, because `opentm_app` or `opentm_dbg` is open or was left in the background, it goes through that one. The console stays connected there when it exits, also if it was not connected before.
- Otherwise it opens its own connection and closes it at the end. It starts no server and leaves nothing running, which suits a build step or a CI job. No other program can have the console meanwhile.

`--target` is the name of a target stored in the target manager, or an address with an optional port, as for `opentm_dbg`. For an address, port and type come from the stored target if there is one, or from the session server if it has that console open; otherwise port 1000 means a DEX, and anything else a DECR on port 8530. `--port` and `--type` say it explicitly. `--host` is the old name of `--target` and will go away.

### Running a program

```sh
opentm_cli build/game.fake.self arg1 "arg 2"
opentm_cli --target PS3Dev --replace build/game.fake.self > out.txt 2> err.txt
```

This runs a program on the console like one on this computer:

- Everything after the program goes to it as its arguments, also what starts with `-`. The options of `opentm_cli` come before it.
- What the program writes to stdout and stderr goes to stdout and stderr of `opentm_cli`, byte for byte. Messages and what the console itself prints are hidden, only errors of `opentm_cli` go to stderr. `--verbose` shows all of it there.
- It stays until the program has ended. Ctrl+C ends the program on the console as well, and so do `--pass-on`, `--fail-on` and `--run-timeout` when they end the command. A second Ctrl+C leaves at once; the program may still run then.
- The console runs one program at a time. If there is one already, nothing is loaded and the exit code is 4. `--replace` ends it first, `--reset` restarts the console first.
- Without `--target` it takes the only console that is open on the session server, or else the only one stored in the target manager.
- The rules of PSL1GHT build two files. The console lists and ends only programs that are fake-signed, like `game.fake.self`. `game.self` runs as well, and `opentm_cli` notices when it ends, but Ctrl+C, `--pass-on`, `--fail-on`, `--run-timeout` and `--replace` cannot end it; then `opentm_cli` says so, and `--reset` is the way to get rid of it.
- Exit code 0 means that the program was loaded and has ended. `opentm_cli` does not return the exit code of the program, because the console only reports it for fake-signed ones. So a test has to print its result, for `--pass-on` and `--fail-on`.

Nothing is copied to the console. The folder the program is in is served as `/app_home/`, and the console reads it from there, so every run uses the current build. `--serve` serves another folder, which the program has to be in or below.

A program on the console can read and write the served folder and what is below it, nothing else on this computer. It reaches a file there as `/app_home/data/a.txt`, or by its whole path on this computer as `/host_root/home/me/game/data/a.txt`. With `--serve /` that is every file you have access to, for every program that runs on the console meanwhile, so use it only if you need it; `opentm_cli` says so when it serves a whole drive or your home folder.

With the session server of the tray, the folder is served from the start of the program until `opentm_cli` ends, and then the one from before again. With `--detach` it stays, because the program may still need its files.

A post-build step that runs the thing you just compiled and reports whether it passed:

```sh
opentm_cli --target 192.0.2.10 --serve build --reset \
           --pass-on "RESULT: OK" --fail-on "ASSERT|FATAL" \
           --tty-out run.log build/game.self
```

### Starting without staying, and watching

`--detach` only starts the program and leaves it running, without its output:

```sh
opentm_cli --detach build/game.self arg1
```

Exit code 0 means that it was loaded. A program that reads files from `/app_home/` later needs the session server to run, because without it nothing serves the folder once `opentm_cli` has ended.

`--stdio` watches a program that runs already. It writes what the program prints to stdout and stderr until Ctrl+C, which leaves it running, and goes on after a restart of the console: a lost connection is tried again for some minutes (a console that is switched off is noticed after about 10 seconds), and if that fails it ends with exit code 2. Messages go to stderr, with `--quiet` only errors.

`--load` is the old way to start a program and will go away. With the session server, the folder it serves stays afterwards, also if the program did not start.

`--reset` together with a program reboots first and holds the load until the debug agent is back, rather than firing it at a console on its way down.

The Reset button of the target manager and of the debugger has a drop-down with the type of reset and the mode the console comes up in. "Reset target" in the load dialog uses the same choice. The target manager keeps it per target, the debugger for itself.

| type | what restarts |
| --- | --- |
| Quick Reset (Soft / Hard) | the game system, after a shutdown / at once |
| Full Reset (Soft / Hard) | the whole console, after a shutdown / at once |

Nothing can be loaded or debugged in Release Mode, so a load with a reset into it is refused.

The run ends when the console's own output matches `--pass-on` or `--fail-on`, not after a fixed wait. `--wait-agent` holds the other actions until the debug agent is up - after a power on, say - and `--run-timeout` bounds the whole thing.

### The exit code reports the operation, not the connection

| code | meaning |
|---|---|
| 0 | everything asked for succeeded |
| 1 | usage error |
| 2 | could not reach the console, or the session never came up |
| 3 | timed out waiting for the agent, a reply or a pattern |
| 4 | the console refused an operation (lv2 status, transfer result) |
| 5 | `--fail-on` matched |
| 130 | ended by Ctrl+C; 0 with `--stdio`, where that is the way to end it. 4 if the console cannot end the program |

A load that the console rejects exits 4, not 0. That is the difference between a build step that catches a broken executable and one that does not.

### Verbs

| | |
|---|---|
| run | `--detach`, `--stdio`, `--install PKG`, `--ps` |
| files | `--ls PATH`, `--upload HOST:KIT`, `--download KIT:HOST`, `--mkdir PATH`, `--rm PATH`, `--mv FROM:TO`, `--chmod MODE:PATH`, `--touch PATH` |
| power | `--power-on`, `--power-off [--force]`, `--reset`, `--wol --mac MAC` |
| settings | `--settings-refresh`, `--settings-apply FILE`, `--settings-commit` |
| output | `--tty-out FILE`, `--quiet`, `--pass-on RE`, `--fail-on RE` |
| timing | `--timeout`, `--run-timeout`, `--linger`, `--wait-agent` |

`--help` lists them all. Actions run in a fixed order whatever order you write
them in, so one invocation can create a directory, upload into it and list the
result.

Power control does not need a debug session, the communications processor (DECR-1000 only) answers with the console off - so `--power-on --wait-agent game.self` works from cold.

### Two traps

**Git Bash rewrites unix looking arguments.** MSYS turns `/dev_hdd0/` into `C:/Program Files/Git/dev_hdd0/` before the CLI ever sees it. Export `MSYS_NO_PATHCONV=1` first.

**`/dev_hdd0` itself is not writable.** A `--mkdir /dev_hdd0/thing` is answered with success and creates nothing, and a later upload into it fails with `result=0x4`. Use a subdirectory such as `/dev_hdd0/game_debug`.