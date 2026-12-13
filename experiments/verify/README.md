# Asterism · Accelerare la verifica mantenendo i punteggi originali

**Sceglierei come candidata la variante 7.** Combina vocabolario della bozza ridotto, rotazione dei buffer e seconda proposta condizionale con i normali prodotti del motore. Ha ottenuto 11,07 token/s contro 9,96 del riferimento, riproducendo tutti i punteggi. È un confronto successivo, più esposto alle variazioni di carico. Il prototipo a quattro interventi, provato con ordine di esecuzione bilanciato, raggiunge 10,68 token/s. I prototipi rimangono separati dal motore di produzione.

## Conferma con riavvii

Quattro richieste inedite, due giri in ordine inverso e 64 token per richiesta. A ogni avvio ho precaricato gli stessi esperti. I tre profili sono stati eseguiti in ordine A–B–C–C–B–A.

| Profilo | Primo giro | Secondo giro | Totale token/s | Scarto | Passaggi principali | Prefill + decodifica |
|---|---:|---:|---:|---:|---:|---:|
| A · Originale | 9,86 | 10,05 | 9,96 | — | 284 | 75,00 s |
| B · Combinazione completa | 10,99 | 10,38 | 10,68 | +7,25% | 234 | 72,12 s |
| C · Soli prodotti specializzati | 9,82 | 9,71 | 9,77 | −1,90% | 284 | 76,78 s |

Le sole moltiplicazioni specializzate avevano guadagnato il 6,13% nella selezione a cache condivisa. L'effetto non si è ripetuto a parità di cache iniziale. Il vantaggio della combinazione completa è passato dal +11,46% nel primo giro al +3,27% nel secondo. Il tempo complessivo comprensivo dei prompt scende del 3,84%.

| Richiesta | Originale | Combinazione | Scarto sui due giri |
|---|---:|---:|---:|
| Spiegazione della rotazione della Luna | 10,51 | 12,02 | +14,39% |
| Generatore Python per un registro di eventi | 10,56 | 11,14 | +5,46% |
| Problema sui prezzi dei biglietti | 9,70 | 10,68 | +10,13% |
| Racconto sul ritorno a teatro | 9,19 | 9,26 | +0,73% |

Le velocità sono in token/s. Sul racconto il secondo giro ha perso il 2,53%. In un ricampionamento dei quattro testi il 95% centrale delle variazioni aggregate va da +2,84% a +12,13%. La misura è sensibile al tipo di richiesta. Il campione è piccolo e questo intervallo non copre le variazioni di carico e frequenza della macchina.

## Cosa ho cambiato

1. **Riduco il lavoro per proporre un token.** Il modello ausiliario esamina 65.536 voci e una piccola finestra di candidati emersi dal prompt e dalle verifiche recenti. Nella conferma la media è 67.353 contro 248.320. La fase finale della bozza scende da 7,19 a 3,13 ms per proposta. Il modello principale conserva l'intero vocabolario.
2. **Tengo il punto di ripristino senza copiarlo.** Nella verifica scrivo lo stato successivo di DeltaNet in un altro buffer già disponibile. Per tornare indietro cambio i puntatori. La copia esplicita di circa 113 MB per proposta scompare. La rete continua a leggere e aggiornare lo stato.
3. **Provo un secondo token quando la prima previsione è netta.** Nella conferma il verificatore accetta 100 delle 154 proposte aggiuntive. Servono il 17,61% di passaggi principali in meno. Ogni singola verifica costa di più perché alcune elaborano tre posizioni.
4. **Specializzo le moltiplicazioni per due o tre posizioni.** Le operazioni usano le stesse matrici e lo stesso ordine delle somme. Il test indipendente su Q4L e Q8G restituisce 11.520 valori identici bit per bit.

Questo studio misura il risultato congiunto. Non consente di attribuire il +7,25% a un singolo cambiamento. La prova completa legge in verifica 98,23 MB/token di esperti da SSD contro 94,31 del riferimento. La riduzione dei passaggi e il minor costo della bozza sono compatibili con il vantaggio osservato. Non c'è evidenza di un risparmio di letture SSD in questa combinazione.

## Controllo della qualità

Nelle due serie esplorative e nella conferma ho confrontato i token e i vettori di punteggi del modello principale prima del campionamento. Le varianti coprono complessivamente 2.720 posizioni generate, comprese le ripetizioni, per 675.430.400 punteggi confrontati. Nessun bit differente nei vettori delle posizioni emesse. Nella sola conferma la combinazione completa coincide in 592 posizioni su 592, incluse le risposte brevi.

- Sul precedente problema dei pacchi il risultato è ancora «C A C D». La risposta alla quarta domanda rimane corretta, verde e blu. Anche l'errore del riferimento sul peso totale rimane presente.
- Il riassunto conserva nebbia, destinazione, orario aggiornato 13:15 e gate B7. In tutti i casi il testo coincide con quello della versione di riferimento.

Il risultato riguarda questa macchina, il modello locale Q4Q8, la temperatura zero e questi testi. A temperatura non nulla, proposte e numero di estrazioni casuali possono cambiare anche con lo stesso seme. Non sono stati verificati contesti lunghi o GPU.

## Controprova senza le moltiplicazioni specializzate

Questa controprova è stata eseguita dopo i sei avvii di conferma. Ho ripetuto i due ordini delle richieste, con lo stesso eseguibile e identica cache iniziale. Il profilo 7 compie esattamente gli stessi 234 passaggi del profilo B, con identici conteggi di bozze, accettazioni e ripristini. In entrambe le configurazioni si arriva agli stessi risultati lasciando tutti i dieci esperti e tutti i quattro flussi attivi.

| Misura | Originale | Variante 7 |
|---|---:|---:|
| Primo giro, token/s | 9,86 | 11,86 |
| Secondo giro, token/s | 10,05 | 10,39 |
| Totale, token/s | 9,96 | 11,07 |
| Decodifica di 512 token | 51,43 s | 46,23 s |
| Prompt e decodifica | 75,00 s | 69,29 s |
| Letture SSD in verifica per token | 94,31 MB | 97,79 MB |

Il +11,23% in decodifica corrisponde a un calo del 7,61% del tempo comprensivo dei prompt. Le variazioni di throughput aggregate per tema sono +19,03% sulla Luna, +12,42% sul codice, +14,59% sul calcolo dei totali e +1,65% sul racconto. La variante supera il riferimento in sette degli otto confronti. L'ampia differenza fra i giri non consente di concludere che rimuovere i prodotti specializzati sia di per sé la causa del miglioramento.

Anche i 592 token di questa controprova hanno punteggi identici. Le posizioni confrontate nelle varianti salgono a 3.312, per 822.435.840 punteggi, incluse le ripetizioni. I testi di velocità sono prefissi di lunghezza fissa. Il test di equivalenza verifica la fedeltà all'originale, senza attribuire al modello un punteggio di intelligenza.

## Decisione

Proverei il profilo 7 come opzione sperimentale per la generazione greedy su CPU. La semplicità del percorso matematico originale e la riduzione ripetuta del numero di passaggi rendono questa variante interessante. Prima di abilitarla come predefinita servono misure a carico controllato su richieste più lunghe e con altre modalità di campionamento.

[Controprova numerica](data/ablation_summary.csv) · [Testi della variante 7](data/ablation_checks.csv)

[Procedura e riproduzione](METHOD.md) · [Due serie esplorative](EXPLORATION.md) · [Dati di conferma](data/holdout_summary.csv) · [Singoli confronti](data/pairs.csv) · [Testi e verifiche](data/checks.csv)
