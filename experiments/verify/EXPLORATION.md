# Quali strade ho provato prima della conferma

Le tabelle riportano risultati esplorativi a cache condivisa. Ogni richiesta ha prima un'esecuzione di riferimento per salvare i punteggi originali, esclusa dai tempi. L'ordine delle varianti misurate ruota tra le richieste. Ogni token emesso ha superato sia il confronto degli ID sia quello bit per bit dei punteggi di tutto il vocabolario principale.

## Prima selezione

Cinque richieste da 48 token per profilo, con 32.768 voci di base per la bozza ridotta. I guadagni sono rispetto al riferimento della stessa serie.

| Configurazione | Token/s | Scarto | Più veloce su | Verifiche | Proposte accettate |
|---|---:|---:|---:|---:|---:|
| Originale | 12,49 | — | — | 132 | 103/132 |
| Bozza ridotta | 12,75 | +2,05% | 4/5 | 133 | 102/133 |
| Rotazione dei buffer | 12,79 | +2,40% | 4/5 | 132 | 103/132 |
| Bozza ridotta e buffer | 12,75 | +2,12% | 3/5 | 133 | 102/133 |
| Entrambe e seconda proposta condizionale | 12,60 | +0,86% | 3/5 | 106 | 132/179 |

La bozza ha esaminato in media 34.397 voci invece di 248.320. La fase finale della bozza è scesa da 6,23 a 2,07 ms per proposta. Questo vantaggio locale si diluisce nel tempo delle operazioni successive. La sola rotazione evita 132 copie esplicite dello stato DeltaNet più 29 ripristini completi sulle cinque richieste. La riduzione delle copie non equivale a una pari riduzione del traffico fisico in RAM.

La variante con seconda proposta ha avuto successo su 46 dei 73 tentativi aggiuntivi. Ha ridotto i passaggi da 132 a 106, ma il costo medio della parte di attenzione per verifica è salito da 56,10 a 63,17 ms e quello di elaborazione degli esperti da 36,82 a 49,04 ms. Questo mi ha portato a specializzare i prodotti di matrice per le verifiche di due o tre posizioni.

[Dati grezzi](data/scout.csv) · [Medie e contatori](data/scout_summary.csv)

## Seconda selezione

Quattro richieste diverse, 48 token per profilo e per richiesta. Le varianti con bozza ridotta partono da 65.536 voci. I tempi delle due serie non sono direttamente confrontabili.

| Configurazione | Token/s | Scarto | Più veloce su | Verifiche | Proposte accettate |
|---|---:|---:|---:|---:|---:|
| Originale | 11,70 | — | — | 109 | 79/109 |
| Prodotti specializzati | 12,42 | +6,13% | 4/4 | 109 | 79/109 |
| Prodotti, bozza ridotta e buffer | 12,26 | +4,77% | 3/4 | 111 | 77/111 |
| Tutto e seconda proposta condizionale | 12,73 | +8,78% | 3/4 | 90 | 100/140 |

Con i soli prodotti specializzati il tempo medio della testa principale per verifica scende da 9,99 a 8,34 ms, quello dell'attenzione da 57,59 a 55,29 ms e quello degli esperti da 38,32 a 35,74 ms. Le proposte accettate e il numero di passaggi rimangono invariati. La combinazione completa risparmia passaggi ma richiede più lavoro in ciascuno di essi. Ho portato entrambe le configurazioni alla prova con riavvii.

[Dati grezzi](data/paired.csv) · [Medie e contatori](data/paired_summary.csv)
