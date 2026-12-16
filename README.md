# Chaperone

Answer your coding agents from a Playdate.

Chaperone connects to herdr on your Mac over SSH and lists the agents that need you:

- agents stopped at a prompt: a permission request, a question, or a sign-in
- agents that finished a turn you haven't read yet, such as an agent in auto mode asking "Want me to push this?"

From the Playdate you can approve or deny a request, pick one of a question's options, or reply to an agent that has finished: yes, no, or the reply Claude Code suggests.

Chaperone isn't made by Panic or by herdr's authors.

## What you need

- A Playdate running a system version with TCP networking (2.7 or later). Chaperone is built with SDK 3.1.2.
- A Mac running herdr, with its `hc` command installed. Chaperone looks for `hc` on your login shell's `PATH`, then in `~/.local/bin`.
- Remote Login turned on in the Mac's sharing settings.
- The Playdate and the Mac on the same network. Use the Mac's IP address: `.local` names don't resolve on the Playdate.

## Build and install

Install the [Playdate SDK](https://play.date/dev/) and run:

```sh
make
```

That builds `Chaperone.pdx` for the device and the Simulator. The fingerprint font comes from the SDK at build time: the SDK's licence doesn't allow passing on its files, so they aren't in this repository.

To install it on a Playdate connected over USB:

```sh
pdutil /dev/cu.usbmodemPDU1_* datadisk    # the Playdate shows up as a disk
cp -R Chaperone.pdx /Volumes/PLAYDATE/Games/
diskutil eject /Volumes/PLAYDATE
```

`pdutil` is in the SDK's `bin` folder. You can also sideload the `.pdx` through your account on play.date.

## First-time setup

1. Open Chaperone and enter the Mac's IP address, your Mac user name and your Mac password, using the Playdate's keyboard.
2. Chaperone shows the Mac's host key fingerprint. Check it against the Mac's own:

   ```sh
   ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub
   ```

   Press Ⓐ only if they match.
3. Chaperone logs in with your password once. It adds its own key to `~/.ssh/authorized_keys`, saves the connection, and forgets the password.

From then on it logs in with that key. To pair again, choose "set up again" from the Playdate's menu.

## Using it

**The list.** Waiting agents come first, then finished ones, newest first. Up and down move between them.

| Agent | Ⓐ | Ⓑ | ▶ |
| --- | --- | --- | --- |
| Asking permission, or to sign in | Approve | Deny | Read its screen |
| Asking a question | See the options | Dismiss | Read its screen |
| Finished a turn | Read and reply | Nothing | Read its screen |

**Options.** The question shows at the top and its options below. Up and down move, Ⓐ chooses, Ⓑ dismisses or denies, and ◀ goes back. The crank scrolls the question.

**A finished agent.** Its last reply shows, starting at the end. Ⓐ replies "yes", Ⓑ replies "no", ◀ goes back, and the crank scrolls. If its input box holds a suggested reply, the suggestion shows as a highlighted line under the reply, and ▶ sends it: Chaperone presses Right, then Enter, as you would at the Mac. A draft typed at the Mac looks the same to Chaperone, so ▶ sends that instead.

An agent's own text is set in Chaperone Mono, a monospaced font, and its screen shows white on black. Characters the font lacks become plain ones (`❯` becomes `>`), or fall back to Roobert.

An agent leaves the list when it starts working again, or once herdr marks its turn as read.

If the list or a screen changes just as you press Ⓐ, Ⓑ or ▶, Chaperone ignores that press, so you can't answer something you haven't seen.

**Offline.** If the connection drops, Chaperone tries again after 5 seconds, then 10, 20 and every 30. Ⓐ tries now. Locking the Playdate closes the connection, and unlocking opens it again.

**Saving power.** Chaperone redraws the screen only when something on it changes. After 10 seconds with nothing pressed it also checks for presses and messages only once a second, so the press that wakes it can take up to a second to register. The accelerometer is on only while Chaperone collects random numbers: at launch and during setup.

## Security

Chaperone's key can do one thing on your Mac: run `hc connect`. Setup adds it to `~/.ssh/authorized_keys` like this:

```
restrict,command="/path/to/hc connect" ssh-ed25519 AAAA... chaperone
```

`restrict` turns off every kind of forwarding, and terminals. `command=` means the key can't run anything else: both of Chaperone's SSH channels run that same command.

But `hc connect` can answer your agents, and an agent can run commands. Treat the Playdate as a key to your Mac:

- The key and the Mac's host key are stored in Chaperone's data folder on the Playdate. Anyone who can open the Playdate's data disk can copy them.
- To stop the Playdate connecting, delete the line ending in ` chaperone` from `~/.ssh/authorized_keys`.
- Your password is used once during setup. Chaperone doesn't save it, and clears it from memory once it has been sent.

How the pieces fit:

- **SSH.** Chaperone has its own SSH client, built on [Monocypher](https://monocypher.org). It supports curve25519-sha256 key exchange with strict key exchange, ssh-ed25519 host keys and chacha20-poly1305. It accepts the host key on first use, after you've checked the fingerprint, and refuses any other host key after that.
- **Random numbers.** The Playdate has no secure random source. At launch and during setup, Chaperone mixes the clocks, battery voltage, crank angle, accelerometer and buttons into a pool, every frame. During setup, it combines that pool with 32 random bytes from the Mac. After that it advances a saved seed on each launch.
- **herdr.** Chaperone speaks JSON-RPC to `hc connect`. A second `hc connect`, on a second channel of the same SSH connection, runs `events.subscribe`, so herdr tells Chaperone as soon as an agent changes, and Chaperone then reads the terminal list. A subscribed connection carries nothing else, which is why it needs its own channel. If that channel can't start, Chaperone asks for the list every 2 seconds instead. It answers with `terminal.keys` (Enter, Esc, arrow keys) and `terminal.send` (yes or no).

## Development

- `make test` runs the tests, on the Mac. `tests/app_test.c` runs the whole app on a pretend Playdate, with the test pressing the buttons and playing the Mac. The others check how option lists and the input box are read off an agent's screen, and SHA-256.
- `make harness` builds `build-mac/harness`, which runs the SSH and pager code on the Mac against a real `hc connect`, with scripted approve, deny, pick, reply and send-suggestion actions. Usage is at the top of `tools/harness.c`.
- `make demo` builds `build/Demo.pdx`, a Simulator version that steps through every screen with made-up data and saves each one to its data folder.
- To keep a log on the device, build with `make EXTRA_DEFS=-DLOG_FILE`. Chaperone then appends to `log.txt` in its data folder. Once a minute it logs how many frames it ran and drew, how long they took, and the battery level.
- `src/app.h` says what each of the app's files does.
- For testing, a `setup.txt` in the data folder with `host=`, `user=` and `password=` lines fills in the setup form. Chaperone deletes it as soon as it has read it. It holds your password in plain text until then, so only use it on a Playdate you control.

## Third-party code

- [Monocypher](https://monocypher.org) 4.0.2, in `vendor/monocypher`: BSD 2-clause or CC0, your choice (see `LICENCE.md` there).
- [jsmn](https://github.com/zserge/jsmn), in `vendor/jsmn`: MIT (see `LICENSE` there).
- Chaperone Mono, in `fonts`: Terminus Font 18 Bold by Dimitar Toshkov Zhekov, converted to the Playdate's format by `tools/bdf2pd.py`. It is under the SIL Open Font License 1.1 (see `fonts/OFL.txt`), and goes into the app with that licence. The licence reserves the name Terminus Font, so the converted font has its own name.

## Licence

Chaperone is released under the MIT licence: see `LICENSE`. The third-party code and font above keep their own licences.
