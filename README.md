# Chaperone

[![Build](https://github.com/tommusrhodus/chaperone/actions/workflows/build.yml/badge.svg)](https://github.com/tommusrhodus/chaperone/actions/workflows/build.yml)

Answer your coding agents from a [Playdate](https://play.date).

Chaperone connects to [herdr](https://herdr.dev) on your Mac over SSH and lists the agents that need you:

- agents stopped at a prompt: a permission request, a question, or a sign-in
- agents that finished a turn you haven't read yet, such as an agent in auto mode asking "Want me to push this?"

You can approve or deny a request, pick one of a question's options, or reply to an agent that has finished: yes, no, the reply Claude Code suggests, or your own words.

| | |
| --- | --- |
| ![The list of waiting agents, with Approve and Deny on the buttons](screenshots/list.png) | ![An agent's question, with its options to choose from](screenshots/options.png) |
| The agents waiting for you | Pick one of a question's options |
| ![A finished agent's last message, with replies to choose from](screenshots/replies.png) | ![A bar saying an approval is about to be sent, with Undo on the B button](screenshots/undo.png) |
| Reply to an agent that has finished | Take an answer back before it's sent |

There are more in [`screenshots`](screenshots).

Chaperone isn't made by Panic or by herdr's authors.

## What you need

- A Playdate running a system version with TCP networking (2.7 or later). Chaperone is built with SDK 3.1.2.
- A Mac running herdr, with its `hc` command installed. Chaperone looks for `hc` on your login shell's `PATH`, then in `~/.local/bin`.
- Remote Login turned on in the Mac's sharing settings.
- The Playdate and the Mac on the same network. Use the Mac's IP address: `.local` names don't resolve on the Playdate.

## Install

Download `Chaperone.pdx.zip` from the [latest release](https://github.com/tommusrhodus/chaperone/releases/latest), then either:

- **Over Wi-Fi:** upload the zip at [play.date/account/sideload](https://play.date/account/sideload/), then download the app from your Playdate's settings.
- **Over USB:** unzip it and copy `Chaperone.pdx` to the Playdate's `Games` folder. With the [Playdate SDK](https://play.date/dev/) installed:

  ```sh
  pdutil /dev/cu.usbmodemPDU1_* datadisk    # the Playdate shows up as a disk
  cp -R Chaperone.pdx /Volumes/PLAYDATE/Games/
  diskutil eject /Volumes/PLAYDATE
  ```

  `pdutil` is in the SDK's `bin` folder.

To build it yourself, see [CONTRIBUTING.md](CONTRIBUTING.md).

## First-time setup

1. Open Chaperone. Dial the Mac's IP address with the crank or the D-pad (Ⓑ opens the keyboard, for a host name), then type your Mac user name and password.
2. Chaperone shows the Mac's host key fingerprint, as the picture OpenSSH draws of it and the code's first and last characters. Check them against the Mac's own:

   ```sh
   ssh-keygen -lvf /etc/ssh/ssh_host_ed25519_key.pub
   ```

   Press Ⓐ only if they match. Your password isn't sent until you do.
3. Chaperone logs in with your password once. It adds its own key to `~/.ssh/authorized_keys`, saves the connection, and forgets the password.

From then on it logs in with that key. To pair again, or with another Mac, choose "change mac" from the Playdate's menu.

## Using it

The buttons mean the same on every screen. Ⓐ is yes, Ⓑ is no or undo, ▶ opens, ◀ goes back, up and down move, and the crank scrolls.

The bar at the top left is the Playdate's battery. On USB power the system may not update its level until an app starts again.

**The list.** Agents waiting for an answer come first, longest wait first. Then those that need you to sign in at the Mac, finished ones, and the ones you've answered. The black label at the top counts only the first kind.

| Agent | Ⓐ | Ⓑ | ▶ |
| --- | --- | --- | --- |
| Asking permission | Approve, or Review | Deny | Open its screen |
| Asking a question | See the options | Dismiss | Open its screen |
| Finished a turn | Reply | Dismiss | Open its screen |
| Needs a sign-in, or answered | Nothing | Nothing | Open its screen |

Ⓐ says Review, and opens the agent's screen, when the request doesn't fit on its row, was cut short, or isn't a plain "use this tool" request. So nothing is approved from the list unless all of it was there to read.

**Undo.** An answer is sent 2 seconds after you give it. Until then Ⓑ takes it back. Answering another agent, opening a screen or opening the Playdate's menu sends it at once. If the agent moves on before it's sent, or the Playdate is locked, it isn't sent, and Chaperone says so.

**An agent's screen.** Its text is at the top, starting at the end, and the options on its menu are below. Up and down move between them, Ⓐ chooses, and Ⓑ denies or dismisses. With no options, up and down scroll.

**A finished agent.** The options are replies: yes, no, the reply in its input box if there is one, and "Type something", which opens the keyboard. Ⓐ sends the one you picked. Ⓑ dismisses it: the turn is marked as read in herdr, so the agent leaves the list, and nothing is sent to it. Claude Code puts a suggested reply in the input box, and Chaperone sends it as you would at the Mac: Right, then Enter. A draft typed at the Mac looks the same, so it's offered too.

An agent's own text is set in Chaperone Mono, a monospaced font, and its screen shows white on black. Characters the font lacks become plain ones (`❯` becomes `>`), or fall back to Roobert.

An agent leaves the list when it starts working again, or once herdr marks its turn as read. If a finished agent doesn't show up, check whether it was on screen in herdr on your Mac: that can count as reading it. Agents waiting for an answer always show.

For a moment after the list or a screen changes by itself, Chaperone ignores Ⓐ, Ⓑ and ▶, so you can't answer something you haven't seen.

**Offline.** While it connects, Chaperone shows each step. If one fails, it says why and tries again after 5 seconds, then 10, 20 and every 30. Ⓐ tries now, and Ⓑ goes to setup. Locking the Playdate closes the connection, and unlocking opens it again.

**The Playdate's menu.** "change mac" opens setup. "sounds" plays two notes when an agent starts waiting for an answer. "stay awake" stops the Playdate locking by itself while Chaperone is connected. Both start switched on.

**Saving power.** Chaperone keeps Wi-Fi on so that herdr can tell it about agents straight away. In one test, unplugged and connected with "stay awake" on, a Playdate used about 28% of its battery an hour. Switch "stay awake" off to let the Playdate lock after 3 minutes, as usual. Chaperone redraws the screen only when something on it changes. After 10 seconds with nothing pressed it also checks for presses and messages only once a second, so the press that wakes it can take up to a second to register. The accelerometer is on only while Chaperone collects random numbers: at launch and during setup.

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
- **herdr.** Chaperone speaks JSON-RPC to `hc connect`. A second `hc connect`, on a second channel of the same SSH connection, runs `events.subscribe`, so herdr tells Chaperone as soon as an agent changes, and Chaperone then reads the terminal list. A subscribed connection carries nothing else, which is why it needs its own channel. If that channel can't start, Chaperone asks for the list every 2 seconds instead. It answers with `terminal.keys` (Enter, Esc, arrow keys) and `terminal.send` (replies), and dismisses a finished agent with `terminal.label`, which sets herdr's `herdr.seen` label to the turn you've read.

## Contributing

Bug reports and pull requests are welcome. [CONTRIBUTING.md](CONTRIBUTING.md) says how to build, test and release Chaperone.

## Third-party code

- [Monocypher](https://monocypher.org) 4.0.2, in `vendor/monocypher`: BSD 2-clause or CC0, your choice (see `LICENCE.md` there).
- [jsmn](https://github.com/zserge/jsmn), in `vendor/jsmn`: MIT (see `LICENSE` there).
- Chaperone Mono, in `fonts`: Terminus Font 18 Bold by Dimitar Toshkov Zhekov, converted to the Playdate's format by `tools/bdf2pd.py`. It is under the SIL Open Font License 1.1 (see `fonts/OFL.txt`), and goes into the app with that licence. The licence reserves the name Terminus Font, so the converted font has its own name.

## Licence

Chaperone is released under the MIT licence: see [`LICENSE`](LICENSE). The third-party code and font above keep their own licences.
