# Tre esperimenti sulla generazione di Asterism

**Il filtro SSD è il primo candidato che porterei in Asterism.** Aggiunto alla base sperimentale, riduce le letture di esperti in verifica del 38,33% e accelera la generazione su 9 richieste su 10. Il miglior risultato aggregato è quello del filtro abbinato alla terza proposta. Insieme guadagnano il 5,93% sulla base sperimentale e l'11,17% sull'originale. Contando anche il prompt, le dieci risposte richiedono il 3,88% di tempo in meno rispetto alla base sperimentale. Lascerei la terza proposta opzionale. In questa fase i prototipi erano separati dal motore di produzione.

**Aggiornamento dopo la verifica indipendente.** La [controprova della terza proposta](THIRD.md) misura +1,33% rispetto al filtro da solo, con intervallo al 95% da −1,61% a +4,14%. Nel motore è entrato il profilo P, con un massimo automatico di due proposte. I risultati sotto riportano lo studio esplorativo precedente.

## Prima serie

Sei richieste diverse, 48 token per risposta. O è il motore originale. A è la combinazione A+B+C dello [studio precedente](../verify/README.md), con bozza ridotta, rotazione dei buffer e seconda proposta condizionale. Ogni riga successiva aggiunge ad A gli interventi indicati. Tutti usano il modello principale completo.

| Profilo | Intervento | Token/s | Scarto da A | Più veloce di A | MB/token in verifica |
|---|---|---:|---:|---:|---:|
| O | Originale | 9,96 | −5,72% | 0/6 | 97,37 |
| A | Base A+B+C | 10,57 | — | — | 101,25 |
| S | Massimo 8.192 candidati | 10,41 | −1,53% | 2/6 | 105,45 |
| V | Massimo 16.384 candidati | 10,41 | −1,55% | 3/6 | 105,24 |
| T | Terza proposta condizionale | 10,81 | +2,31% | 3/6 | 103,84 |
| P | Anticipi SSD selettivi | **11,20** | **+5,98%** | **6/6** | **64,46** |
| X | 16.384 e terza proposta | 10,11 | −4,35% | 0/6 | 109,27 |
| Z | 16.384 e filtro SSD | 10,61 | +0,40% | 3/6 | 66,94 |
| Y | Terza proposta e filtro SSD | 10,93 | +3,39% | 4/6 | 66,07 |
| F | Tutte e tre con limite 16.384 | 10,25 | −2,98% | 2/6 | 68,98 |

### Perché le idee si comportano diversamente

1. **Meno candidati nella bozza.** Scendendo da 67.223 a 6.630 o 14.714 candidati medi, il tempo della proiezione finale della bozza scende da 3,05 a 1,66 o 1,81 ms. Il modello accetta però il 68,7% o 67,6% delle proposte contro il 73,7% di A. Per gli stessi 288 token servono 134 o 135 verifiche invece di 126. Il risparmio locale viene assorbito dal lavoro aggiuntivo.
2. **Terza proposta.** In T passano 23 terze proposte su 34. Le verifiche scendono da 126 a 120, ma ciascuna può richiedere più calcolo. Nel problema di calcolo passano 5 proposte su 5 e la velocità cresce del 10,96%. Nel racconto ne passa 1 su 6 e la velocità cala del 2,74%. La fiducia nella seconda proposta è un indicatore imperfetto per la terza.
3. **Letture anticipate selettive.** Il filtro evita di richiedere in anticipo gli esperti che storicamente vengono usati meno spesso. Le letture di esperti durante la verifica calano del 36–37% in tutte e quattro le coppie comparabili. Il tempo di attesa sale da 5,14 a 6,31 ms/token fra A e P. In alcuni casi il motore deve aspettare un esperto che avrebbe potuto caricare prima. Le decisioni sulle proposte restano uguali. Il tempo totale dipende anche dal carico della macchina, quindi la riduzione dei byte non equivale a un pari guadagno di velocità.

[Grezzi](data/screen.csv) · [Statistiche](data/screen_summary.csv) · [Per richiesta](data/screen_pairs.csv) · [Confronti a parità delle altre opzioni](data/screen_effects.csv)

## Conferma su quattro richieste nuove

Ogni profilo sperimentale ha occupato tutte e quattro le posizioni dopo l'originale. Le risposte sono limitate a 80 token.

| Richiesta | Originale | Base A | Terza T | Filtro P | Terza e filtro Y | Scarto Y da A |
|---|---:|---:|---:|---:|---:|---:|
| Viaggio a Torino | 8,79 | 8,74 | 9,54 | 9,40 | 10,14 | +15,94% |
| Correzione Python | 9,50 | 9,00 | 9,31 | 9,30 | 9,96 | +10,67% |
| Racconto sul violino | 8,58 | 8,52 | 7,97 | 8,66 | 8,90 | +4,52% |
| Problema sui treni | 8,99 | 11,55 | 12,20 | 10,92 | 11,60 | +0,51% |
| **Token/s complessivi** | **8,95** | **9,31** | **9,53** | **9,50** | **10,06** | **+8,04%** |

La classifica è cambiata. Il solo filtro era il più veloce nella prima serie. Su questi quattro testi Y vince su P quattro volte. Su 32 terze proposte ne passano 25, di cui 16 nello stesso problema sui treni. Il guadagno su quel problema rispetto ad A è appena lo 0,51%. Una proposta accettata evita lavoro futuro, ma ha comunque un costo di preparazione e verifica. Con il prompt incluso, la durata media passa da 12,16 a 11,56 secondi.

[Grezzi](data/confirm.csv) · [Statistiche](data/confirm_summary.csv) · [Per richiesta](data/confirm_pairs.csv) · [Effetti delle due modifiche](data/confirm_effects.csv)

## Risultato complessivo

Sommo i tempi delle dieci richieste di velocità, per 608 token a profilo. Le richieste più lunghe pesano di più. I valori assoluti delle due serie differiscono e il confronto rilevante è fra varianti eseguite sulle stesse richieste.

| Profilo | Token/s | Scarto da A | Più veloce di A | Verifiche | MB/token | Tempo totale con prompt |
|---|---:|---:|---:|---:|---:|---:|
| O · Originale | 9,40 | −4,71% | 3/10 | 338 | 99,04 | 95,01 s |
| A · Base A+B+C | 9,87 | — | — | 289 | 105,77 | 91,70 s |
| T · Terza proposta | 10,10 | +2,34% | 6/10 | 269 | 106,61 | 90,04 s |
| P · Filtro SSD | 10,24 | +3,73% | 9/10 | 289 | 65,23 | 89,47 s |
| Y · Terza proposta e filtro | **10,45** | **+5,93%** | **8/10** | 269 | 65,62 | 88,14 s |

Rispetto ad A, il 95% centrale delle variazioni ricampionate per richiesta va da +2,02% a +9,80% per Y. Il margine di Y sul solo P è +2,12%, con un intervallo da −1,81% a +5,11%. Non emerge ancora un vantaggio sicuro della terza proposta sul filtro da solo. O è stato eseguito sempre per primo come riferimento numerico. La cache iniziale era uguale per tutti, ma possono esserci effetti di ordine e carico. Ogni richiesta ha una sola misurazione per profilo.

[Aggregati](data/pooled.csv) · [Metodo, configurazioni e riproduzione](METHOD.md)

## Fedeltà delle risposte

Le 92 generazioni comprendono 12 riferimenti e 80 confronti. In totale 648 posizioni di riferimento hanno dato luogo a 4.072 confronti fra posizioni emesse, ripetizioni incluse. Tutti gli ID e i byte del testo coincidono. Su 1.011.159.040 punteggi del modello principale verificati non è cambiato neanche un bit. Questo risultato riguarda la generazione deterministica su questa macchina e su questi prompt. Le dieci prove di velocità sono prefissi, le due prove seguenti sono arrivate alla fine naturale della risposta.

- **Pacchi.** Tutti i sei profili esaminati rispondono «C A C D». La risposta corretta è «B A C D». Il modello sbaglia il totale di 4 + 8 + 5 = 17 kg, scegliendo 19. Nessun errore aggiuntivo sulle altre tre domande.
- **Volo.** I sei profili producono «La nebbia ritarda il volo per Bari alle 13:15 dal gate B7, anziché alle 11:30 dal gate A4.» La frase conserva causa, destinazione, orario e gate aggiornati entro le 25 parole richieste.

I test escludono un peggioramento osservabile sui contenuti confrontati. Restano da verificare il campionamento a temperatura positiva, le risposte lunghe e il comportamento durante sessioni multigiro con cache in evoluzione.

[Testi di riferimento e numero di corrispondenze](data/texts.csv) · [Risposte complete e dati grezzi](data/quality.csv)
