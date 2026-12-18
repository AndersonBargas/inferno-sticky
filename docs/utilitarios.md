# Utilitários no rootfs

Além do básico (sh, ls, cat, echo, rm, mkdir, wc, ps, ns, bind, mount...), o
rootfs traz os utilitários do Inferno que rodam no Sticky sem módulo novo no
kernel. A lista de fontes está em `scripts/build-dis.sh`.

| grupo | comandos |
|---|---|
| texto | grep, sed, tail, sort, uniq, tr, diff, cmp, comm, xd, strings, fmt, freq, look, p, tsort, tokenize, unicode, bytes |
| arquivos | cd, pwd, cp, mv, du, touch, chmod, basename, cleanname, tee, mc, dd, newer, ftest, fcp |
| arquivamento | gzip, gunzip, puttar, gettar, lstar, tarfs, uuencode, uudecode |
| hashes e senhas | md5sum, sha1sum, sum, randpass, crypt |
| processos | kill, sleep, pause, time, xargs, read, env, runas, test |
| rede e 9P | webgrab (só http), dial, import, telnet, whois, styxchat, memfs, mntgen, ramfile, logfile |
| sh | `load std` (if, for, and, or...), `load expr`, `load string` |
| outros | cal, zeros |
| do InferNode | cut, edit, getline, esort, pipefile, localcron (cron), newuser, history |
| ponto flutuante | awk e seq (do InferNode), calc, units, fc, iostats ([float.md](float.md)) |

Sem `head` no Inferno: use `sed 10q`.

Os comandos do InferNode (github.com/infernode-os/infernode, licença MIT) vêm como
fonte Limbo, compilados pelo nosso limbo de 32 bits. O `history` lê um dump em
`/n/dump`, que o Sticky ainda não tem.

## O que ficou de fora e por quê

- **tcs:** precisa das tabelas de conversão em `/lib/convcs`.
- **chmod / gettar:** os comandos funcionam, mas o /tmp e o /data do Sticky
  não aceitam mudar permissão (wstat), então respondem `permission denied`.

## Espaço

O `mkroot.py` recebe o tamanho da partição `rootfs0` (`--max`, lido do
partitions.csv da placa) e falha se o rootfs.img não couber. A esp32s3-devkitc
tem 1,5 MB e não tem tela, então deixa de fora o wm, o acme, as fontes e os
ícones (`ROOTEXCLUDE` no Makefile dela): fica com ~1,2 MB. O Sticky usa ~1,68
MB dos 4 MB.
