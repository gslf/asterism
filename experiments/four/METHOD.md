# Protocollo per i quattro esperimenti

Lo scopo è cercare un guadagno ripetibile mantenendo la qualità delle risposte. Ogni variante è confrontata da sola con il riferimento, senza combinare gli interventi. I file in `src/`, i pesi sul disco e la lista degli esperti della sessione dell'utente rimangono invariati. Il Makefile applica le modifiche a una copia di `model_fwd.c` in `build/four/`.

## Configurazione

- Asterism `c6834f1`, Qwen3.8-Flash-Next Q4Q8, CPU Intel Core Ultra 7 265U, 10 thread, AVX2 e AVX-VNNI. Cache degli esperti da 32 GiB, contesto 2.048. Ogni processo usa una copia dei punteggi per il precaricamento.
- Generazione a temperatura zero, chat senza ragionamento esplicito, MTP con una proposta, cache dei prefissi e salvataggio degli stati disabilitati. Prima di ogni richiesta azzero stato ricorrente e cronologia. Il riferimento usa il percorso originale nello stesso eseguibile, con le varianti disattivate. Il caricamento dei fattori aggiuntivi avviene anche per il riferimento, fuori dai cronometri.
- I testi di calibrazione sono le sei sequenze generate nel precedente studio, 706 ID senza prompt, reinserite separatamente. Le tabelle di previsione e di sensibilità provengono dallo stesso studio. Non ci sono domande di valutazione nella calibrazione.

## Interventi

1. **SVD, modo 1.** Sei proiezioni Z di DeltaNet, livelli 5, 10, 14, 21, 29 e 38. Dequantizzo i pesi Q8G di ciascuna matrice 6.144 × 2.560. Calcolo i primi 1.344 autovettori di WᵀW e sostituisco W con due fattori, Vᵀ e WV, entrambi riquantizzati Q8G. Il primo prodotto condivide l'ingresso con QKV. La riduzione teorica dei coefficienti è del 25,625% per queste sei matrici. L'energia di Frobenius si misura prima della riquantizzazione. Il confronto include l'errore dei due fattori quantizzati. Il resto delle matrici resta completo.
2. **PCA, modo 2.** Calcolo per livello la matrice 4 × 4 dei prodotti scalari tra flussi lungo token e canali. Conservo le tre direzioni principali, senza centrare i dati, ai quattro confini interni più favorevoli (dopo 1, 5, 46 e 47). Il prototipo codifica in tre flussi e ricostruisce i quattro attesi dal livello dopo. Misura il costo della proiezione e la perdita di informazione. Non sostituisce i kernel a quattro flussi con kernel a tre. Ridurre i calcoli a valle richiederebbe una seconda implementazione.
3. **Prefetch, modo 3.** Durante la verifica MTP inoltro una previsione se la probabilità storica di impiego immediato per livello e posizione è almeno 0,32. Uso 20 pseudo-osservazioni con media pari al tasso della posizione. La tabella ammette 232 combinazioni su 470. Le richieste effettive conservano la priorità e i dieci esperti vengono comunque calcolati. Nessun cambio al risultato è necessario per il funzionamento di questa variante.
4. **Esperti, modo 4.** Uso la sensibilità locale alla rimozione degli ultimi due esperti misurata nella prova precedente. Se è sotto 0,08 e la massa degli ultimi due è al massimo il 15% della somma dei dieci, ne calcolo otto. Altrimenti ne uso nove se l'ultimo pesa al massimo il 7% nei livelli con sensibilità sotto 0,15 o il 4,5% negli altri. In tutti gli altri casi restano dieci. Rinormalizzo i pesi rimasti, azzero i contributi scartati e mantengo l'esperto condiviso. La media degli esperti attivi include prompt e verifiche, comprese le proposte scartate.

SVD, PCA ed esperti dinamici modificano la rete principale durante prompt e generazione. Lo strato aggiuntivo che propone il token MTP rimane quello originale. Sono scelte sperimentali specifiche, senza ricerca delle soglie sui risultati di valutazione.

## Come leggere la velocità

- [Prova condivisa](speed.tsv). Dopo un breve riscaldamento escluso dalle statistiche, 10 richieste di 48 token per variante. Ogni richiesta viene ripetuta nei cinque modi mantenendo la cache esperti, con ordine bilanciato. Ogni variante compare due volte in ogni posizione e ciascuna coppia ordinata di varianti adiacenti si verifica due volte. La permanenza in RAM può favorire risposte simili. Questo test è utile per misurare la variabilità, ma è ottimistico per le ripetizioni.
- [Prova con riavvio](restart.tsv). Quattro ulteriori richieste di 48 token, nello stesso ordine per ciascun processo, con la stessa copia della lista di esperti pre-caricata. Un processo per variante, ordine 0, 3, 2, 4, 1. La cache si evolve liberamente durante ogni processo. Il sistema operativo non viene riavviato. Frequenze della CPU, temperatura e carichi esterni possono influire su un intero processo.
- La velocità aggregata è il totale dei token emessi diviso per la somma di `t_decode` del motore. Include il primo token come nel contatore di Asterism. Il tempo di prefill è presentato separatamente. L'avvio e la decomposizione una tantum sono esclusi. Le risposte per velocità sono prefissi di lunghezza fissa, da non giudicare come testi completi.
- Gli intervalli al 95% sono percentili su 20.000 ricampionamenti con rimpiazzo delle richieste appaiate, seme 73819. Non misurano la variabilità fra riavvii né correggono il trascinamento della cache. Con quattro richieste restano descrittivi. Nessun confronto su una sola richiesta viene considerato prova di accelerazione.
- I byte letti per token provengono da `PH_VERIFY/DG_PREFETCH` e comprendono letture anticipate e su richiesta completate nei blocchi degli esperti. L'attesa proviene da `DG_EXPERT_WAIT` nella stessa fase. I valori escludono prefill e bozza e non descrivono tutto il traffico SSD o RAM.

## Come leggere la qualità

- [32 domande a risposta chiusa](qa.json) in otto gruppi di quattro. Le chiavi sono usate solo dall'analizzatore. I gruppi condividono il contesto, quindi le risposte non sono indipendenti. Il punteggio richiede quattro scelte riconoscibili in ordine. Un errore di formato viene distinto nell'ispezione del testo.
- Quattro risposte brevi con arresto naturale o limite di 96 token. Verifica di informazioni, calcoli, vincoli e spiegazione. La query SQL viene controllata su quattro tabelle SQLite temporanee in memoria con un elenco ristretto di operazioni ammesse e limite di istruzioni.
- [Quattro continuazioni di riferimento](plan.py) scritte separatamente. Fornisco a ogni configurazione esattamente lo stesso prefisso, poi i token della risposta attesa a coppie in fase di verifica. Confronto 48 previsioni per testo su tutto il vocabolario di 248.320 token. Il controllo usa la testa di uscita standard in due passaggi del modello locale. Non misura la distanza dal checkpoint FP8.
- `top_agreement` conta quante volte il token più probabile coincide con quello scelto dal riferimento. `exact_vectors` richiede l'identità di tutti i bit dei punteggi. `tv` è la media della metà della somma delle differenze assolute fra probabilità. `kl` è la divergenza media dal riferimento verso la variante in nat. La perplessità `ppl` è l'esponenziale della perdita logaritmica media sui token del testo atteso. Più bassa significa maggiore probabilità assegnata a quel testo, che è soltanto una delle formulazioni corrette possibili.
- Una frase diversa può avere lo stesso significato. Un campione così breve può rivelare regressioni e non dimostra l'equivalenza generale. Mancano conversazioni lunghe, campionamento casuale, uso di strumenti e una valutazione esterna su larga scala.

## Riproduzione

Dalla cartella `experiments/four` con modello e lista di precaricamento locali, dipendenze CPU del progetto e ambiente `tvenv` con NumPy e PyTorch. È necessario un ambiente che consenta io_uring e abbia almeno 44 GiB di RAM disponibili. I comandi riscrivono i CSV di questa cartella.

```bash
bash run.sh calibrate
bash run.sh speed
bash run.sh quality
bash run.sh restart
bash reverse.sh
python3 analyze.py
```

Per ricalcolare solo i riepiloghi dai dati già salvati basta l'ultimo comando con la libreria standard Python. Le colonne `hex` contengono i byte dei testi, così un eventuale prefisso UTF-8 incompleto rimane riproducibile.

## Verifica supplementare del prefetch

Dopo la prova con riavvii ho aggiunto `bash reverse.sh` prima di `python3 analyze.py`. Questo script riesegue solo prefetch e riferimento invertendo l'ordine dei due processi, con gli stessi quattro prompt nello stesso ordine e la stessa copia dei punteggi. Serve a verificare se il guadagno osservato nella prima coppia si ripete. Il controllo è stato deciso dopo aver visto i risultati della prima coppia. Le due serie non sono otto richieste indipendenti. Il riepilogo è calcolato sul totale dei tempi.
