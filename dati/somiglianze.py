#!/usr/bin/env python3
"""Costruisce sito/simili.json e sito/simili-altri.json: i dati con cui la pagina trova i film simili a uno.

Per ogni film: le parole chiave di TMDB (tradotte e raggruppate con parole.txt), chi l'ha scritto e un riassunto
numerico della trama (32 numeri). Il primo file copre il catalogo, il secondo gli altri film con almeno 5.000 voti.
Serve la stessa copia dei dati TMDB di locandine.py; anche questi file generati non vanno nel repository.

Uso: python3 dati/somiglianze.py movies-2026.duckdb     (servono duckdb e numpy)
"""
import base64, collections, json, math, os, re, sys

import duckdb
import numpy as np

QUI = os.path.dirname(os.path.abspath(__file__))
SITO = os.path.join(QUI, "..", "sito")
DIM, MIN_VOTI = 32, 5000
# Parole che descrivono il tono o la produzione del film, non di cosa parla.
VUOTE = set("""based on novel or book|duringcreditsstinger|aftercreditsstinger|woman director|sequel|remake|voiceover|epic|dark|1940s
complex|based on true story|biography|independent film|based on play or musical|based on young adult novel|based on movie|based on tv series
thoughtful|intense|dramatic|suspenseful|inspirational|awestruck|admiring|hilarious|amused|provocative|bold|excited|comforting|playful|casual
serious|cheerful|hopeful|romantic|sentimental|tense|audacious|anxious|angry|critical|lighthearted|whimsical|ambiguous|earnest|powerful|sincere
cautionary|gentle|familiar|frantic|disrespectful|assertive|antagonistic|foreboding|horrified|bewildered|melodramatic|loving|grand|exuberant
joyous|joyful|compassionate|appreciative|euphoric|relaxed|straightforward|nervous|frightened|aggressive|callous|cruel|commanding|cynical
desperate|depressing|defiant|derisive|detached|direct|distressing|dubious|egotistical|embarrassed|empathetic|enchant|enthusiastic|flamboyant
flippant|foolish|formal|harsh|hopeless|incredulous|indifferent|informative|inflammatory|instructive|introspective|irreverent|matter of fact
mean spirited|meditative|mischievous|mocking|ominous|optimistic|outraged|persuasive|pessimistic|pretentious|ridiculous|ridicule|sarcastic
sardonic|scathing|sympathetic|tragic|understated|urgent|vibrant|wistful|witty|zany|satirical|factual|clinical|authoritarian|adoring|accusatory
absurd|apathetic|arrogant|approving|baffled|belittling|celebratory|conceited|condescending|conformist|contemptuous|cliché|ghoulish|demeaning
disgusted|disheartening|candid|impassioned|reverent|vindictive|exhilarated|reflective|somber|shocking|affectation|nostalgic|wonder|bravery
macabre|mysterious|villain|hero|murder|relationship|explosion|flashback|reboot|spin off|prequel|live action remake|black and white""".replace("\n", "|").split("|"))


def dizionario():
    concetto, nomi = {}, []
    for riga in open(os.path.join(QUI, "parole.txt"), encoding="utf-8"):
        if riga[0] == "#" or " = " not in riga:
            continue
        nome, parole = riga.strip().split(" = ", 1)
        for p in parole.split("|"):
            assert p not in concetto, f"parola ripetuta: {p}"
            concetto[p] = len(nomi)
        nomi.append(nome)
    return concetto, nomi


def main():
    leggi = lambda n: json.load(open(os.path.join(SITO, n), encoding="utf-8"))
    cat = [(c["i"], c["g"], c.get("r", "")) for c in leggi("catalogo.json")]
    altri = [(v[0], v[8], v[9]) for v in leggi("voti.json") if v[6] >= MIN_VOTI]
    film = cat + altri
    n, nc = len(film), len(cat)
    q = "select imdb_id, keywords, writers, embedding, original_language from movies where imdb_id in (select unnest(?)) order by vote_count"
    tm = {r[0]: r[1:] for r in duckdb.connect(sys.argv[1], read_only=True).execute(q, [[f[0] for f in film]]).fetchall()}

    # parole chiave: prima i concetti tradotti, poi le altre (solo se le ha più di un film)
    concetto, nomi = dizionario()
    righe = []
    for f in film:
        r = []
        for p in ((tm.get(f[0]) or ("",))[0] or "").split("|"):
            p = p.strip()
            if p and p not in VUOTE:
                k = concetto.get(p, p)
                if r.count(k) < 3:  # un concetto ripetuto con parole diverse conta di più
                    r.append(k)
        righe.append(r)
    quanti = collections.Counter(k for r in righe for k in set(r))
    incat = collections.Counter(k for r in righe[:nc] for k in set(r))
    num = {k: k for k in range(len(nomi))}
    for k, _ in quanti.most_common():
        if isinstance(k, str) and quanti[k] > 1 and incat[k]:
            num[k] = len(num)
    peso = [0] * len(num)
    for k, j in num.items():
        peso[j] = round(100 * math.log(n / max(1, quanti[k])) * (1 if isinstance(k, int) else .7))

    # chi l'ha scritto: solo chi ha almeno due film nel catalogo
    nomi_di = lambda s: [x.strip() for x in re.split(r"[|,]", s or "") if x.strip()]
    scritto = [nomi_di((tm.get(f[0]) or (0, ""))[1]) for f in film]
    autori = [a for a, k in collections.Counter(a for r in scritto[:nc] for a in dict.fromkeys(r)).most_common() if k > 1]
    na = {a: j for j, a in enumerate(autori)}

    # trama: i vettori ridotti a 32 numeri interi
    E = np.zeros((n, 768), np.float32)
    for k, f in enumerate(film):
        t = tm.get(f[0])
        if t and t[2] is not None:
            E[k] = t[2]
    pieni = E.any(1)
    E[pieni] -= E[pieni].mean(0)
    E /= np.maximum(np.linalg.norm(E, axis=1, keepdims=True), 1e-6)
    R = E @ np.linalg.svd(E[:nc], full_matrices=False)[2][:DIM].T
    R = np.round(R / np.maximum(np.abs(R).max(1, keepdims=True), 1e-6) * 127).astype(np.int8)

    lingua = [(tm.get(f[0]) or (0, 0, 0, ""))[3] or "" for f in film]
    generi = collections.Counter(g for f in film for g in f[1].split(",") if g)
    def scrivi(nome, a, b, extra):
        d = {**extra, "i": [int(f[0][2:]) for f in film[a:b]], "k": [sorted(num[k] for k in r if k in num) for r in righe[a:b]],
             "s": [[na[x] for x in dict.fromkeys(r) if x in na] for r in scritto[a:b]], "l": {j: x for j, x in enumerate(lingua[a:b]) if x and x != "en"},
             "v": base64.b64encode(R[a:b].tobytes()).decode()}
        p = os.path.join(SITO, nome)
        json.dump(d, open(p, "w", encoding="utf-8"), ensure_ascii=False, separators=(",", ":"))
        print(nome, b - a, "film,", os.path.getsize(p) // 1024, "KB")
    scrivi("simili.json", 0, nc, {"nomi": nomi, "peso": peso, "autori": autori,
                                  "generi": {g: round(math.log(n / k) + .25, 2) for g, k in generi.items()}})
    scrivi("simili-altri.json", nc, n, {})


main()
