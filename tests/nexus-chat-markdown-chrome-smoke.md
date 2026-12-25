# Manual check: chats, markdown, chrome, models and permissions

For docs/design/chat-markdown-chrome.md, section 10. Run at 100%, 150% and 200%.
No real provider is called without the user's agreement.

1. The gold frame of every panel is identical to the screenshot before: corners, line, colour.
2. No black strip or plain blue rectangle: docked, floating, Command, Agent, editor and Floor
   menu bars.
3. Normal, hover, selected, an unfocused panel and keyboard focus can be told apart. Many tabs
   shrink with an ellipsis and a tooltip, then scroll.
4. Drag a tab to reorder, undock and dock it. Resize panels: the corners stay on their tabs.
5. Floor alone shows no tab bar; opening the editor shows it; closing it hides it again.
6. Buttons, disabled buttons and the editor and terminal bars match the tab and button colours.
7. Stream an answer with every markdown form: no jumping, no leftover text, and the scroll
   position stays. Copy a code block and compare it. Scroll a wide block.
8. Click a link: the browser opens once. Hovering and scrolling open nothing.
9. After a restart, continue a chat from History while another workspace is selected, then use
   `New chat`. Leave a chat's folder missing to see the reason and a disabled Send.
10. An agent shows its model on its first frame, pending agents too. Save other settings during
    a run and check the run's model does not change.
11. With real CLIs, only with the user's agreement: allow and deny one read outside the
    workspace per provider, and let one request time out. With `allow_shell` off, allow and deny
    one command. Check the card's text, its folder, the remaining time, and that the tab reads
    `User prompts (n)`.
12. Start one request and leave it unanswered until the five minutes pass. The card becomes
    timed out; a later request in the same turn is denied at once without a second card.
