# ⏸️ Paused: knob driver update (30 Dec 2026)

**Where it stands:** the code is finished, reviewed and built, but it has never been tried on the real keyboard. It is parked in [PR #2](https://github.com/vincenttan5/zmk-sofle/pull/2) on the branch `knob-driver-debounce`, and is not merged into `main`.

## What it changes

- 🎛️ **Knob:** replaces the standard knob driver, which misses every other click on this knob, with the original author's newer driver plus fixes for lost clicks, wrong direction and a false step at power-on.
- 🖱️ **Scrolling:** each knob click on a scroll layer sends one fixed scroll step.
- ⌨️ **Keys:** the debounce delay goes from 8 ms to 5 ms, so keys respond slightly faster.

The key layout is the same as `main`: the Right GUI / Layer 2 swap and the brightness fix were already merged in PR #1.

## To pick it up again

1. Open the [builds for this branch](https://github.com/vincenttan5/zmk-sofle/actions/workflows/build.yml?query=branch%3Aknob-driver-debounce), click the newest green one and download `firmware`. GitHub deletes it after about 90 days. If it has gone, click **Run workflow** on that page and choose `knob-driver-debounce` to build it again.
2. Flash **both** halves:
   - left: `eyelash_sofle_studio_left.uf2`
   - right: `nice_view_custom-eyelash_sofle_right-zmk.uf2`
   - ⚠️ not the `settings_reset` file, which wipes the Bluetooth pairings
3. Test volume, scrolling, direction (slow and fast) and normal typing.
4. If it all works, merge PR #2. If not, flash the same two files from a [`main` build](https://github.com/vincenttan5/zmk-sofle/actions/workflows/build.yml?query=branch%3Amain) to go back.

## Good to know

- **Review:** Codex signed off the code at `8ff34c5`. This note is the only change since then.
- **Known limit:** letting go of the layer key straight after two very quick scroll clicks can turn the second one into a volume step. If that happens in real use, the fix is to drop waiting clicks when the layer changes.
- **Original author's version:** as of 27 Dec 2026 their driver still had the lost-click, direction, power-on and pin-reading bugs fixed here.

Delete this file when PR #2 is merged.
