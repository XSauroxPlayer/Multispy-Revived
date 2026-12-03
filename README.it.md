# Multispy Revived

*[Read in English](README.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![Il menu dei detective, a schermo intero a 1920x1440](docs/screenshot.png)

**Multispy** (1998), il gioco su CD-ROM promozionale della Fiat Multipla: un'avventura in Macromedia Director 6
con sei detective parodia, su Windows 10 e 11. Sul Windows di oggi si ferma all'avvio con
*Problem opening "...\Temp". -34*, chiede di installare QuickTime 2 per i filmati e si gioca in un riquadro
640x480 in mezzo a uno schermo nero. Questo progetto risolve tutto con una DLL accanto ai file originali.

I file originali non sono modificati. La correzione è una DLL, un piccolo programma di avvio e due file di
impostazioni.

## Giocare

1. Scarica `Multispy-Revived.zip` dalla pagina [Releases](../../releases) ed estrailo.
2. Avvia `Multispy\Multispy.exe`.

Non serve installare nulla (neanche QuickTime), montare immagini o avere il CD. Il gioco va in una finestra senza
bordi a schermo intero, scalato al monitor con le proporzioni 4:3 originali e i pixel netti; Alt+Invio passa a una
finestra e viceversa. La lingua (italiano, inglese, francese, tedesco, spagnolo) si sceglie nel gioco, con le
bandiere all'inizio; le pagine dell'introduzione aspettano un clic.

## Cosa corregge

- **L'avvio.** Il gioco calcola lo spazio libero su disco in un numero a 32 bit, che con i dischi di oggi trabocca
  e risulta "disco pieno" (errore Mac -34). `msvfw32.dll` dichiara al massimo 1 GB, e i file temporanei del gioco
  vanno nella cartella del gioco.
- **QuickTime senza installarlo.** `tools\build.py` estrae il runtime di QuickTime 2.1.1 dall'installatore sul disco
  in `DATA\`, accanto al gioco: i filmati partono, in Windows non si installa nulla, e anche il `QTW.INI` di
  QuickTime resta in `DATA\`.
- **Alte risoluzioni.** Il gioco vede uno schermo 640x480; la sua immagine viene disegnata in memoria e mostrata con
  Direct3D 11, scalata con un filtro bilineare nitido (GDI come riserva). Il mouse viene riportato a 640x480.
- **Suono in ritardo sulle immagini.** Il mixer di Director teneva 0,75 s di suono in coda; `DATA\SPY32.INI`, letto
  dal gioco stesso, lo porta a 0,19 s.
- **CPU.** Il gioco aspetta interrogando senza sosta, un intero core del processore al 100%; una pausa di 1 ms ogni
  tanto lo porta da 60 s a 9 s di CPU al minuto.
- **Il programma di avvio.** Il `multispy.exe` del disco è un programma a 16 bit che Windows a 64 bit non esegue;
  `Multispy.exe` avvia il gioco dalla sua cartella.

## Impostazioni

`multispy.ini`, accanto al gioco:

| Sezione | Chiave | Valori (predefinito per primo) | Effetto |
| --- | --- | --- | --- |
| `[display]` | `mode` | `fullscreen`, `window` | fullscreen è una finestra senza bordi grande come il monitor |
| `[display]` | `filter` | `sharp`, `smooth`, `nearest` | scalatura: pixel netti e uniformi, bilineare, o semplice ripetizione dei pixel |
| `[display]` | `integer_scale` | `0`, `1` | solo multipli interi (bordi neri) |
| `[display]` | `renderer` | `gpu`, `gdi` | Direct3D 11, oppure GDI se la scheda video dà problemi |
| `[mouse]` | `capture` | `1`, `0` | a schermo intero tiene il cursore dentro l'immagine finché il gioco è in primo piano |
| `[performance]` | `idle_sleep` | `1`, `0` | pausa di 1 ms ogni tanto mentre il gioco aspetta |
| `[debug]` | `log` | `1`, `0`, `2`, `3` | `multispy_log.txt`: 0 niente, 1 avvio e problemi, 2 tutto, 3 anche ogni file aperto |

## Compilare

Servono Python 3, 7-Zip e Visual Studio 2022 con C++. L'immagine del disco non è in questo repository: metti
`Multispy.iso` nella cartella del repository, oppure passane il percorso.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Iso Multispy.iso]
```

Esegue `build.bat` (la DLL e il programma di avvio), `tools\build.py` (la cartella del gioco, letta direttamente
dall'immagine del CD: niente montaggio, niente installatore), poi scrive `dist\Multispy\` e
`dist\Multispy-Revived.zip`. `python tools/build.py` da solo crea la cartella di prova `game\`; i file già presenti
che non sono sul disco (impostazioni, log) vengono conservati.

| Percorso | Contenuto |
| --- | --- |
| `wrapper\src\` | i sorgenti di `msvfw32.dll` (C): `main.c` avvio e hook, `hooks.c` spazio su disco, cartella temporanea, file ini, `present.c` lo schermo virtuale 640x480 e la presentazione Direct3D 11 / GDI, `audio.c` diagnostica del suono, `forward.c` le funzioni inoltrate alla DLL di sistema |
| `wrapper\multispy.ini`, `wrapper\SPY32.INI` | le impostazioni predefinite: le nostre e quelle del suono del gioco |
| `launcher\` | `Multispy.exe`, avvia `DATA\spy32.exe` |
| `tools\` | `build.py`, `make_dist.ps1`, `run_test.ps1` (prove automatiche), `gen_forward.py`, script di esportazione `ghidra\` |
| `NOTES.md` | come funzionano il gioco e il port, e le scoperte dietro ogni correzione (in inglese) |

## Prove

`tools\run_test.ps1` avvia il gioco, clicca e preme tasti ai secondi indicati (clic nelle coordinate 640x480 del
gioco), fa screenshot, lo chiude e stampa il log e il tempo di CPU:

```
pwsh -File tools/run_test.ps1 -Seconds 60 -Shots "50" -Clicks "6:396,221 16:320,240 26:320,240" -Keys "40:altenter" -Front
```

Non parte se `spy32.exe` è già in esecuzione. Variabili d'ambiente lette da `msvfw32.dll`:

| Variabile | Effetto |
| --- | --- |
| `MSW_LOG_LEVEL=n` | livello del log, sostituisce `[debug] log` |
| `MSW_LOG=percorso` | file di log al posto di `multispy_log.txt` |
| `MSW_SHOTS=n` | salva l'immagine mostrata ogni n secondi in `shots\` (BMP a 32 bit) |

## Licenza

Il codice di questo repository è sotto [licenza MIT](LICENSE). Multispy e i suoi dati appartengono ai rispettivi
titolari dei diritti.

## Supporto

Questo progetto è gratuito. Se ti è utile, puoi [offrirmi un caffè su Ko-fi](https://ko-fi.com/xsauroxplayer).
