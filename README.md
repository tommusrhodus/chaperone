# Chaperone

Answer your coding agents from a Playdate.

Chaperone connects to herdr on your Mac over SSH and lists the agents that need you:

- agents stopped at a prompt: a permission request, a question, or a sign-in
- agents that finished a turn you haven't read yet, such as an agent in auto mode asking "Want me to push this?"

From the Playdate you can approve or deny a request, pick one of a question's options, or reply yes or no to an agent that has finished.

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

**A finished agent.** Its last reply shows, starting at the end. Ⓐ replies "yes", Ⓑ replies "no", ◀ goes back, and the crank scrolls.

An agent leaves the list when it starts working again, or once herdr marks its turn as read.

## Security

Chaperone's key can do one thing on your Mac: run `hc connect`. Setup adds it to `~/.ssh/authorized_keys` like this:

```
restrict,command="/path/to/hc connect" ssh-ed25519 AAAA... chaperone
```

`restrict` turns off every kind of forwarding, and terminals. `command=` means the key can't run anything else.

But `hc connect` can answer your agents, and an agent can run commands. Treat the Playdate as a key to your Mac:

- The key and the Mac's host key are stored in Chaperone's data folder on the Playdate. Anyone who can open the Playdate's data disk can copy them.
- To stop the Playdate connecting, delete the line ending in ` chaperone` from `~/.ssh/authorized_keys`.
- Your password is used once during setup. Chaperone doesn't save it, and clears it from memory once it has been sent.

How the pieces fit:

- **SSH.** Chaperone has its own SSH client, built on [Monocypher](https://monocypher.org). It supports curve25519-sha256 key exchange with strict key exchange, ssh-ed25519 host keys and chacha20-poly1305. It accepts the host key on first use, after you've checked the fingerprint, and refuses any other host key after that.
- **Random numbers.** The Playdate has no secure random source. Every frame, Chaperone mixes the clocks, battery voltage, crank angle, accelerometer and buttons into a pool. During setup, it combines that pool with 32 random bytes from the Mac. After that it advances a saved seed on each launch.
- **herdr.** Chaperone speaks JSON-RPC to `hc connect`. It asks for the terminal list every 2 seconds. It answers with `terminal.keys` (Enter, Esc, arrow keys) and `terminal.send` (yes or no).

## Development

- The tests run on the Mac:

  ```sh
  cc -std=c11 -Isrc -Ivendor/jsmn tests/options_test.c src/pager.c -o options_test && ./options_test
  cc -std=c11 -Isrc tests/sha256_test.c src/sha256.c -o sha256_test && ./sha256_test
  ```

  The first checks how option lists are read off an agent's screen. The second checks SHA-256.
- `tools/harness.c` runs the SSH and pager code on the Mac against a real `hc connect`, with scripted approve, deny, pick and reply actions. Usage is at the top of the file. Build it with:

  ```sh
  cc -std=c11 -Isrc -Ivendor/monocypher -Ivendor/jsmn tools/harness.c src/ssh.c src/sha256.c src/config.c \
     src/pager.c src/pair.c src/b64.c src/rng.c vendor/monocypher/monocypher.c \
     vendor/monocypher/monocypher-ed25519.c -o harness
  ```
- `make DYLIB_FLAGS="-dynamiclib -rdynamic -DFRAME_DUMP -DDEMO"` builds a Simulator version that steps through every screen with made-up data. With `FRAME_DUMP`, it also saves each screen to the data folder.
- To keep a log on the device, build with `make EXTRA_DEFS=-DLOG_FILE`. Chaperone then appends to `log.txt` in its data folder.
- For testing, a `setup.txt` in the data folder with `host=`, `user=` and `password=` lines fills in the setup form. Chaperone deletes it as soon as it has read it. It holds your password in plain text until then, so only use it on a Playdate you control.

## Third-party code

- [Monocypher](https://monocypher.org) 4.0.2, in `vendor/monocypher`: BSD 2-clause or CC0, your choice (see `LICENCE.md` there).
- [jsmn](https://github.com/zserge/jsmn), in `vendor/jsmn`: MIT (see `LICENSE` there).

## Licence

Chaperone is released under the MIT licence: see `LICENSE`. The third-party code above keeps its own licences.
