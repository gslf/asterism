# Verifica della terza proposta condizionale

**Decisione** — La modalità automatica si ferma a due proposte. L'opzione manuale preesistente `--spec-k 3` continua a chiedere una profondità fissa.

## Confronto

Sul Core Ultra 7 265U con Qwen3.8-Flash-Next Q4Q8 ho misurato l'aggiunta della terza proposta alla configurazione scelta per Asterism. Le due varianti condividono la proiezione dinamica da 65.536 righe più al massimo 4.096 ID recenti, la rotazione dello stato DeltaNet, la seconda proposta con margine di almeno 1,8 e il filtro delle letture SSD. I dettagli delle soglie e del filtro sono nel [metodo](METHOD.md).

Il piano comprende dieci prompt nuovi di 96 token generati ciascuno, a temperatura zero. Dopo il riferimento originale ogni richiesta usa P–Y–Y–P oppure Y–P–P–Y. Cinque richieste seguono ciascun ordine. P ammette fino a due proposte, Y fino a tre. Prima di ogni esecuzione il programma ripristina gli stessi 13.148 esperti nei medesimi slot, la cronologia della cache e lo stato casuale. Il ripristino resta fuori dai tempi.

| Metrica | P · fino a due | Y · fino a tre |
|---|---:|---:|
| Decodifica, token/s | 11,302 | 11,453 |
| Tempo per i dieci prompt e le risposte, media dei giri | 113,16 s | 112,18 s |
| Passaggi di verifica per giro | 410 | 371 |
| Proposte totali per giro | 699 | 779 |
| Proposte accettate per giro | 545 | 587 |
| Letture di esperti in verifica, MB/token | 63,46 | 65,22 |

Il motore accetta 102 terze proposte su 146 per giro. Y risparmia 39 verifiche, ma prepara complessivamente 80 proposte in più. Il guadagno medio sulla generazione è **+1,33%**. Includendo il prompt si risparmia **lo 0,86% del tempo**. Il riferimento originale raggiunge 9,934 token/s. Il vantaggio di P sull'originale (+13,77%) è indicativo perché l'originale è sempre misurato per primo e una sola volta per testo. I tempi sono quelli dei prototipi strumentati.

## Criterio di decisione

I criteri fissati prima di completare le prove richiedevano una crescita di almeno il 2% in decodifica, un guadagno in entrambi i giri, l'intervallo centrale al 95% interamente positivo e l'uguaglianza dei punteggi. I due giri danno +0,80% e +1,87%. Il ricampionamento di 10.000 insiemi di richieste appaiate, con le repliche mediate per testo, restituisce **da −1,61% a +4,14%**. Il test bilaterale che inverte i segni delle dieci differenze di durata in tutti i 1.024 modi possibili dà p = 0,406. Il campione rimane piccolo.

Y vince su otto richieste, con una mediana del +1,76%. Due regressioni si ripetono in entrambi i giri, il generatore Python (−7,38%) e il problema dei percorsi (−5,89%). Il caso migliore, memoria virtuale su Linux (+8,96%), varia da +0,14% a +18,32% tra i giri.

## Qualità

Le 50 generazioni comprendono 10 riferimenti e 40 confronti. Tra le 3.840 posizioni confrontate incluse le ripetizioni, tutti i token, i byte di testo e i 953.548.800 punteggi del modello principale coincidono bit per bit. Le posizioni di riferimento distinte sono 960. Sono prefissi a lunghezza fissa. Il test controlla la fedeltà all'originale e non valuta la correttezza assoluta delle risposte.

## Riproduzione

Dalla directory `experiments/next` il primo comando ricalcola le statistiche. Il secondo ripete le generazioni con il prototipo e sovrascrive i risultati. La compilazione di laboratorio usa i sorgenti della revisione c6834f1 estratti da Git in `build/next`, conservando separato il motore corrente.

```bash
python3 third.py
bash run.sh third
```

Per ripetere i dieci prompt con gli oggetti effettivi del motore corrente, eseguire i comandi seguenti. La verifica confronta gli ID e il motivo di arresto con O, quindi il conteggio di proposte, accettazioni e passaggi con la variante selezionata. Questa ripetizione serve per la correttezza, senza confrontare i tempi a cache diversa.

```bash
make -C ../.. asterism build/test_spec
make ../../build/next/release
bash seed.sh
../../build/next/release <third.tsv >data/replay.csv
python3 check_release.py
```

[Piano](third.tsv) · [Dati grezzi](data/third.csv) · [Per richiesta](data/third_pairs.csv) · [Statistiche](data/third_summary.csv) · [Ripetizione sul motore integrato](data/release_checked.csv)

## Esito dopo l'integrazione

Il motore ricompilato ha riprodotto i 960 token di riferimento e, richiesta per richiesta, gli stessi conteggi di P (699 proposte, 545 accettate, 410 verifiche). La suite `make test` è passata alla ripetizione completa dopo un errore 404 nel test del server simulato. Il [test sul modello reale](../../tests/test_spec.c) ha verificato il ripristino degli stati confrontando tutti i punteggi per otto posizioni con l'esecuzione sequenziale. Ha verificato anche le profondità manuali, la generazione senza proposte, la modalità automatica, una risposta a temperatura 0,7 con seme fisso e il riuso del prefisso dopo un'interruzione. Il test a temperatura positiva confronta la modalità automatica con una proposta fissa, su un solo esempio.
