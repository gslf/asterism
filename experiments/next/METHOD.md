# Come ripetere le prove

Da questa directory, in un ambiente con io_uring abilitato e con il modello e la lista di esperti di Asterism già presenti, eseguire i comandi seguenti. Il primo ricalcola solo le statistiche. Il secondo ripete le generazioni e sovrascrive i CSV corrispondenti.

```bash
python3 analyze.py screen confirm quality
python3 effects.py
python3 report.py
bash run.sh screen confirm quality
```

Per eseguire una sola serie, passare il nome del piano a `run.sh`. Le liste iniziali dipendono dall'utilizzo locale del modello. Gli hash prima della prova permettono di verificare se la lista è ancora identica. La compatibilità delle modifiche sperimentali con le sorgenti viene controllata da `overlay.py`. I file generati, l'eseguibile, il registro di avvio e la copia privata della lista sono sotto `../../build/next`. I sorgenti del motore restano intatti.

## Condizioni

- Asterism c6834f1, Qwen3.8-Flash-Next Q4Q8, CPU Intel Core Ultra 7 265U, 10 thread, AVX2 e AVX-VNNI. Contesto 2.048. Temperatura zero, seme 123, ragionamento disattivato nel formato chat, nessun riuso di prefissi.
- La cache degli esperti occupa 32 GiB per 13.148 esperti. Il programma richiede almeno 44 GiB di RAM disponibile all'avvio. Ogni serie parte dalla lista copiata da `seed.sh`. A ogni richiesta, prima di cronometrare, `restore.inc` termina le letture pendenti e ripristina la posizione di ciascun esperto, i punteggi, i contatori e lo stato casuale della cache. Rilegge solo gli slot cambiati. Questo non azzera la cache del sistema operativo e non fissa la frequenza della CPU.
- I confronti usano lo stesso eseguibile strumentato. O è il percorso originale con una proposta MTP. Il primo passaggio di ogni richiesta è O e serve da riferimento numerico. Può risentire della posizione fissa. Il riferimento per valutare le tre aggiunte è A, cioè A+B+C dello studio precedente. Nessuna variante usa le moltiplicazioni specializzate dello studio precedente.
- Nella prima serie, dopo O, nove varianti ruotano in gruppi di tre e poi passano in ordine inverso. La posizione media è uguale. Ogni richiesta termina dopo 48 token, salvo fine risposta anticipata. I testi di questa serie sono prefissi.

## Varianti

A mantiene 65.536 righe iniziali della proiezione della bozza. Aggiunge fino a 4.096 ID recenti al di fuori della fascia iniziale, deduplicati, a partire dal prompt e dai candidati rivalutati dal modello principale, anche nelle posizioni speculative. La finestra viene svuotata fra le richieste. Durante la verifica si ruotano i buffer degli stati ricorrenti. La seconda proposta si attiva con almeno 1,8 punti di vantaggio della prima sulla sua alternativa migliore.

- S e V riducono la fascia iniziale rispettivamente a 4.096 e 12.288 righe. Le soglie 8.192 e 16.384 sono massimi, compresa la finestra dinamica.
- T aggiunge una terza proposta se la seconda ha almeno 2,2 punti di margine e l'affidabilità recente è almeno 0,5. Si parte da 0,65. A ogni tentativo con due o più proposte si conserva l'80% della stima e si aggiunge 0,2 se il modello ha accettato almeno le prime due.
- P filtra soltanto gli anticipi di lettura per lo strato successivo durante la verifica. La [maschera](data/mask.bin) proviene dallo [studio precedente](../four/fit.py), stimata separatamente sui dati di [previsione](../drift/data/predictions.csv). È una tabella di 48 × 10 byte. Si usano 232 combinazioni su 470 possibili di strato e posizione in classifica. Gli esperti richiesti vengono sempre caricati ed eseguiti.
- X combina V e T, Z combina V e P, Y combina T e P, F applica V, T e P insieme. I profili A, V, T, P, X, Z, Y, F coprono tutte le combinazioni dei tre interventi con la soglia maggiore.

## Come leggere i risultati

- Velocità = token emessi divisi per la somma dei tempi di decodifica (`res.t_decode`), compreso il primo token come nel motore. `seconds_per_request` include anche l'elaborazione del prompt. Sono esclusi avvio, ripristino degli esperti e confronto finale dei punteggi.
- `mb_per_token` misura i byte delle letture di esperti richieste dal motore durante la verifica, anticipi e richieste effettive insieme, in MB decimali per token. Esclude il prompt, la bozza e gli altri accessi. Non è una misura del traffico fisico totale. `wait_ms_per_token` registra il tempo di attesa degli esperti in verifica. I tempi interni usano i contatori diagnostici del motore.
- `lo_pct` e `hi_pct` delimitano il 95% centrale di 10.000 ricampionamenti delle richieste appaiate rispetto ad A, con seme 42. Eventuali repliche vengono mediate per richiesta prima del ricampionamento. Si stima la sensibilità al mix di richieste. Pochi testi, rumore del sistema e selezione delle varianti limitano le conclusioni.
- A ogni posizione emessa si copia in memoria l'intero vettore di 248.320 punteggi del modello principale. Il costo della copia è incluso per tutti. Fuori dal cronometro si verifica l'uguaglianza byte per byte con O, allineando il massimo al token emesso. Lo script controlla inoltre ID, byte del testo, motivo di arresto, conteggi e completezza del piano. Le posizioni ripetute contano come confronti ripetuti. L'uguaglianza non misura la correttezza assoluta delle risposte e non garantisce equivalenza con campionamento casuale.

## Conferma e risposte complete

Nella conferma [su quattro testi nuovi](confirm.tsv) si confrontano separatamente terza proposta e filtro delle letture, mantenendo la bozza di A. Ogni profilo sperimentale occupa ciascuna posizione una volta dopo il riferimento O. Il limite è 80 token per richiesta.

Le [due risposte di controllo](quality.tsv) riprendono le prove sui pacchi e sul volo dello studio precedente. Si confrontano O, A, T, P, Y e F. Le generazioni brevi sono escluse dai confronti di velocità.
