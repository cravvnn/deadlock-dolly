### Deadlock Dolly v0.8.29-beta

**0.8.29-beta**

- **In-Game Return to Fast Stream Prompt & Timeline Pill After Native F9.** *Before:* opening Native F9 switched Dolly out of Fast Replay into classic `.dem` mode with no in-game indicator or return button, so returning to Dolly editing caused every subsequent Play Shot to reload the full replay from tick 0 unless you alt-tabbed to the desktop window. *After:* leaving Native F9 automatically shows a one-shot prompt above the in-game Replay timeline (`Return to Fast Stream` / `Stay`) with zero duplicate header buttons; clicking `Stay` dismisses the prompt into a compact top-right `Native F9` + `Fast Stream` fallback pill.

- **Dynamic `Camera -> Fly` Fast Stream Action & Zero-ABI Wire Sync.** *Before:* the `Camera -> Fly` drawer always showed `Open Native F9` even while already in classic F9 mode, and `DLYLITE1` did not carry classic F9 state into the overlay. *After:* `DLYLITE1` publishes classic F9 / Fast Stream return eligibility in its reserved flag bits (zero shared-memory ABI change), and `Camera -> Fly` flips cleanly to a primary `Return to Fast Stream` button while in classic F9 mode.
