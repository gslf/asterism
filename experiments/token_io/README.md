# Asterism e il costo delle letture dei pesi

Tre prototipi CPU per Qwen3.8-Flash-Next Q4Q8, sviluppati sulla revisione `c6834f1`. I [risultati](RISULTATI.md) includono tempi di generazione e parità numerica con MTP a una proposta.

## Esecuzione

Servono Linux x86-64, le dipendenze CPU del progetto, GNU Make, patch, Python 3 e libzstd con gli header. Il modello deve già esistere in `models/`. Dalla radice del repository eseguire

```sh
make -C experiments/token_io test
experiments/token_io/run.sh
```

Il comando stampa la directory di lavoro in `build/token_io/run.XXXXXXXX`. Il file `log` contiene avanzamento, dimensioni compresse e tempi di preparazione. Per generare il riepilogo, passare al comando seguente il percorso del file JSONL della nuova esecuzione. Qui si usa la copia dei dati pubblicata insieme all'esperimento.

```sh
python3 experiments/token_io/report.py experiments/token_io/results.jsonl
```

La compilazione applica [overlay.patch](overlay.patch) solo a copie dei sorgenti dentro `build/token_io/`. Tutti i file che dipendono dalla struttura interna del motore sono compilati con gli stessi header sperimentali. Il programma principale, i pesi originali e i punteggi personali restano invariati. Ogni esecuzione usa una copia privata dei punteggi, se presenti, e disabilita gli stati su disco. Il banco di prova è monoprocesso, per un solo modello e solo testo.

## Cosa cambia tra le prove

- **Base** usa la configurazione di generazione abituale della CPU con MTP e una proposta per passo. Le varianti si attivano una per volta nello stesso eseguibile.
- **A** usa [adaptive.c](adaptive.c) e il verificatore del motore. Confronta gli ultimi token con i 4.096 precedenti, fino a 48 token per corrispondenza. Propone sequenze di 3 o 7 token, fino a 16 per corrispondenze lunghe nel prompt. Tratta gli schemi con cifre singole crescenti come un caso speciale, con limite di 7. Quando manca una corrispondenza usa MTP con 1–3 proposte in base al tasso di accettazione. Una proposta copiata ha probabilità 1 per l'ID scelto. Il modello principale verifica ogni posizione e il meccanismo esistente ripristina lo stato dopo uno scarto. Le sequenze lunghe usano i kernel del decode anche oltre 11 posizioni. Il percorso GEMM del prompt avrebbe cambiato la quantizzazione. I kernel vettoriali possono rileggere i pesi a gruppi di otto posizioni. Un passo di verifica non equivale necessariamente a una singola lettura fisica.
- **B** comprime con Zstandard livello 1 le proiezioni Q8G dei 48 blocchi DeltaNet e QSA del modello principale. [packed.c](packed.c) verifica a ogni avvio tutti i blocchi byte per byte. Durante la generazione ogni thread decomprime 16 o 32 righe nel proprio buffer prima del prodotto scalare. Le scale rimangono inalterate. Gli esperti, il mixer, MTP e il prompt seguono il percorso originale. La prova misura il costo della decompressione durante l'inferenza. Non implementa un codec SIMD dedicato.
- **C** usa [cache.inc](cache.inc) per memorizzare le proiezioni QKV, Z, A/B e i coefficienti di iniezione del primo livello. Riutilizza i risultati prima della convoluzione e ricalcola soltanto le posizioni mancanti. La tabella ad accesso diretto ha 1.024 voci con controllo dell'ID, circa 64,4 MiB più i buffer temporanei. Inizia vuota per ogni richiesta ed è attiva nella verifica. Il prompt può usare un'aritmetica diversa e resta escluso dalla cache. Nei gruppi misti il mixer usa lo stesso spazio di lavoro di QKV, quindi le voci presenti sono ripristinate dopo il calcolo di quelle mancanti e prima delle eventuali espulsioni.

## Protocollo

[bench.c](bench.c) contiene i quattro prompt in italiano. Ogni richiesta usa temperatura zero, ragionamento disattivato, contesto massimo 2.048, massimo 48 token, cache dei prefissi disattivata e riserva RAM di 22 GiB. La riserva lascia spazio alla seconda rappresentazione dei pesi e alle copie dello stato ricorrente. Per isolare i tempi si mantengono in memoria sia i pesi originali sia quelli compressi e tutte le varianti hanno la stessa capacità per gli stati speculativi. Il processo di confronto consuma quindi più RAM del motore standard. Le 13 copie aggiuntive disponibili per A possono occupare circa 1,5 GB quando vengono utilizzate.

Per ogni prompt un passaggio base registra in RAM l'intero vettore di 248.320 punteggi prima del campionamento per ciascuna posizione. Segue un passaggio preliminare di A per riscaldare anche i percorsi speculativi. Il giro 0 è escluso dai tempi. Si effettuano poi due giri per prompt con ordine ruotato tra i prompt e invertito tra i giri. La cache degli esperti rimane condivisa e calda. Stato della sequenza, checkpoint, statistiche e cache di C sono azzerati prima di ogni richiesta.

La velocità è il numero totale dei token emessi diviso per la somma dei tempi di generazione, come in `asterism bench`. Il tempo al primo token parte a motore pronto e comprende il prompt. Il controllo dei punteggi è incluso nei tempi per tutte le varianti. I dati grezzi salvano gli ID emessi, il numero di vettori differenti al confronto byte per byte e la massima differenza assoluta. Una differenza dopo una divergenza dei testi può dipendere dal diverso contesto. I contatori di byte del motore non tengono conto della compressione o delle proiezioni evitate, perciò non sono usati come misure fisiche della RAM.

I test veloci in [test.c](test.c) simulano sequenze sovrapposte, cifre, confini speciali, collisioni nella tabella e riuso dello spazio temporaneo. Per il confronto numerico effettivo servono il modello e il benchmark completo.

## Controllo con risposte complete

Per verificare anche la correttezza rispetto a un risultato atteso, il secondo gruppo di prompt in [bench.c](bench.c) richiede un calcolo, un ordinamento con duplicati e numeri negativi, un'estrazione in JSON e una trascrizione letterale. Si esegue separatamente dalla prova di velocità.

```sh
experiments/token_io/run.sh --quality
python3 experiments/token_io/quality.py experiments/token_io/quality.jsonl
```

Per una nuova esecuzione sostituire l'ultimo percorso con il file `results.jsonl` nella directory stampata da `run.sh --quality`. [quality.py](quality.py) verifica l'arresto spontaneo entro il limite, il testo o i valori JSON attesi e l'identità delle sequenze di token. Per il testo si trascurano solo gli spazi esterni. Per JSON si ignorano la formattazione e l'ordine delle chiavi. Nei casi brevi il conteggio dei vettori può includere la decisione di arresto e una posizione successiva già valutata dal verificatore. Queste prove sono funzionali, hanno una sola esecuzione per caso e non entrano nella media di velocità.
