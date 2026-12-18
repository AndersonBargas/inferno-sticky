# Charon, the web browser

Charon is Inferno's own browser (`appl/charon`, about 23,000 lines of
Limbo). Until December 2026 it was not in the Sticky's root FS at all, and
the upstream code could only do HTTPS with SSL 3.0, which no web server
accepts any more. This round puts it in the image and gives it a modern
transport; the HTML and CSS engine is still the upstream one.

Open it from the toolbar menu (**charon**) or from a shell in `wm`:

```
; charon https://example.org/
; charon -httpproxy http://proxy:3128 -noproxy intranet https://example.org/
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
| in the image | no | `/dis/charon.dis`, `/dis/charon/`, fonts in `/fonts/charon` (on the lucidasans subfonts already there), `convcs` for the charsets, the start page in `/services/webget` |

The TLS client is TLS 1.3 only, with `TLS_AES_128_GCM_SHA256` (the suite
every TLS 1.3 server must offer) over P-256 or X25519; servers that only
speak TLS 1.2 fail with a handshake alert. The cryptography is in the
kernel's `Keyring` (AES-GCM, X25519, ECDSA P-256/P-384) and `IPints` (RSA).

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
  ([screenshot](img/charon-pypi.png)).

Still to do on the device: the time of a handshake (RSA verification at
160 MHz) and of the first load of the roots.

## Next steps

Following [Dillo](https://dillo-browser.org/) as the model (a small browser
without JavaScript): a tolerant HTML5 parser, basic CSS (colours, fonts,
margins, `display`), and a layout that fits the 800x480 glass.
