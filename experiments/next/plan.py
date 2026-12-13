from pathlib import Path
texts = [
("acqua","Perché una bottiglia fredda si copre di goccioline quando esce dal frigorifero? Spiega il fenomeno a uno studente con un piccolo esperimento e un esempio."),
("ricerca","In Python, scrivi una funzione che identifichi il primo intervallo libero di almeno 30 minuti in un calendario. Includi tre test e spiega come gestisci le sovrapposizioni."),
("spesa","Un negozio vende 35 libri a 12 euro ciascuno e altri 18 libri a 15 euro. Il 20% dell'incasso viene devoluto alla biblioteca. Spiega tutti i passaggi per trovare quanto rimane al negozio e verifica il risultato."),
("racconto","Scrivi una scena di almeno 200 parole. È il primo giorno di lavoro di un guardiano di un faro sul lago e dalla finestra scorge una barca senza remi. Comincia direttamente dalla scena."),
("english","Explain why a database query can become slower after adding an index. Give three examples and show how to investigate a slow query."),
("progetto","Lavoro con cinque colleghi da città diverse. Proponi un piano pratico per ridurre le riunioni senza perdere il coordinamento, con esempi di orari e responsabilità.")]
order='ASVTPXZYF'
orders=[order[j:]+order[:j] for j in (0,3,6)]
orders += [o[::-1] for o in orders[::-1]]
with Path('screen.tsv').open('w') as f:
    for (n,t),o in zip(texts,orders):
        print(n,'O'+o,48,t,sep='\t',file=f)
