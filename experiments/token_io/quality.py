"""Confronta risposte complete con risultati prestabiliti e con il riferimento."""
import json
import sys
from pathlib import Path

expected = {
    'calcolo': '427',
    'ordine': [-8, -3, 0, 2, 2, 17, 31],
    'estrazione': {'codice': 'AZ-71', 'quantita': 12, 'citta': 'Torino'},
    'trascrizione': 'Alle 07:45, il treno regionale per Parma parte dal binario 6. Il viaggio dura 52 minuti.',
}


def correct(task, text):
    value = expected[task]
    text = text.strip()
    if isinstance(value, str):
        return text == value
    try:
        # Ignore JSON whitespace and key order, preserve integer types and duplicates in lists.
        return json.dumps(json.loads(text), sort_keys=True) == json.dumps(value, sort_keys=True)
    except ValueError:
        return False


def report(path):
    data = [json.loads(line) for line in Path(path).read_text().splitlines()]
    runs = {(r['variant'], r['task']): r for r in data}
    variants = ('base', 'A', 'B', 'C')
    if len(data) != len(runs) or set(runs) != {(v, t) for t in expected for v in variants}:
        raise ValueError('Serie incompleta o duplicata')
    print('| Variante | Risposte complete | Corrette | Identiche alla base | Vettori diversi / verificati |')
    print('|---|---:|---:|---:|---:|')
    for v in variants:
        complete = passed = same = different = checked = 0
        for t in expected:
            item, ref = runs[v, t], runs['base', t]
            done = item['finish'] == 'stop'
            complete += done
            passed += done and correct(t, item['text'])
            same += (item['ids'], item['finish']) == (ref['ids'], ref['finish'])
            different += item['changed']
            checked += item['checked']
            if v != 'base' and item['checked'] < min(item['tokens'], ref['tokens']):
                raise ValueError('Vettori mancanti')
        logits = f'{different} / {checked}' if v != 'base' else 'riferimento'
        print(f'| {v} | {complete}/4 | {passed}/4 | {same}/4 | {logits} |')


if __name__ == '__main__':
    report(sys.argv[1])
