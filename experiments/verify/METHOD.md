# Come ripetere la ricerca

Prototipi in copia isolata di Asterism `c6834f1`. I sorgenti del motore sono letti da `../../src`. Le copie cambiate e i binari sono generati in `../../build/verify`. Non occorrono trasformazioni del modello. Gli script usano una copia dei punteggi degli esperti e disabilitano la cache dei prefissi, il salvataggio degli stati e la GPU.

## Quattro cambiamenti

I numeri si sommano per costruire la colonna `flags` dei CSV. I caratteri dell'ordine di prova sono cifre in base 36. Per esempio `g` indica 16, `j` indica 19 e `n` indica 23. Il riferimento 0 disattiva tutti gli interventi.

- **1 · Vocabolario della bozza.** Solo durante la previsione del modello ausiliario, calcolo i punteggi sulle prime N righe Q4L e su un massimo di 4.096 voci extra senza duplicati. La finestra contiene le ultime 4.096 occorrenze fuori dalle prime N, inizialmente dal prompt, poi dai candidati selezionati per il ricalcolo della testa principale. Può includere candidati di verifiche scartate. I pesi delle voci extra vengono usati direttamente. I punteggi restanti della bozza sono esclusi. La rete principale esamina ogni volta il vocabolario completo. Una proposta sbagliata comporta un rifiuto e può ridurre la velocità. Il limite N segue l'ordine degli ID del modello, senza assumere che sia la frequenza esatta della lingua.
- **2 · Stato di DeltaNet.** L'aggiornamento della prima posizione resta nel buffer attivo. Ognuna delle posizioni successive legge lo stato precedente e scrive lo stato aggiornato nel buffer successivo già allocato. Dopo l'ultimo livello, ruoto i puntatori delle matrici ricorrenti. Per tornare indietro scambio i puntatori dello stato ricorrente, della convoluzione e di PLE. Le copie di convoluzione e PLE durante la verifica restano quelle standard. Si evita la copia esplicita di 113.246.208 byte per posizione proposta e quella di ripristino in caso di rifiuto. Rimangono le letture e scritture proprie dell'aggiornamento.
- **4 · Seconda proposta su richiesta.** Se la differenza tra i due punteggi più alti della prima bozza raggiunge 1,8, tento un token ulteriore quando lo consentono contesto e limite della risposta. Il valore è una scelta sperimentale, indipendente dal testo da generare. Tutte le posizioni passano dal verificatore di Asterism. Il numero di proposte e il numero di passaggi del modello principale possono cambiare.
- **16 · Prodotti matrice-vettore con due o tre posizioni.** Specializzo i cicli Q8G e Q4L per le dimensioni più frequenti della verifica. Riutilizzo i pesi caricati, come nel motore originale. In Q4L le otto somme della correzione di quantizzazione sono aggiornate con un'operazione vettoriale rispettando la stessa sequenza per ciascuna corsia. Per la coda e per Q8G resta l'accumulo scalare originale. Il calcolo non elimina né pesi né esperti. Il prototipo richiede AVX-VNNI.

Il codice conserva un'opzione separata (8) per la vecchia tabella di prefetch. Nessuna prova presentata usa questo bit. Non attribuisco i risultati a un filtro delle letture su SSD.

## Protocollo

CPU Intel Core Ultra 7 265U, 10 thread, modello Qwen3.8-Flash-Next Q4Q8, 32 GiB di cache degli esperti, contesto 2.048. Campionamento greedy, temperatura zero, con la testa di uscita standard in due passaggi. Lo stato della sequenza viene azzerato tra richieste. Ogni generazione salva in memoria tutti i punteggi della rete principale relativi ai token emessi prima del campionamento. Il costo di questa acquisizione è comune ai profili. La verifica byte per byte avviene fuori dal cronometro, così come la lettura o scrittura dei file di riferimento. Si controllano anche gli ID e la posizione del massimo di ogni vettore.

1. [Prima selezione](scout.tsv). Cinque richieste nuove, un riferimento preliminare per ciascuna escluso dai tempi, poi cinque configurazioni in ordine ruotato. Ogni configurazione occupa una volta ogni posizione. Il vocabolario di partenza della bozza ha 32.768 voci.
2. [Seconda selezione](paired.tsv). Altre quattro richieste e quattro configurazioni in ordine bilanciato. Per limitare il rischio di perdere proposte utili, ho aumentato N a 65.536 in questa serie. Non si può isolare l'effetto del solo N confrontando serie con richieste diverse. Il test indipendente `kernels.c` confronta 11.520 valori su due formati di pesi e nove larghezze da 64 a 10.240, compresi gruppi residui e passo di memoria non contiguo.
3. [Conferma](holdout.tsv). Quattro richieste inedite, 64 token ciascuna. Sei processi avviati in ordine A–B–C–C–B–A, con A riferimento, B combinazione completa e C sole moltiplicazioni specializzate. Ogni processo ricarica la stessa lista di 13.148 esperti. Nella seconda coppia le richieste sono in ordine inverso. A fine processo seguono [due risposte brevi](answer.tsv) escluse dai tempi di velocità, tra cui il problema dei pacchi che aveva evidenziato una regressione nella ricerca precedente. I punteggi della prima esecuzione A sono il riferimento per tutte e sei le esecuzioni.

La velocità è il totale dei token emessi diviso per la somma dei tempi di decodifica di Asterism. Il primo token è incluso come nel motore. I tempi di caricamento e di elaborazione dei prompt sono esclusi. Le tabelle riportano anche la media per proposta del tempo della testa ausiliaria e la media per verifica dei principali blocchi. Le prove a cache condivisa sono esplorative. Nei riavvii la cache del sistema operativo e lo stato termico della macchina restano esterni al controllo dell'esperimento. Non estendere i risultati a contesti lunghi, altre lingue, GPU, altri modelli o campionamento casuale senza ulteriori misure.

## Riproduzione

Dalla cartella `experiments/verify`, con toolchain C del progetto, modello locale e lista iniziale degli esperti già disponibile. Occorrono Linux con io_uring abilitato e almeno 44 GiB di RAM disponibile. I benchmark riscrivono i CSV locali. Gli script di analisi richiedono solo Python standard.

```bash
bash run.sh scout
bash run.sh paired
bash confirm.sh n 65536
bash ablate.sh
python3 analyze.py
```

Per ricalcolare i riepiloghi senza ripetere l'inferenza, basta l'ultimo comando. I CSV grezzi salvano gli ID emessi, i byte del testo in esadecimale e i risultati del controllo numerico. I vettori di riferimento temporanei della serie di conferma si trovano nella cartella di compilazione. Per misurare quanto il mix dei prompt conti sul risultato, lo script aggrega le due osservazioni di ogni testo e calcola i percentili 2,5 e 97,5 sulle 256 possibili estrazioni ordinate di quattro testi con ripetizione. Non controlla le variazioni di temperatura o carico fra i processi.


## Controprova finale

Dopo la conferma ho ripetuto entrambe le sequenze di prompt con il profilo 7, ossia la configurazione B senza il bit 16. Stessi 65.536 ID iniziali per la bozza, stessa lista di precaricamento, stesso eseguibile, stessi confronti con i vettori della prima esecuzione. Il controllo esige che coincidano con B anche il numero di proposte e accettazioni, i passaggi del verificatore, le seconde proposte accettate e i ripristini. Questi due avvii sono successivi ai sei originali. I tempi restano esposti a eventuali cambiamenti di carico nel frattempo.
