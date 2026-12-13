"""Write model prompts only. Expected MC answers are deliberately excluded."""
import json
from pathlib import Path

orders = [line.split('\t')[1] for line in Path('speed.tsv').read_text().splitlines()[1:]]
assert all(sorted(x[i] for x in orders)==sorted('0123401234') for i in range(5))
forced = [
    ('ferrovia','Perché nelle rotaie e nei ponti si prevedono giunti di dilatazione? Spiegalo con parole semplici.',
     "Quando la temperatura aumenta, il metallo si dilata. Se la struttura fosse completamente bloccata, la dilatazione produrrebbe forze interne capaci di deformarla. I giunti lasciano un piccolo spazio per consentire questi movimenti senza danneggiare la struttura o i suoi appoggi."),
    ('costi','Ho 18 scatole con 24 matite ciascuna. Le distribuisco in parti uguali a 16 classi. Quante matite riceve ogni classe? Spiega il calcolo.',
     "In totale ci sono 18 × 24 = 432 matite. Dividendo il totale per le 16 classi si ottiene 432 ÷ 16 = 27. Ogni classe riceve quindi 27 matite. Per verificare, basta moltiplicare nuovamente 27 per 16."),
    ('database','What is a transaction in a relational database? Give an example.',
     "A transaction groups several operations into a single unit of work. For example, transferring money between two accounts involves subtracting an amount from one balance and adding it to the other. If either update fails, the transaction can roll back both changes so that the balances remain consistent."),
    ('algoritmo','Spiega perché una ricerca binaria è veloce e quando funziona.',
     "La ricerca binaria richiede che gli elementi siano ordinati. A ogni passo confronta il valore cercato con quello al centro dell’intervallo. Se sono diversi, può escludere una delle due metà e ripetere la ricerca nella parte rimasta. Per questo il numero di confronti cresce lentamente.")
]
opened = [
    ('riassunto','Riassumi in una sola frase di massimo 30 parole, mantenendo data, causa, nuova sede e orario. La gara del 12 maggio è stata spostata per pioggia dal Parco Nord al Palazzetto Blu. La partenza rimane alle 9.'),
    ('sql','SQLite. Tabella vendite(cliente TEXT, importo INTEGER). Scrivi solo la query SQL che restituisce cliente e totale di ciascun cliente con totale maggiore di 100, ordinati per totale decrescente e poi cliente crescente.'),
    ('sconto','Prima un negozio aumenta il prezzo di 80 euro del 25%, poi sconta il risultato del 20%. In massimo 25 parole spiega quanto si paga, mostrando entrambi i calcoli.'),
    ('spiega','Perché vediamo il lampo prima di udire il tuono? Rispondi a una bambina in una sola frase di massimo 25 parole.'),
]
with open('quality.tsv','w') as f:
    for name,prompt,answer in forced:
        print(name,'all',48,prompt,answer,sep='\t',file=f)
    for i,(name,answer,questions) in enumerate(json.load(open('qa.json'))):
        prompt="Rispondi alle quattro domande in ordine. Scrivi solo quattro lettere maiuscole separate da spazi, senza numeri né spiegazioni. " + ' '.join(f'{j+1}) {q}' for j,q in enumerate(questions))
        print(name,orders[i],18,prompt,sep='\t',file=f)
    for i,(name,prompt) in enumerate(opened):
        print(name,orders[-1-i],96,prompt,sep='\t',file=f)
