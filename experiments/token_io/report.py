"""Confronto di velocità e parità su una singola esecuzione completa."""
import json
import sys
from pathlib import Path
from statistics import mean

variants = ('base', 'A', 'B', 'C')
tasks = ('prosa', 'python', 'json', 'copia')


def total(rows, key):
    return sum(r[key] for r in rows)


def tps(rows):
    return total(rows, 'tokens') / total(rows, 'seconds')


def read(path):
    runs = [json.loads(line) for line in Path(path).read_text().splitlines()]
    expected = {(task, rep, v) for task in tasks for rep in (1, 2) for v in variants}
    expected |= {(task, 0, v) for task in tasks for v in ('base', 'A')}
    if len(runs) != len(expected) or {(r['task'], r['round'], r['variant']) for r in runs} != expected:
        raise ValueError("Serie incompleta o duplicata")
    refs = {r['task']: r for r in runs if not r['round'] and r['variant'] == 'base'}
    for r in runs:
        ref = refs[r['task']]
        if len(r['ids']) != r['tokens'] or r['prompt'] != ref['prompt']:
            raise ValueError("Lunghezza incoerente")
        if r['round'] and r['checked'] < min(r['tokens'], ref['tokens']):
            raise ValueError("Controllo dei logit incompleto")
        r['equal'] = (r['ids'], r['finish']) == (ref['ids'], ref['finish'])
        r['different'] = sum(a != b for a, b in zip(r['ids'], ref['ids'])) + abs(r['tokens'] - ref['tokens'])
    return [r for r in runs if r['round']]


def report(rows):
    groups = {v: [r for r in rows if r['variant'] == v] for v in variants}
    print('| Prova | Base | A | B | C |')
    print('|---|---:|---:|---:|---:|')
    for task in (*tasks, 'Totale'):
        values = [tps([r for r in groups[v] if task == 'Totale' or r['task'] == task]) for v in variants]
        print('|', task, '|', f'{values[0]:.2f}', '|', ' | '.join(
            f'{x:.2f} ({100*(x/values[0]-1):+.1f}%)' for x in values[1:]), '|')
    print()
    print('| Variante | Token | Secondi di generazione | Primo token medio (s) | Risposte identiche | Token diversi | Vettori diversi / verificati | Max Δ assoluto |')
    print('|---|---:|---:|---:|---:|---:|---:|---:|')
    for v, subset in groups.items():
        print(f"| {v} | {total(subset,'tokens')} | {total(subset,'seconds'):.3f} | "
              f"{mean(r['ttft'] for r in subset):.3f} | {total(subset,'equal')}/{len(subset)} | "
              f"{total(subset,'different')} | {total(subset,'changed')} / {total(subset,'checked')} | "
              f"{max(r['max_delta'] for r in subset):.7g} |")
    print()
    for v, subset in groups.items():
        rate = [tps([r for r in subset if r['round'] == rep]) for rep in (1, 2)]
        steps = total(subset, 'steps')
        print(f"- {v} ha prodotto {rate[0]:.2f} e {rate[1]:.2f} token/s nei due giri. "
              f"Ha accettato {total(subset,'accepted')}/{total(subset,'drafted')} proposte in {steps} passaggi. "
              f"Tempo medio per passaggio di verifica, {total(subset,'initial_ms')/steps:.3f} ms "
              f"per mixer e proiezioni iniziali, {total(subset,'attention_ms')/steps:.2f} ms "
              f"per i blocchi di attenzione e DeltaNet, {total(subset,'wait_ms')/steps:.2f} ms di attesa SSD.")
    a, c = groups['A'], groups['C']
    print(f"- A ha raggiunto {max(r['max_k'] for r in a)} proposte per passo. "
          f"Accettate {total(a,'copy_ok')}/{total(a,'copy')} per copia e "
          f"{total(a,'template_ok')}/{total(a,'template')} per schemi numerici.")
    print(f"- C ha trovato {total(c,'hits')}/{total(c,'probes')} posizioni in cache. "
          f"Ha evitato del tutto le proiezioni iniziali in {total(c,'full_hits')}/{total(c,'steps')} passaggi.")


if __name__ == '__main__':
    report(read(sys.argv[1]))
