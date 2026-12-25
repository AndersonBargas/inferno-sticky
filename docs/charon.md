# Charon, the web browser

Charon is Inferno's own browser (`appl/charon`, about 23,000 lines of
Limbo). Until December 2026 it was not in the Sticky's root FS at all, and
the upstream code could only do HTTPS with SSL 3.0, which no web server
accepts any more. This round puts it in the image and gives it a modern
transport, HTML5 tolerance and a small CSS engine modelled on
[Dillo](https://dillo-browser.org/) (a browser without JavaScript).

It is an app: install it from Virgil (Apps → Get apps → Charon), then
open it from the toolbar menu (**apps ▸ Charon**) or from a shell in `wm`:

```
; app charon https://example.org/
; app charon -httpproxy http://proxy:3128 -noproxy intranet https://example.org/
```

## What changed

| | before | now |
|---|---|---|
| HTTPS | SSL 3.0 (`/dis/lib/crypt/ssl3.dis`, not even in the image) | TLS 1.3 through `cftls`, the client cftunnel uses (`appl/cmd/cftunnel/cftls.b`) |
| certificates | none checked | the chain must end at one of the 113 roots in `/lib/tls/ca.pem` (Mozilla's list, from certifi 2026.11.20); the name is checked against the subjectAltName |
| HTTPS through a proxy | not possible (`httpproxy` was only used for http) | `CONNECT` tunnel, then TLS end to end |
| response bodies | `Content-Encoding` forced a "save as" dialog; `Transfer-Encoding: chunked` was shown raw | gzip and deflate are inflated, chunked is decoded (`Accept-Encoding: gzip, deflate` is sent) |
| JavaScript | on by default | off by default (`doscripts=1` turns it on; the engine is not in the image) |
| User-Agent | `Mozilla/4.08 (Charon; Inferno)` | `Mozilla/5.0 (Inferno) Charon/2.0` |
| in the image | no | not any more: an app from Virgil's catalog (`apps/charon/app`: `charon.dis`, `charon/`, `convcs`, `cfg`, `dialog`, `strinttab`); the plain files stay in the image: fonts in `/fonts/charon` (on the lucidasans subfonts already there), the charset tables in `/lib/convcs`, the start page in `/services/webget` |

The TLS client is TLS 1.3 only, with `TLS_CHACHA20_POLY1305_SHA256` or
`TLS_AES_128_GCM_SHA256` (the suite every TLS 1.3 server must offer) over
X25519 or P-256 ([`tls.md`](tls.md)); servers that only speak TLS 1.2 fail
with a handshake alert. The cryptography is in the kernel's `Keyring`
(ChaCha20-Poly1305, AES-GCM, X25519, ECDSA P-256/P-384) and `IPints` (RSA).

## How the body decoding works

`http.b` reads headers as before. When the response is chunked or
gzip/deflate encoded, `decodebody` starts a process that reads the raw
body (what was already read with the header, then the connection),
removes the chunk framing, inflates it with `/dis/lib/inflate.dis` and
writes the result into a pipe. The connection's fd becomes the read end
of that pipe, so `getdata` and the rest of Charon read the document bytes
as if they had come straight from the server. The length becomes unknown
(read to the end), and the connection is not reused.

## Tested

In QEMU (`make image QEMUETH=1`, slirp network):

* a local Python server, TLS 1.3 only, with an RSA leaf signed by an ECDSA
  P-256 CA, sending the page chunked and gzipped and a GIF chunked:
  rendered, image included ([screenshot](img/charon-https-local.png));
* `https://pypi.org/` through an HTTP proxy with `CONNECT`, gzip body
  ([screenshot](img/charon-pypi.png));
* a page with `<style>`, two `<link>` sheets (one `media=print`, not
  fetched), `@import`, `@media`, `hidden`, `svg`, `template` and HTML5
  elements ([1](img/charon-css-test.png), [2](img/charon-css-test2.png));
* `https://nodejs.org/en` and `https://pypi.org/` with their style sheets
  ([nodejs](img/charon-nodejs.png), [pypi](img/charon-pypi-css.png)).

Still to do on the device: the time of a handshake (RSA verification at
160 MHz) and of the first load of the roots.

## A new size

A maximised window changes its height, and only that, whenever the on-screen
keyboard opens or closes. The lines stay where they are, so `Ereshape` in
`charon.b` only gives the page a new view and new scrollbars
(`Frame.newheight`): nothing is fetched or laid out again, and a form keeps
what was typed in it. This holds while a page is on its way too.

Another width lays the page out again, from the server: `Ereshape` goes to the
current entry of the history. A page enters the history only once its header
is here, so while one is on its way (`fetching`) the new size leaves the fetch
alone, and the layout uses it when the document comes.

The address field belongs to whoever types in it. A page that comes, or fails,
writes its address there only if the field still holds what Charon last put or
took there (`urlwas` in `gui.b`). Following a link, back and next give the
field back to Charon.

A page that cannot be had (no such name, connection refused, a TLS error, not
enough memory) shows its address and the reason in the window, not only on
the status line, which the keyboard covers when the window is not maximised.

## Pages too large for the memory

The front page of a portal (www.uol.com.br: 706 KB of HTML for 14 KB of text,
171 pictures, 426 links) takes more than the Sticky has left. What Charon does,
in this order:

- Pictures it has no decoder for are not asked for when the name tells (WebP,
  AVIF, SVG), and let go of at the header when only the type does. On that
  page they are 163 of the 171. New pictures wait for no one: with less than
  800 KB left (`2*Pagemem`) they are left out.
- The page is read through a window (`mkroom` in `chutils.b`) that waits for
  the layout before it grows, and shrinks again after a large token.
- With less than 400 KB left (`Pagemem`, `memleft` in `chutils.b`), after a
  second for the garbage collector, the pictures still on their way are
  dropped and no more are asked for (`dropimages` in `layout.b`): text first.
- A menu (`<nav>`) that comes after the first 100 KB of a page is left out
  while the page is read, before it costs any memory, and the page says so:
  "[Large page: its menus are left out]". That is `Bigpage` in `build.b`. The
  links in the menus are lost, the rest of the page is not. A list (`<ul>`)
  counts as a menu when the first heading of the page follows within 400
  tokens; without one it is shown, since it may be all the page has. On such
  a page a picture that will not come takes no room, and one that was a link
  is lost. All this puts the first headline of www.uol.com.br on the first
  screen. The menus need the element stack, so it is off with `-css 0`.
- Then the style sheets go (`dropsheet` in `build.b`): what is open keeps its
  looks, the rest is shown plain. A sheet that does not fit, or leaves less
  than 800 KB, is dropped as soon as it is read.
- If that is not enough, the page ends there: what came stays, the
  last line is "[The rest of this page did not fit in the memory]" and the
  status line says so too. An allocation that fails in the middle does the
  same (`cutshort` in `layout.b`). Only a page of which nothing could be
  shown yet gives the "too large" error.

A server may close a connection it promised to keep. Over TLS the next request
then fails on the write; it is sent again on a new connection, except for a
form (`runnetconn`). Before, the page stayed at "Fetching" for ever.

Stopping a page could also hang every later name lookup until a restart:
`ndb/cs` and `ndb/dns` killed the lookups of a client that went away, and one
killed while it read the database kept its lock. They now run to their end.

Style sheets are parsed from their bytes, one rule at a time (`css.b`). As one
string, the 304 KB sheet of www.dragonflydigest.com took over 1 MB, since a few
characters past Latin-1 make a string take four bytes for each. At most 256 KB
of CSS and 3000 rules are kept for a page, 500 of them with nothing but a
color: 4200 of the 5600 in that sheet only give icons theirs.

## Small screen, few glyphs

- A picture is shrunk to the width of the window and to two thirds of its
  height (`maximage` in `layout.b`), unless it is an image map. One that does
  not come, or was not asked for, takes no room.
- Text for screen readers only ("Skip to content"), which style sheets clip
  to nothing (`clip`, `clip-path`), is not shown.
- `/fonts/charon` has the Latin letters and no more. Typographic quotes,
  dashes, dots and a few signs are replaced by what it has (`plain` in
  `build.b`).

## HTML5

The lexer knows the HTML5 elements (`lex.m`): `article`, `aside`,
`header`, `footer`, `main`, `nav`, `section`, `figure`, `figcaption`,
`details`, `summary` start a new block; `mark`, `time`, `picture`,
`source` show their content; `audio`, `video`, `canvas` show their
fallback text. `svg` and `template` are taken as raw text up to their
end tag and not shown (before, the text inside an SVG ended up on the
page). Unknown elements (custom elements like `<my-widget>`) now have end
tags too, so CSS can style them. `<meta charset=...>` sets the charset,
and the `hidden` attribute hides the element. JavaScript is off, so
`<noscript>` content is shown.

What is not there: the HTML5 tree-construction algorithm. Charon builds
its layout while it reads the tokens (there is no DOM), so misnested
markup is repaired the old way, by the builder's stacks.

## CSS

`appl/charon/css.b` parses `<style>`, `style="..."` and
`<link rel=stylesheet>` (with `@import`, up to 8 sheets and 256 KB of CSS
per page) and keeps the rules indexed by the rightmost compound selector,
so a rule is only tried on elements with its id, class or tag.
`build.b` keeps a stack of the open elements; at each start tag the
winning declarations are applied to the builder's state, and the end tag
puts the state back as it was.

| | supported |
|---|---|
| selectors | type, `*`, `#id`, `.class`, descendant, child (`>`), `:link`, `:visited`, `:root`; anything else (attributes, `+`, `~`, `:hover`, `::before`, `:not()`) never matches |
| cascade | specificity, source order, `!important`, inline style |
| at-rules | `@media` (screen, `min-width`/`max-width` against the window, orientation, `prefers-color-scheme: light`), `@supports` and `@layer` entered, `@import` fetched |
| properties | `display: none`, `visibility: hidden`, `color`, `background-color` (body only), `font-weight`, `font-style`, `font-family` (monospace), `font-size` (mapped to Charon's five sizes), `text-align`, `text-decoration`, `white-space`, the `font` and `background` shorthands |

Two choices made for the glass:

* The window is about 400 pixels wide, so `@media (max-width: ...)`
  rules for phones apply, as on a phone.
* Element backgrounds are not drawn. A text color is only used when it
  reads on the page background (contrast ratio 3:1 or more); otherwise
  white text meant for a dark banner would disappear.

`css=0` in the config (or `-css 0`) turns CSS off, `css=1` keeps only
`<style>` and `style=`. `-dbg c` prints the element stack and the
declarations that won.

## Next steps

Margins and padding (Charon's items have no box model yet), `float`,
`display: flex` read as a line of blocks, and the background of boxes
on the 4 grey levels of the panel.
