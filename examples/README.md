# Example settings

`asterism setup` writes the settings you need. These files are for when you
want something different: copy one into `~/asterism/` under the name shown.

| File | Save as | What it is |
|---|---|---|
| `base.xcdn`, `standard.xcdn`, `plus.xcdn` | `config.xcdn` | the three model sizes |
| `chatgpt.xcdn` | `config.xcdn` | ChatGPT writes the answers, a local model does the rest |
| `lmstudio.xcdn` | `config.xcdn` | use a model server (LM Studio, llama-server) instead of model files |
| `embedded.xcdn` | `config.xcdn` | local model files, set up for programming work |
| `inferenz.xcdn` | `config.xcdn` | inferenZ answers and uses the tools; no classifier in front of it |
| `inferenz-only.xcdn` | `config.xcdn` | inferenZ handles every text role, with no auxiliary GGUFs or embedding model |
| `serve.xcdn` | `serve.xcdn` | every Telegram setting |
| `astools.xcdn` | `astools.xcdn` | which tools run and what they may touch |
| `asper.xcdn` | `asper.xcdn` | memory settings |

After changing a file, run `asterism stop` and `asterism start`.

## Avviare asterism con il solo inferenZ su Windows

Questi comandi PowerShell partono dalla cartella del repository `asterism`,
con `inferenZ` nella cartella accanto. Servono Git, CMake, Visual Studio
2026 con gli strumenti C++ x64 e una build Windows di inferenZ con le DLL
LLVM-MinGW disponibili sul `PATH`. Il server usa il modello già convertito
in `..\inferenZ\models\qwen3.8-flash-next-q4q8.inz.gguf`.

### Preparazione iniziale

Compila asterism e i suoi pacchetti strumenti. Il provider HTTP usa WinHTTP.

```powershell
git submodule update --init
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DASTERISM_WITH_LLAMA=OFF -DASTERISM_BUILD_TESTS=OFF -DASLINK_TRANSPORT=winhttp
cmake --build build --config Release --parallel 4
```

Crea la cartella dati dedicata al primo avvio. Il profilo assegna a inferenZ
tutti i ruoli testuali e disabilita la cache semantica. Le conversazioni e
le impostazioni della chat vengono salvate in questa cartella.

```powershell
$rootInz = Join-Path $env:USERPROFILE 'asterism-inferenz'
New-Item -ItemType Directory -Path $rootInz -ErrorAction Stop | Out-Null
Copy-Item .\examples\inferenz-only.xcdn (Join-Path $rootInz 'config.xcdn')
Copy-Item .\examples\astools.xcdn $rootInz
Copy-Item .\build\packages (Join-Path $rootInz 'tools') -Recurse
.\build\bin\Release\asterism.exe doctor --root $rootInz
```

Il profilo locale imposta `sandbox.executable_paths` a `"inherit"`.
Avvia asterism dalla PowerShell in cui hai selezionato la toolchain.
I tool ricevono il suo `PATH`, nello stesso ordine. Dopo una modifica a
`$env:PATH`, riapri asterism da quella PowerShell.
Per compilare un sorgente relativo come `pong.c`, passa a `proc.run`
anche `cwd` con il percorso della cartella del progetto.

Alla riapertura di una sessione, asterism conserva nel prompt le domande
e le risposte. Per le sequenze di chiamate e risultati storici da almeno
8 KiB usa un indice quando è disponibile la memoria asper. Il modello può
leggere i dettagli con `asterism_open`. Asterism salva insieme alla
conversazione il confine tra risultati indicizzati e risultati in chiaro.
Alla riapertura ricostruisce così lo stesso prefisso. InferenZ riusa la
parte per cui ha ancora uno stato compatibile in memoria o su disco.

### Avvii successivi

1. Controlla il modello e la finestra effettiva del server. Se leggi
   `qwen3.8-flash-next` e `262144`, passa direttamente al punto 3.

   ```powershell
   Invoke-RestMethod 'http://127.0.0.1:8080/v1/diag' -TimeoutSec 5 | Select-Object model,ctx
   ```

2. Se il server è spento, avvialo in un terminale dedicato. Se è già
   attivo con un contesto inferiore, attendi la fine delle richieste,
   fermalo con `Ctrl+C` nel suo terminale e riavvialo con questo comando.
   Attendi il messaggio `serving on` e ripeti il controllo del punto 1.

   ```powershell
   cd ..\inferenZ
   .\build\inz.exe serve --host 127.0.0.1 --port 8080 --ctx 262144 --effort none
   ```

3. Dalla cartella `asterism` apri la chat. Se hai appena avviato il server
   al punto 2, usa un secondo terminale. Puoi provare con
   «Quanto fa sette per otto?».

   Per aggiornare un profilo esistente, imposta anche `ctx: 262144` nella
   voce `inz` di `~/asterism-inferenz/config.xcdn` e riapri la chat.

   ```powershell
   .\build\bin\Release\asterism.exe --root "$env:USERPROFILE\asterism-inferenz"
   ```

4. Per uscire dalla chat premi `Ctrl+C` quando è inattiva. Per fermare anche
   il server e liberare la memoria, premi `Ctrl+C` nel terminale di inferenZ.
