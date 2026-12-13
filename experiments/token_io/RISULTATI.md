# Quali ottimizzazioni vale la pena portare in Asterism?

**Il candidato più promettente è A, limitato alla copia e a sequenze regolari riconoscibili.** Il vantaggio cambia molto in base al testo. B rallenta tutte le prove. C accelera una parte piccola della generazione, con un effetto complessivo troppo vicino alla variabilità osservata per trarre conclusioni. Nessuna delle tre varianti è stata attivata nel programma principale.

## Velocità misurata

Token generati al secondo, con la variazione rispetto alla base tra parentesi. Ogni riga combina i due giri dello stesso prompt. Il totale divide tutti i token emessi per tutti i secondi di generazione.

| Prova | MTP standard | A · Previsione adattiva | B · Compressione | C · Cache iniziale |
|---|---:|---:|---:|---:|
| Prosa italiana | 13,57 | 12,98 (−4,4%) | 5,00 (−63,2%) | 14,04 (+3,4%) |
| Codice Python | 13,03 | 9,85 (−24,4%) | 4,82 (−63,0%) | 12,77 (−2,0%) |
| JSON ripetitivo | 12,91 | 16,24 (+25,8%) | 4,88 (−62,2%) | 13,34 (+3,3%) |
| Copia di un brano | 12,99 | 18,60 (+43,1%) | 4,95 (−61,9%) | 12,65 (−2,6%) |
| **Totale** | **13,12** | **13,61 (+3,7%)** | **4,91 (−62,6%)** | **13,18 (+0,4%)** |

| Variante | Giro 1 (token/s) | Giro 2 (token/s) | Tempo medio al primo token | Generazione di 384 token | Passaggi di verifica |
|---|---:|---:|---:|---:|---:|
| Base | 13,38 | 12,87 | 1,645 s | 29,26 s | 194 |
| A | 13,53 | 13,69 | 1,735 s | 28,22 s | 122 |
| B | 5,01 | 4,82 | 1,647 s | 78,18 s | 194 |
| C | 13,07 | 13,28 | 1,636 s | 29,14 s | 194 |

Il tempo al primo token include la lettura del prompt a motore pronto. Le differenze di questo tempo risentono della cache e delle condizioni della CPU. I prototipi intervengono nella generazione. Su due giri della base la velocità aggregata è variata di circa il 4%. Due ripetizioni permettono di individuare effetti ampi, ma non di distinguere in modo affidabile piccole differenze.

## Perché cambiano le prestazioni

- **A** ha accettato 260 proposte su 328. Nella copia, tutte le 84 proposte ricavate dal testo sono state accettate nei due giri. Per 48 token sono bastati 5 passaggi anziché 24. Nel JSON tutte le 42 proposte ricavate dallo schema numerico erano corrette. Nel Python lo stesso meccanismo ne ha sbagliate 26 su 26. Anche una proposta scartata costa tempo di verifica. Proverei ad attivare A quando il testo ha riscontri lunghi nel prompt o uno schema già confermato, tornando subito a MTP standard dopo gli scarti. Questa ulteriore regola resta da misurare.
- **B** ha ridotto le proiezioni Q8G trattate da 2.777.702.400 a 2.661.638.216 byte, comprese scale e tabella degli offset. Il risparmio è di **116 MB, pari al 4,18% di quelle proiezioni**. La preparazione con controllo integrale ha richiesto 4,41 s esclusi dai tempi. In generazione, attenzione e DeltaNet sono passati da 57,77 a 314,15 ms per verifica. Il risultato riguarda Zstandard a blocchi. Il benchmark conserva anche gli originali per il confronto e non misura una riduzione del consumo di RAM dell'intero processo.
- **C** ha trovato 132 posizioni su 388 nella tabella. Solo 48 verifiche su 194 hanno evitato del tutto le proiezioni iniziali. Il lavoro misurato nel primo mixer e nelle prime proiezioni è sceso da 193,7 a 150,7 ms complessivi, un risparmio locale del 22%. I 43 ms risparmiati rappresentano appena lo 0,15% dei 29,26 s di generazione della base. Nella prosa non c'è stata nessuna verifica interamente in cache. Il +3,4% osservato in quella prova non è attribuibile con sicurezza alla cache.

## Qualità

In ciascuna variante **384 token su 384** sono identici alla base nelle prove di velocità, inclusi i due giri. Anche tutti i vettori di 248.320 punteggi per posizione coincidono byte per byte. La differenza massima misurata è zero. Si tratta di quattro testi distinti di 48 token ripetuti due volte. Il confronto riguarda la stessa configurazione quantizzata e lo stesso selettore a due stadi di Asterism.

In una serie separata abbiamo verificato la correttezza di quattro risposte complete. I criteri sono definiti in [quality.py](quality.py).

| Prova | Risultato atteso | Base | A | B | C |
|---|---|---|---|---|---|
| Calcolo | 427 | OK | OK | OK | OK |
| Ordinamento | −8, −3, 0, 2, 2, 17, 31 | OK | OK | OK | OK |
| Estrazione | JSON con codice AZ-71, quantità 12 e città Torino | OK | OK | OK | OK |
| Trascrizione | Frase identica, inclusi orario e punteggiatura | OK | OK | OK | OK |

Tutte e 16 le risposte hanno raggiunto spontaneamente la fine entro 48 token. Le tre varianti hanno riprodotto tutti gli 80 token emessi dalla base sui quattro casi. I punteggi coincidono in 86 confronti per variante, incluse le posizioni di arresto e quelle aggiuntive già valutate. Il campione è piccolo e deterministico. Restano da verificare conversazioni lunghe, altri prompt, immagini e campionamento con temperatura positiva.

La prima prova di sviluppo aveva evidenziato divergenze in A e C. Abbiamo escluso quei dati, mantenuto i kernel del decode nelle verifiche lunghe, separato la cache di C dal prompt e corretto una sovrascrittura dei risultati nei gruppi con hit e miss. Le misure pubblicate provengono dalla ripetizione completa dopo le correzioni.

## Condizioni e riproducibilità

- Intel Core Ultra 7 265U, 62 GiB di RAM, 10 thread, AVX2 e AVX-VNNI, solo CPU. Cache degli esperti di 31,63 GiB con 12.995 slot. La prova di banda all'avvio ha misurato 72,7 GB/s per la RAM e 2,19 GB/s per l'SSD.
- Modello Q4Q8, temperatura zero, ragionamento disattivato, contesto di 2.048 token. Per ciascun prompt sono stati esclusi due passaggi preliminari, uno della base e uno di A. Seguono due giri con ordine invertito. Cache degli esperti condivisa e calda. Nessun riuso degli stati del prompt.
- I valori sono confrontabili all'interno di questa serie. Il precedente test da 160 token utilizzava un altro prompt, una diversa configurazione di ragionamento e una cache con diversa storia di utilizzo.
- [Procedura e sorgenti](README.md) · [Dati di velocità, inclusi i passaggi preliminari](results.jsonl) · [Risposte intere e controlli numerici](quality.jsonl)
