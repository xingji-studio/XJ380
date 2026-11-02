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
- CSS lengths accept typed `calc()`, `min()`, `max()` and `clamp()` trees.
  Font/viewport units bind during computed-style conversion; percentage terms
  remain deferred until the containing size is available, including indefinite
  height and flex-basis checks. Scalar multiplication/division is supported;
  dimensional products, division by zero and non-finite arithmetic are rejected.
  Math has a 256-node/32-nesting budget and resolved coordinates are bounded to
  +/-1 billion pixels. The single OS viewport supplies all `sv*`, `lv*` and `dv*`
  aliases; there is no separate mobile browser chrome viewport. Math operator
  whitespace is preserved while normalizing other component-value grammars.
  These integrations implement the length/percentage subset of
  [CSS Values section 10](https://www.w3.org/TR/css-values-4/#calc-func), not all
  Level 4 calculation constants or dimensional algebra.
- HTML encoding prescan preserves its exhausted-position sentinel when an
  attribute reaches EOF or the 1024-byte sniffing boundary, so it terminates
  instead of restarting at byte zero.
- Logical padding/margin/inset block/inline sides map to the engine's current
  horizontal-tb, LTR axes. They share physical cascade keys, including pending
  two-value variable shorthands, so declaration order and importance survive
  substitution. Other writing modes and logical borders are not implemented.
  Variable expansion follows each active dependency path, permits sibling reuse,
  and limits expansion to 64 levels and 8192 work items. See
  [logical box properties](https://www.w3.org/TR/css-logical-1/#box) and
  [variables in shorthands](https://www.w3.org/TR/css-variables-1/#variables-in-shorthands).
- Gradient preparation retains bounded original stops and repeat metadata;
  explicit zero positions, missing stops, monotonic fixup and midpoint hints
  survive preparation. Repeating gradients are sampled without expanding a
  potentially zero or tiny period into an unbounded list. Zero/subpixel periods
  use the premultiplied average described by
  [CSS Images repeating gradients](https://www.w3.org/TR/css-images-3/#repeating-gradients).
  Linear/radial layers propagate their interpolation metadata to the container.
  The native browser compiles background geometry with a local private-math
  adapter; the shared XAPI math ABI is unchanged.

First-party page execution and DOM bindings live in
`user/browser/browser_js.cpp` and `browser_js_bootstrap.h`. They do not expose
kernel pointers or OS modules to JavaScript.
