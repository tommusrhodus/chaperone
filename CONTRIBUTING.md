# Contributing to Chaperone

Bug reports, ideas and pull requests are welcome.

## Reporting a bug

[Open an issue](https://github.com/tommusrhodus/chaperone/issues) and say:

- what you did, what you expected and what happened
- which version of Chaperone, herdr (`hc --version`) and the Playdate system you use
- for a crash, the newest entry in `crashlog.txt`, which is at the top level of the Playdate's data disk

Leave out anything private. An agent's screen can show code and file paths. Never post `config.txt` from Chaperone's data folder: it holds the key that logs in to your Mac.

## Building

You need the [Playdate SDK](https://play.date/dev/) (Chaperone uses 3.1.2) and the Arm compiler, with `arm-none-eabi-gcc` on your `PATH`. Then:

```sh
make
```

That builds `Chaperone.pdx` for the Playdate and the Simulator. If `make` can't find the SDK, set `PLAYDATE_SDK_PATH` to its folder.

The fingerprint font is copied from the SDK at build time. The SDK's licence doesn't allow passing on its files, so please don't add any to the repository.

## Testing

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests on your computer |
| `make demo` | Builds `build/Demo.pdx`, a Simulator version that steps through every screen with made-up data and saves each one to its data folder |
| `make harness` | Builds `build-mac/harness`, which runs the SSH and pager code on the Mac against a real `hc connect` |
| `make EXTRA_DEFS=-DLOG_FILE` | Builds a version that keeps a log on the Playdate |

- `tests/app_test.c` runs the whole app on a pretend Playdate, with the test pressing the buttons and playing the Mac. The others check how option lists and the input box are read off an agent's screen, the fingerprint's picture, and SHA-256.
- The harness can approve, deny, pick, reply, dismiss and send a suggestion. Usage is at the top of `tools/harness.c`. It answers real agents, so start one just for testing and use its address.
- The log build appends to `log.txt` in Chaperone's data folder. Once a minute it logs how many frames it ran and drew, how long they took, and the battery level.
- A `setup.txt` in the data folder with `host=`, `user=` and `password=` lines fills in the setup form. Chaperone deletes it as soon as it has read it. It holds your password in plain text until then, so only use it on a Playdate you control.
- A crash address minus `0x90000000` is an offset into the `pdex.elf` from the same build. Look it up with `arm-none-eabi-addr2line -f -e pdex.elf <offset>`.

The Simulator can't show how the app feels on the device, so try changes to input, drawing or networking on a Playdate if you have one, and say in the pull request whether you did.

## Finding your way around

- `src/app.h` says what each of the app's files does. Start there.
- `src/ssh.c` is the SSH client, `src/pager.c` talks to herdr, and `src/menu.c` reads the options off an agent's screen.
- `Source/` is what goes into the app besides the code, `tools/` holds scripts and the harness, and `vendor/` holds other people's code.

## Pull requests

- Branch from `trunk` and keep each pull request to one change.
- Add a test to `tests/` for a change in behaviour, and make sure `make test` passes. GitHub Actions runs the tests and builds the app on every pull request.
- For a change to a screen, add before and after pictures from `make demo`. It saves PBM files, which ImageMagick turns into pictures like the ones in `screenshots/`:

  ```sh
  magick demo-25-list-many.pbm -scale 200% list.png
  ```

- Use made-up names, addresses and agents in code, tests and pictures.
- Update the README if you change what a button does.

Be especially careful with anything that sends an answer. An approval can run a command on someone's Mac, so Chaperone must never send one the person didn't choose, or couldn't read in full.

Your contribution is released under the project's [MIT licence](LICENSE).

## Releasing

For maintainers:

1. Set `version=` in `Source/pdxinfo`, add 1 to `buildNumber=`, and push to `trunk`.
2. When the build passes, push a tag that matches the version, such as `v1.1` for `version=1.1`.

GitHub Actions builds the tag and publishes a release with `Chaperone.pdx.zip`. If the tag and the version don't match, it stops.
