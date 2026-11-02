# Live browser DOM integration

The existing BSD license in LICENSE continues to apply. XJ380 adds these small
integration APIs rather than depending on private engine layouts:

- `element::attributes`, `remove_attr` and `reset_styles` expose DOM attributes
  and let a document discard selectors from the previous stylesheet pass.
- Text data can be replaced in place. Script/style elements retain attributes,
  raw text children and parent links while remaining hidden for rendering.
  Script/style raw text and textarea/title RCDATA are not split into rendered
  word nodes. In particular, a textarea containing an escaped HTML template
  retains one text node instead of creating thousands of layout tokens.
- `document::rebuild()` reapplies styles and rebuilds the render tree without
  replacing DOM element identities. Old stylesheets and media lists are cleared
  before style/link nodes are parsed again, so mutations do not accumulate CSS.
- HTML fragments also work on detached parents, with initialized inherited
  styles and no assumption that a render item already exists. Textarea/title
  fragments use their RCDATA parsing context and retain a single text node.
- Interned string IDs have an explicit 32-bit signed underlying type: dynamic
  IDs are not confined to the range of the predefined enum constants. CSS
  `text-decoration: none` keeps its zero mask rather than shifting by -1.
- Flex containers register their render boxes for DOM geometry queries. Hidden
  and absolutely/fixed-positioned children do not consume space in flex lines;
  positioned children retain boxes for the normal positioned-layout pass.
- Percentage heights with an indefinite containing-block height remain auto.
  Replaced-image layout uses that resolved height state to preserve the image's
  intrinsic ratio, instead of treating a numeric height estimate as a CSS basis.
  Column flex passes preserve this distinction unless the container height or
  the item's used flex basis is definite. This follows the cases in
  [Flexbox section 9.8](https://www.w3.org/TR/css-flexbox-1/#definite-sizes) and
  avoids percentage-image feedback and a footer overlapping overflowing cards.

First-party page execution and DOM bindings live in
`user/browser/browser_js.cpp` and `browser_js_bootstrap.h`. They do not expose
kernel pointers or OS modules to JavaScript.
