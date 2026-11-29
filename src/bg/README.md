# pipensx-bg (MVP)

Sysmodule de download/instalação em segundo plano para o pipensx. Ele baixa
**um** pacote NSP/NSZ por job e instala pelo NCM, sem abrir o app.

## Instalação no SD

Copie as duas pastas para a raiz do SD:

```
atmosphere/contents/00FF0000504E5347/exefs.nsp
atmosphere/contents/00FF0000504E5347/toolbox.json
switch/pipensx-bg/cacert.pem
switch/pipensx-bg/job.txt.example
switch/pipensx-bg/README.md
```

Nada de `boot2.flag` nesta versão: o sysmodule não inicia sozinho. Depois de
reiniciar, ligue **pipensx-bg** no `ovlSysmodules` do Ultrahand. Se ele já
estiver ligado, desligue e ligue de novo para reiniciar o processo.

## Job

Copie `job.txt.example` para `job.txt`, edite e salve. Exemplo com link de
hoster (1fichier, MediaFire, Mega) usando a chave do Real-Debrid que já está
no `switch/pipensx/settings.json`:

```
link=https://1fichier.com/?xxxxxxxx
name=Game.nsp
storage=sd
keep=1
```

Ou um link direto:

```
url=https://link-direto/game.nsp
name=Game.nsp
```

O daemon lê o arquivo em até ~3 s, baixa para
`switch/pipensx-bg/downloads/` e instala. Ao terminar, apaga o `job.txt` e
escreve um toast no Ultrahand (`config/ultrahand/notifications/`).

Se falhar, o job vira `job.failed` e o erro fica em `status.txt` e
`daemon.log`. Para tentar de novo, copie `job.failed` de volta para `job.txt`
(um `.part` existente é retomado quando o servidor aceita Range).

## Status e log

- `switch/pipensx-bg/status.txt` — estado, bytes, velocidade, erro
- `switch/pipensx-bg/daemon.log` — log detalhado
- `switch/pipensx-bg/last-result.txt` — resultado do último job

## Limites desta versão

- Um arquivo por job (sem base + update + DLC automáticos).
- Sem magnet/torrent: use um link de hoster (1fichier, MediaFire, Mega) ou um link direto.
- Instala no SD por padrão; `storage=nand` existe mas não é recomendado.
- O pacote fica no SD durante o download e a instalação (espaço duplo).
- Sem download durante o sono; o console precisa estar acordado.
