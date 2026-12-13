# Asterism · Quattro prove di ottimizzazione

Misure effettuate con il modello Q4Q8 già installato, su CPU e con MTP attivo. Gli interventi rimangono in una copia sperimentale del motore. I numeri si riferiscono alle configurazioni precise descritte nel [protocollo](METHOD.md).

**Decisione.** Terrei il motore attuale come predefinito. Il prefetch selettivo è l'unica variante che conserverei per una prova più ampia. In 30 confronti ha riprodotto tutti i 1.031 token del riferimento. La riduzione delle letture si ripete, la dimensione del guadagno di velocità resta incerta. Eviterei per ora le altre tre modifiche, che introducono un errore in più ciascuna senza un vantaggio prestazionale stabile.

Sono state completate 138 generazioni per un totale di 4.592 token, riscaldamento escluso. Sono disponibili i [testi di ogni esecuzione](data/texts.csv), il [confronto a cache condivisa](data/speed_summary.csv), la [prova con riavvio](data/restart_summary.csv) e le [coppie di verifica del prefetch](data/prefetch_pairs.csv).

## Velocità a cache condivisa

Dieci richieste per configurazione, ciascuna con 48 token generati. Ogni variante occupa due volte ogni posizione nell'ordine di esecuzione. Le latenze del prompt e i tempi di generazione vengono contati separatamente.

| Variante | Token/s | Scarto | Intervallo 95% dello scarto | Più veloce su | Prefill medio | Tempo totale per 10 risposte |
|---|---:|---:|---:|---:|---:|---:|
| Originale | 11,53 | — | — | — | 1,64 s | 58,00 s |
| SVD di sei proiezioni | 10,88 | −5,65% | −15,34% … +3,13% | 4/10 | 1,75 s | 61,58 s |
| Tre flussi in quattro punti | 11,06 | −4,05% | −10,43% … +2,94% | 3/10 | 1,70 s | 60,34 s |
| Prefetch selettivo | 11,53 | +0,02% | −8,11% … +10,24% | 5/10 | 1,63 s | 57,90 s |
| 8–10 esperti | 11,71 | +1,56% | −4,75% … +7,50% | 6/10 | 1,66 s | 57,58 s |

Tutti gli intervalli includono zero. Il guadagno medio maggiore equivale a circa 0,42 secondi su dieci risposte, includendo il prefill. Per stimare l'incertezza ho ricampionato richieste intere, mantenendo appaiati il riferimento e la variante.

Il prefetch selettivo passa da 36,00 a 19,59 MB letti per token durante la verifica. Il tempo di attesa degli esperti sale da 1,62 a 1,97 ms/token. Queste letture rappresentano una sola parte del traffico della generazione. La quantità di pesi utilizzati nel calcolo resta la stessa.

## Punteggi con contesto identico

Quattro testi di riferimento, 48 posizioni ciascuno. A ciascuna posizione il modello vede lo stesso testo precedente anche quando la sua previsione sarebbe stata diversa. In questa tabella il confronto avviene prima del campionamento.

| Variante | Prima scelta uguale | Intero vettore identico | Distanza media TV | Divergenza KL | Perplessità |
|---|---:|---:|---:|---:|---:|
| Originale | 192/192 | 192/192 | 0 | 0 | 4,439 |
| SVD | 186/192 | 0/192 | 2,39% | 0,00468 | 4,459 |
| Tre flussi | 171/192 | 0/192 | 10,26% | 0,06619 | 4,154 |
| Prefetch selettivo | 192/192 | 192/192 | 0 | 0 | 4,439 |
| Esperti dinamici | 189/192 | 0/192 | 2,61% | 0,00533 | 4,472 |

La distanza TV indica la massa di probabilità che occorre ridistribuire per passare dalle previsioni originali a quelle della variante. La compressione dei flussi ha la perplessità più bassa sui quattro testi di riferimento e contemporaneamente si discosta di più dal comportamento del modello. Una perplessità inferiore su queste frasi non dimostra una capacità di ragionamento superiore. Il prefetch conserva bit per bit tutti i 47.677.440 punteggi controllati.

Sui dieci prefissi generati liberamente, le corrispondenze complete sono 4/10 per SVD, 1/10 per i tre flussi, 10/10 per il prefetch e 3/10 per gli esperti dinamici. Un esempio di variazione innocua è la risposta sul numero dei passeggeri. La versione a tre flussi scambia «didattico e chiaro» con «chiaro e didattico».

## Quanto lavoro viene effettivamente eliminato

- **SVD.** Nelle sei matrici Z i due fattori riducono del 25,625% i coefficienti letti per matrice, circa 24,94 MB complessivi per passaggio a singola posizione in Q8G. Il valore medio dell'energia mantenuta prima della riquantizzazione è l'89,13%. Per arrivare al 99% servirebbero da 2.242 a 2.319 componenti. Già a rango 1.808 i due fattori insieme supererebbero le dimensioni originali. Dati in [svd.csv](data/svd.csv).
- **Tre flussi.** Nei quattro punti selezionati la quota di energia mantenuta sui testi di calibrazione va dal 99,11% al 99,99%. La prova include codifica e ricostruzione e usa poi le normali operazioni su quattro flussi. Il risultato indica quanto costa alterare la rappresentazione in questi punti. Non quantifica una futura architettura nativa a tre flussi. Dati in [pca.csv](data/pca.csv).
- **Prefetch.** La tabella di priorità interviene solo sulle richieste speculative di pesi. Quando il modello seleziona un esperto lo esegue sempre.
- **Esperti dinamici.** La media nella prova condivisa scende da 10 a 9,58 esperti scelti dal router, con l'esperto condiviso sempre attivo. Si risparmia il 4,20% delle assegnazioni, mentre attenzione, testa di uscita e altri costi rimangono.

## Contenuto delle risposte

Ho valutato i contenuti separatamente dall'identità dei token. Ho usato le stesse domande e le stesse chiavi per tutti i profili, senza comunicare le soluzioni al modello.

| Variante | Scelte corrette | Corrette perse | Errori recuperati | Risposte identiche su 12 | Casi SQL superati |
|---|---:|---:|---:|---:|---:|
| Originale | 28/32 | — | — | 12 | 4/4 |
| SVD | 27/32 | 1 | 0 | 10 | 4/4 |
| Tre flussi | 27/32 | 1 | 0 | 8 | 4/4 |
| Prefetch selettivo | 28/32 | 0 | 0 | 12 | 4/4 |
| Esperti dinamici | 27/32 | 1 | 0 | 10 | 4/4 |

**Errore aggiuntivo.** Nella prova di lettura un pacco rosso pesa 4 kg, il blu 8 e il verde 5. Alla domanda su quale coppia pesi 13 kg, il riferimento e il prefetch scelgono verde e blu. Gli altri tre scelgono rosso e verde, che pesano 9 kg. Si tratta dello stesso quesito per tutti e tre, quindi il calo di un punto resta un segnale circoscritto. L'originale stesso sbaglia il peso complessivo dei tre pacchi. Gli altri suoi errori riguardano il giorno della settimana, la divisione intera negativa di Python e il numero di bit necessario per 257 simboli.

**Risposte aperte.** Tutte e cinque le configurazioni si fermano spontaneamente nei quattro esercizi. Ho letto i testi e controllato anche il funzionamento delle query.

- Riassunto della gara. Tutte mantengono il 12 maggio, la pioggia, il Palazzetto Blu e la partenza alle 9 in una frase di 19 parole.
- SQL. Tolte le delimitazioni Markdown che tutti aggiungono, le query producono l'aggregazione, il filtro e l'ordinamento corretti sui quattro insiemi di prova. Sono inclusi parità di importo, valori nulli, soglia esatta e tabella vuota.
- Prezzo. Tutte arrivano a 100 euro dopo l'aumento e a 80 dopo lo sconto, rispettando le 25 parole. Le versioni a tre flussi e con esperti dinamici esplicitano i moltiplicatori.
- Lampo e tuono. Tutte spiegano la maggiore velocità della luce in una frase di 23–25 parole.

I testi sono consultabili nelle [risposte aperte](data/open.md). Sono disponibili anche le [scelte per gruppo](data/answers.csv), le [domande e soluzioni](qa.json), i [punteggi per posizione](data/scores.csv) e i [riepiloghi per testo](data/forced_summary.csv).

## Prova con la stessa cache iniziale

Quattro richieste nuove, con riavvio del processo per ogni variante e gli stessi 13.148 esperti precaricati. La tabella usa la prima esecuzione per ciascuna variante così da mantenere i cinque profili confrontabili. I valori assoluti differiscono dalla prima serie anche perché i prompt sono diversi.

| Variante | Token/s | Scarto | Più veloce su | Tempo totale per 4 risposte | MB letti per token in verifica |
|---|---:|---:|---:|---:|---:|
| Originale | 10,10 | — | — | 28,43 s | 91,56 |
| SVD | 10,36 | +2,50% | 3/4 | 27,76 s | 91,22 |
| Tre flussi | 9,78 | −3,17% | 1/4 | 28,98 s | 99,77 |
| Prefetch selettivo | 10,47 | +3,66% | 4/4 | 27,62 s | 55,27 |
| Esperti dinamici | 9,42 | −6,77% | 0/4 | 29,75 s | 94,39 |

SVD ed esperti dinamici cambiano segno rispetto alla prima serie. Per le varianti che cambiano il testo cambiano anche le proposte del modello ausiliario, la frequenza di accettazione e gli esperti richiesti. Il tempo osservato rappresenta quindi il comportamento del motore nel suo insieme. Non è attribuibile interamente al costo delle singole moltiplicazioni.

## Controprova del prefetch

Ho invertito l'ordine di avvio dei due profili, mantenendo gli stessi quattro prompt e la stessa lista iniziale di esperti. Nel complesso il prefetch è risultato più veloce in 8 confronti su 8. La mediana delle otto variazioni è **+4,20%**. Si tratta di quattro richieste ripetute due volte.

| Esecuzione | Originale | Prefetch | Scarto in token/s | Scarto letture in verifica |
|---|---:|---:|---:|---:|
| Prima coppia | 10,10 | 10,47 | +3,66% | −39,63% |
| Ordine invertito | 7,84 | 10,11 | +28,89% | −39,79% |
| Totale dei due passaggi | 8,83 | 10,29 | +16,50% | −39,71% |

Due rallentamenti del riferimento a 6,35 e 6,61 token/s nelle ultime due richieste della seconda coppia pesano molto sul totale. Nella prima coppia erano rispettivamente 10,84 e 9,13. Non ho dati per attribuirne la causa. Mantengo tutte le misure e non userei il +16,50% come previsione per l'uso quotidiano. Negli altri sei confronti gli scarti vanno dal +2,95% al +6,61%. A cache condivisa il vantaggio aggregato era appena +0,02%.

Il segnale più stabile riguarda il traffico di lettura. Nelle due coppie la media scende da 91,68 a 55,27 MB/token. L'attesa degli esperti passa da 4,81 a 6,59 ms/token. Non è possibile attribuire il guadagno di velocità alle sole letture. Per decidere se adottarlo farei una prova più lunga con richieste reali diverse, processi alternati e misurazione di temperatura e frequenza della CPU.
