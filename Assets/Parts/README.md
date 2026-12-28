# Steven's 3D knobs and buttons

`original/` holds untouched copies of Hybrid Elite Mafia's own art from his parts
library, repository **The-Hybrid-Elite-Mafia/HybridCore**, folder `assets/parts`, commit
`162a09d6480c9a5a8f1649366981bdba9a62f9cc`. HybridCore itself was only read, never changed.

| file | used for |
|---|---|
| knob-cyan, knob-amber | every round knob |
| square-off, square-on | every button, drop-down, sequencer step and tab |
| power-off, power-on | on/off switches (micro-clipper, BEAT FORGE, plugin 11, FORMANT PRESERVE) |

`split.py` takes them apart into `layers/`, which is what the app loads:

* knob **base** - the metal with its lights off; it never turns, so the light on the metal stays put
* knob **ring** - only the light ring; the app shows it from the start (or 0) to the real value
* knob **pointer** - the marker; the app turns it to the real value
* the buttons, centred and evenly trimmed; the app keeps the frame and stretches the face

The biggest masters that exist are 256 pixels, so the layers are enlarged twice; at Windows zoom 200 % the largest
plugin knobs are drawn slightly above the size of the original art.
