# Nexus floating prompt notice: manual desktop smoke checklist

Scope: the floating prompt notice backed by `src/app/prompt_notice.h` (logic tests in
`tests/test_prompt_notice.cpp`). This checklist verifies the visible behaviour, focus handling,
z-ordering and layout across DPI scales that the offline doctest suite cannot inspect.

Run on Windows with a scratch `LOCALAPPDATA` and a fake provider executable that can emit
permission requests and questions. Never use a real provider account or network access.

## Setup

- [ ] Build the app and headless tests, including `test_prompt_notice`:
      All `test_prompt_notice` cases (PN1–PN8) pass.
- [ ] Run at each display scale: **100%**, **150%**, and **200%**. Record any clipping,
      overlapping, or unreadable text at each scale.
- [ ] Launch Nexus with a scratch `LOCALAPPDATA` and a workspace containing the fake provider.
- [ ] Keep `Code Editor` open as a central tab and a file open for typing; have a clean git
      workspace ready for `Source Control`.

## A. Visibility over every tab without stealing focus

Check each of the following tabs with the floating notice appearing while you are actively
typing (for example, typing into the Prompt composer, Terminal input, Code Editor buffer, or
Source Control commit message field):

- [ ] **Prompt tab** (100% / 150% / 200%): notice card appears over the app while Prompt is
      active. Typing continues directly into the Prompt field without losing focus.
- [ ] **Terminal tab** (100% / 150% / 200%): notice card appears while Terminal is active.
      Typing continues in the terminal session without losing focus.
- [ ] **Code Editor tab** (100% / 150% / 200%): notice card appears while Code Editor is active.
      Typing continues in the editor buffer without losing focus.
- [ ] **Source Control tab** (100% / 150% / 200%): notice card appears while Source Control is
      active. Typing continues in the commit message / filter field without losing focus.

## B. Actions on the notice card

- [ ] **Allow once**: trigger a command/permission prompt; wait ~500 ms for the buttons to arm;
      click `Allow once`. The prompt resolves, the card clears (or advances to the next prompt),
      and the agent proceeds.
- [ ] **Deny**: trigger a permission prompt; click `Deny`. The prompt resolves as denied and the
      card clears or advances.
- [ ] **Send reply**: trigger a question prompt; type a reply in the card's reply field and click
      `Send reply`. The answer is sent and the card clears or advances.
- [ ] **No default button for Enter**: with a prompt card visible and armed (including after
      switching to a newly shown permission notice with `Ctrl+Tab` when it has no preview), press
      `Enter` while typing in the active tab and after focusing the card itself outside a
      multi-line input. `Enter` does not trigger `Allow once`, `Deny`, `Send reply`, or `Later`
      as a default button. Minimize to the strip and repeat after focusing the strip: `Enter`
      does not trigger `Show` as a default button.
- [ ] **Double-click guard**: with two prompts queued, click `Allow once` quickly twice on the
      first prompt. The second prompt does not get approved by the second click because it
      re-arms for 500 ms.

## C. Multiple prompts, Later and Show

- [ ] **Several prompts one after another**: queue 3 prompts. The card stays on the oldest
      prompt and shows the waiting count. Answering or expiring the first advances to the second,
      then the third, then hides the notice.
- [ ] **Later and Show**: click `Later` on the card. It collapses into the minimized strip
      showing the waiting state. Click `Show` on the strip. The card returns and buttons are
      temporarily disarmed for 500 ms before accepting clicks.
- [ ] **New prompt while minimized**: with the notice minimized to the strip, trigger a new
      prompt. The card reopens automatically and re-arms.
- [ ] **Seen prompt after minimizing**: with two prompts queued, click `Later`, then resolve the
      first prompt from the `User prompts` tab. The already-seen second prompt does not reopen
      the minimized strip.

## D. Scrolling, User prompts tab, modals and minimum window size

- [ ] **Long command scrolling**: trigger a permission prompt with a very long multi-line command.
      The command text scrolls inside the card while the `Allow once` / `Deny` buttons remain
      visible and clickable at 100%, 150%, and 200% scale.
- [ ] **User prompts tab still works (count, history, working cards)**: open the `User prompts`
      tab in the Command panel while prompts are pending and after resolving earlier prompts. The
      tab keeps its pending count, retains resolved prompt history cards (allowed, denied, and
      answered), and answering/allowing/denying from a card in that tab resolves the prompt and
      updates/hides the floating notice consistently.
- [ ] **Shared reply draft**: for a pending question prompt, type a draft reply on the floating
      notice card, then open the `User prompts` tab and confirm the exact same draft text is shown
      in the tab's card. Edit the draft in the `User prompts` tab and confirm the floating notice
      card reflects the updated draft without keeping a second independent copy.
- [ ] **Modal dialogs stay above the card**: with the floating notice visible, open a modal
      dialog (for example, `Close Code Editor?` on a dirty file, `Unsaved files`, or
      `Stop the run?`). The modal renders above the card and captures input properly.
- [ ] **Minimum window size**: resize Nexus to its minimum window size at 100%, 150%, and 200%
      scale with a prompt card visible (and with the strip visible). Neither the card nor the
      buttons clip off-screen or become unreachable.

## E. Results record

Record for each scale (100%, 150%, 200%):

- [ ] Build/commit state and scratch `LOCALAPPDATA` path.
- [ ] Any focus steal, clipping, overlap, z-order issue, or unreachable button, with exact
      control names and wording.
