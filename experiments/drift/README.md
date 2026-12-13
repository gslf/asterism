# Asterism · Quanto cambia un token nei 48 livelli?

**Conclusione operativa.** Terrei attivi tutti gli esperti e tutti i flussi. Il calcolo del token precedente offre pochissimo riuso esatto. La somiglianza tra livelli aiuta invece a prevedere quali pesi serviranno. La prossima prova che farei è dare priorità alle letture in base al livello e alla posizione in classifica, controllando quanto tempo la CPU rimane in attesa.

Esperimento locale su Asterism `c6834f1`, Qwen3.8-Flash-Next Q4Q8, CPU Intel Core Ultra 7 265U, 10 thread, AVX2 e AVX-VNNI. Le patch si applicano a copie sotto `build/drift/`. Il motore in `src/` rimane invariato.

## 1. Seguire il token

Ho separato due domande. Quanto cambia la rappresentazione passando da una parola alla successiva, più precisamente tra due token? E quanto cambia quel singolo token nel passaggio tra due livelli?

Il coseno misura se due vettori puntano nella stessa direzione. Vale 1 per due direzioni uguali, anche quando un vettore è il doppio dell'altro. Una somiglianza di 0,95 non autorizza a saltare il 95% del calcolo. Per il riuso esatto ho controllato direttamente i bit degli ingressi, delle uscite e dei blocchi quantizzati.

| Confronto | Coseno medio | Cosa indica |
|---|---:|---|
| Quattro flussi insieme, stesso token al livello precedente | 0,949 | La direzione rimane simile durante molti passaggi. I pesi di ogni livello sono comunque diversi. |
| Quattro flussi insieme, token precedente allo stesso livello | 0,683 | Il nuovo token modifica sensibilmente ciò che il modello trasporta. |
| Quattro flussi insieme, otto token prima | 0,562 | Allargando la distanza la somiglianza media scende. |
| Ingresso del blocco degli esperti, token precedente | 0,614 | Il dato da elaborare cambia. |
| Uscita dello stesso esperto quando ricompare, prima della ponderazione | 0,525 | Tornare a usare gli stessi pesi dà un risultato diverso. |
| Uscita combinata degli esperti, incluso quello condiviso | 0,383 | La combinazione finale cambia ancora di più. |

**Controllo sul testo ordinario.** Spiegazione di un database, racconto, problema di aritmetica e spiegazione in inglese danno 508 coppie. I due coseni sui flussi sono 0,951 tra livelli e 0,676 tra token. Gli esperti in comune sono 4,27 su 10. Gli altri due casi, Python e JSON ripetitivo, servono come confronto. I prompt sono in [measure.c](measure.c).

### Dove si potrebbe evitare del lavoro?

- **Moltiplicazioni.** Su 25.606.250 confronti tra blocchi di 64 codici int8 in ingresso alle matrici, nessun blocco è rimasto uguale, anche ignorando la scala. L'1,45% dei singoli codici coincide, in posizioni sparse. Un ingresso usato da più matrici viene contato per ciascuna matrice. Sono occasioni di riuso, non osservazioni indipendenti. Nessuna uguaglianza bit per bit tra interi vettori confrontati.
- **Scelta degli esperti.** I 512 punteggi grezzi del router hanno coseno 0,993 tra token. Piccoli spostamenti bastano a cambiare la classifica. Restano in media 3,80 esperti su 10, da 0,80 al livello 1 a 5,81 al 46. Lo stesso insieme completo ricorre 126 volte su 33.600.
- **Otto esperti anziché dieci.** Ho misurato la norma della somma dei contributi già ponderati del nono e decimo, divisa per la norma dell'uscita completa, senza rinormalizzare gli otto rimasti. La variazione media è 16,08%, la mediana 15,76%. Solo 38 casi su 33.600 sono sotto l'1%. La media passa dal 3,12% al livello 1 al 20,95% al 28. Questo test locale non misura la qualità del testo e non altera la generazione.
- **Quattro flussi residuali.** Ripetere quattro volte la loro media conserva in media il 35,89% dell'energia quadratica. Il resto descrive le differenze fra flussi. Questo limita la compressione mediante una semplice media. Rimane aperta la possibilità di una base diversa. I controlli delle porte di miscelazione usano una sigmoide diagnostica calcolata a parte.
- **DeltaNet.** Lo stato ricorrente cambia in media del 22,29% in norma relativa. Nessuna delle 1.209.600 transizioni delle singole teste da 128 × 128 float è identica bit per bit. La media del livello 45 è circa il 4,6%, quella del 27 circa il 47,6%.

## 2. Esperimento di velocità nel motore

Asterism usa già l'ingresso degli esperti del livello corrente per prevedere la classifica del successivo. Sulle sei tracce indovina il 63,5% delle voci. Tra quelle ancora assenti dalla cache, 4.426 su 17.741 vengono subito richieste, con una precisione del 62,9% per il primo posto e del 12,4% per il decimo. I candidati assenti includono letture potenzialmente già in corso. Una previsione inutilizzata nel livello immediatamente successivo potrebbe tornare utile più avanti.

Ho quindi provato a far partire in anticipo le letture solo per i primi cinque candidati durante la verifica MTP. I dieci esperti realmente selezionati vengono sempre calcolati insieme all'esperto condiviso. Ogni peso mancante resta disponibile su richiesta.

| Misura aggregata | Standard, 10 previsioni | 5 previsioni | Differenza |
|---|---:|---:|---:|
| Token/s, esclusa elaborazione del prompt | 9,713 | 9,458 | −2,63% |
| MB di esperti letti per token durante la verifica | 111,03 | 73,07 | −34,19% |
| Attesa degli esperti in verifica, ms/token | 7,52 | 8,25 | +9,78% |
| Token/s nella prima ripetizione | 10,61 | 9,57 | −9,84% |
| Token/s nella seconda ripetizione | 8,96 | 9,35 | +4,43% |

**Esito.** I 512 ID confrontati coincidono, con gli stessi conteggi di proposte e accettazioni. Le letture scendono in entrambe le ripetizioni, la velocità cambia segno. Due ripetizioni bastano per scartare l'ipotesi di un guadagno evidente in questa prova. Non consentono di stimare con precisione una regressione o di garantire equivalenza su ogni richiesta. La riduzione delle letture su SSD riguarda una parte del lavoro. Non equivale a ridurre dello stesso valore i pesi attraversati in RAM.

Quattro prompt diversi da quelli della diagnosi, spiegazione del cielo, dialogo, piano di lavoro e programma per CSV, da 64 token ciascuno. Due passaggi per variante, sequenza 10–5–5–10 con ordine dei prompt invertito nella seconda coppia. Ogni processo parte dalla stessa copia della lista di esperti frequenti, con cache da 32 GiB. La cache si evolve entro il processo. Temperatura di campionamento zero, MTP attivo. Frequenze della CPU e carico esterno non controllati. Velocità calcolata come token emessi divisi per la somma dei tempi di decodifica. Il contatore `PH_VERIFY/DG_PREFETCH` conta i byte delle letture di esperti completate durante i blocchi MoE, comprese le richieste effettive. Non misura tutto il traffico del dispositivo. L'attesa proviene da `PH_VERIFY/DG_EXPERT_WAIT`.

## 3. Una regola più selettiva

Tra i 47 livelli di destinazione la precisione della previsione è correlata alla somiglianza degli **ingressi del router** fra livelli (Pearson 0,879). La correlazione con la somiglianza dei quattro flussi completi è appena 0,135. Il dato vale per medie di livello, senza dimostrare un rapporto causale. Il vero ingresso del router successivo arriva troppo tardi per usarlo direttamente nella previsione corrente.

Ho quindi costruito una tabella con una stima per ciascuna coppia di livello e posizione in classifica. Per ogni prompt ho stimato le probabilità sugli altri cinque, con 20 osservazioni virtuali alla media di ciascuna posizione per regolarizzare i casi rari. Sugli stessi cinque ho scelto la soglia che approssimava il numero di candidati assenti dei primi cinque posti. Ho applicato la regola al prompt escluso e ripetuto a rotazione.

| Simulazione sulle tracce | Candidati assenti considerati | Richiesti subito | Precisione |
|---|---:|---:|---:|
| Tutte le dieci previsioni | 17.741 | 4.426 | 24,9% |
| Prime cinque | 4.801 | 1.996 | 41,6% |
| Livello e posizione | 4.880 | 2.259 | 46,3% |

La regola recupera il 13,2% di previsioni utili in più rispetto alle prime cinque con l'1,6% di candidati in più. Nei quattro testi ordinari passa da 1.106 a 1.294 previsioni utili. La simulazione mantiene la cache osservata, senza ricostruire gli effetti di espulsioni, ritardi o proposte MTP. Anche i prompt esclusi condividono la storia della cache. Il vantaggio è una stima esplorativa, non un guadagno di velocità misurato.

**Prossima prova consigliata.** Ordinare le richieste per probabilità storica e dare priorità a quelle dei livelli in cui si attende di più. Quando la coda SSD è libera si possono recuperare i candidati a bassa priorità. Confrontare con lo standard su testi nuovi, includendo contesti lunghi e più ripetizioni. Verificare ID, token/s, tempo di attesa e latenza dei token più lenti. Per la parte di calcolo, misurare quante dimensioni servono a rappresentare le differenze tra flussi e quale errore arriva ai punteggi finali prima di proporre una compressione.

## Riproduzione e dati

Dalla radice del repository, con il modello in `models/`, le dipendenze CPU del progetto e una lista di esperti già creata per il test A/B, eseguire i comandi seguenti. Ogni script stampa la propria directory di risultati. Sostituire i segnaposto con le directory stampate. Le due prove vanno eseguite separatamente.

```sh
make -C experiments/drift
experiments/drift/run.sh
python3 experiments/drift/analyze.py build/drift/run.XXXXXXXX build/drift/summary
python3 experiments/drift/policy.py build/drift/run.XXXXXXXX build/drift/summary
make -C experiments/drift prefetch
experiments/drift/compare.sh
python3 experiments/drift/check_ab.py build/drift/ab.XXXXXXXX/ab.csv
```

Per verificare il confronto salvato, eseguire `python3 experiments/drift/check_ab.py`. I dati grezzi locali della diagnosi sono anche in [raw.zip](../../build/drift/run.rTExDkm9/raw.zip), sotto la directory di compilazione non versionata. L'archivio contiene solo i quattro CSV di ingresso di analyze.py.

- [Medie per livello](data/layers.csv), [per compito](data/tasks.csv) e [per entrambi](data/task_layers.csv). La colonna `pairs` conta coppie per livello. Le colonne `rel` usano la norma della differenza divisa per la norma attuale.
- [Matrici per livello](data/matrices.csv) e [medie per operazione](data/stages.csv). Il numero 49 indica mixer finale e prima selezione della testa di uscita. Per gli esperti il confronto richiede lo stesso ID allo stesso livello del token precedente. `expert.gu` include l'attivazione, `expert.down` precede la ponderazione. `head.screen` riguarda il primo passaggio, prima del calcolo dei punteggi esatti sui candidati.
- [Previsioni](data/predictions.csv), [simulazione per prompt](data/replay.csv) e [misure A/B con ID](data/ab.csv).

Diagnosi con MTP disattivato, contesto 2.048, temperatura zero, cache esperti da 33,06 GiB in questa esecuzione. Sono stati osservati 706 token emessi, compreso l'ultimo di ogni risposta, senza includere i prompt o collegare due risposte diverse. Nessuna delle 700 coppie adiacenti aveva due ID uguali. Si ottengono 33.600 confronti tra token e 32.900 fra livelli, usando per entrambi le posizioni dalla seconda in poi. Le previsioni includono anche la prima posizione. I tempi della versione strumentata sono esclusi dal confronto prestazionale.
