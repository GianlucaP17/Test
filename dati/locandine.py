#!/usr/bin/env python3
"""Costruisce le locandine (sito/loc/*.webp) e sito/extra.json (lingua, paese e temi di ogni film).

Parte dal catalogo già generato da costruisci.py e da una copia dei dati TMDB in formato DuckDB:
https://huggingface.co/datasets/tacman1123/tmdb-movies-2026-nomic (movies-2026.duckdb, 5,6 GB).
Locandine e dati sono di TMDB e dei rispettivi titolari, per uso personale e non commerciale:
per questo i file generati non vanno nel repository.

Le locandine stanno in fogli (una griglia di immagini per file), così la pagina ne scarica poche alla volta:
  sNNN.webp  30 per foglio, 200x300, tutti i film del catalogo e i più noti tra gli altri
  gNN.webp   12 per foglio, 300x450, i film con scheda e i più famosi

Uso: python3 dati/locandine.py movies-2026.duckdb [cartella-temporanea]     (servono duckdb e pillow)
"""
import io, json, os, re, sys, time, urllib.request
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

import duckdb
from PIL import Image

QUI = os.path.dirname(os.path.abspath(__file__))
SITO = os.path.join(QUI, "..", "sito")
TMP = sys.argv[2] if len(sys.argv) > 2 else "/tmp/locandine"
VOTI_GRANDI, VOTI_ALTRI = 400000, 100000

# Tema: espressioni cercate nelle parole chiave inglesi di TMDB (parola intera).
TEMI = {
    "rapina": "heist|bank robbery|robbery|bank robber|armored car|bank heist|jewel thief|jewelry heist|thief|thieves|robber",
    "truffa": "con artist|con man|scam|swindle|swindler|fraud|con|impostor|imposter|confidence trick|hustler",
    "tempo": "time travel|time loop|time machine|time paradox|alternate timeline|time|changing the past or future|time warp|time manipulation",
    "spazio": "space|outer space|astronaut|space travel|space mission|spacecraft|mars|space opera|spaceship|space station|nasa|black hole",
    "mente": "dream|dreams|amnesia|memory loss|memory|simulated reality|virtual reality|alternate reality|subconscious|schizophrenia|hallucination|parallel universe|parallel world|mind control|mental illness|unreliable narrator|surreal|surrealism|existentialism|identity|multiverse|dual identity|split personality|mindfuck",
    "svolta": "plot twist|twist ending|twist|surprise ending|nonlinear timeline|whodunit",
    "vera": "based on true story|biography|based on memoir or autobiography|historical figure|true story|biographical|docudrama|based on real events|real life",
    "soldi": "wall street|stockbroker|entrepreneur|businessman|business|banker|finance|stock market|capitalism|greed|corporate|corporation|billionaire|wealth|millionaire|financial crisis|start-up|money|rise and fall|ambition|bank|investor|economics",
    "crimine": "mafia|gangster|organized crime|mobster|drug cartel|drug dealer|cartel|mob boss|yakuza|triad|gang|crime boss|drug trafficking|drug lord|crime family|gang war|italian mafia|irish mob|drug smuggling|underworld|street gang",
    "polizia": "police|detective|fbi|undercover|undercover cop|police corruption|corrupt cop|swat team|police officer|cop|investigation|dea|policeman|police detective|murder investigation|police procedural|los angeles police department (lapd)",
    "vendetta": "revenge|vengeance|vigilante|avenge|personal revenge|vigilante justice",
    "spie": "spy|cia|espionage|secret agent|mi6|kgb|assassin|conspiracy|secret service|mossad|hitman|government agent|british secret service",
    "guerra": "war|world war ii|world war i|vietnam war|iraq war|soldier|soldiers|military|afghanistan war (2001-2021)|army|holocaust (shoah)|navy seal|d-day|civil war|u.s. army|u.s. marine|nazi",
    "carcere": "prison|prisoner|prison escape|jail|death row|prison cell|prison guard|convict|incarceration|ex-con|maximum security prison",
    "killer": "serial killer|serial murder|psychopath|sociopath|psychopathic killer",
    "sopravvivenza": "survival|stranded|disaster|natural disaster|survivor|post-apocalyptic future|shipwreck|apocalypse|isolation|dystopia|wilderness|trapped|desert island",
    "sport": "sports|sport|boxing|boxer|american football|racing|basketball|formula one|formula 1|baseball|race car driver|football (soccer)|soccer|car race|wrestling|martial arts tournament|underdog|mixed martial arts|ice hockey|golf|tennis|athlete|coach",
    "musica": "music|band|musician|drummer|jazz|rapper|rock band|singer|rock 'n' roll|pop star|pianist|songwriter|concert|musical|hip-hop",
    "tribunale": "courtroom|lawyer|trial|jury|courtroom drama|attorney|court|legal drama|law firm|court case",
    "scuola": "high school|college|teenager|coming of age|teen movie|high school student|university|prom|fraternity|loss of virginity|campus|teenage boy|teen comedy|graduation|sorority",
    "festa": "bachelor party|party|drunkenness|las vegas|wild party|hangover|house party|alcohol|binge drinking|male friendship|buddy|buddy comedy|stoner|vacation",
    "famiglia": "family|dysfunctional family|father son relationship|father daughter relationship|sibling relationship|brother brother relationship|family relationships|family drama|parent child relationship|mother son relationship|mother daughter relationship|brother sister relationship|funeral|parenthood|grief|single father|divorce|sister sister relationship",
    "amore": "love|romance|romcom|falling in love|wedding|love affair|love triangle|romantic|new love|soulmates|romantic comedy|marriage|unrequited love|first love",
    "tecnologia": "artificial intelligence|a.i.|robot|hacker|hacking|computer|internet|social network|social media|android|technology|cyberpunk|scientist|computer programmer|inventor|virtual world|silicon valley|genius|mathematician|mathematics",
    "viaggio": "road trip|road movie|journey|travel|backpacker|cross country",
    "supereroi": "superhero|marvel cinematic universe (mcu)|dc universe (dcu)|based on comic|dc extended universe (dceu)|super power|supervillain|superhero team",
}
RE = {k: set(v.split("|")) for k, v in TEMI.items()}
PAESI = {"United States of America": "US", "United States": "US", "Hong Kong SAR China": "HK", "United Kingdom": "GB", "Italy": "IT", "France": "FR", "Spain": "ES", "Germany": "DE",
         "Japan": "JP", "South Korea": "KR", "India": "IN", "Canada": "CA", "Australia": "AU", "Ireland": "IE", "China": "CN",
         "Hong Kong": "HK", "Denmark": "DK", "Sweden": "SE", "Norway": "NO", "Argentina": "AR", "Brazil": "BR", "Mexico": "MX"}


def scarica(x):
    percorso, misura, dest = x
    if not os.path.exists(dest):
        for giro in range(4):
            try:
                r = urllib.request.Request(f"https://image.tmdb.org/t/p/{misura}{percorso}", headers={"User-Agent": "poster-builder/1.0"})
                dati = urllib.request.urlopen(r, timeout=20).read()
                open(dest, "wb").write(dati)
                break
            except Exception as err:
                if giro == 3:
                    print("saltata", percorso, err)
                time.sleep(1 + giro)
    return dest


def foglio(x):
    nome, immagini, col, larg, qual = x
    alt, righe = larg * 3 // 2, {6: 5, 4: 3}[col]  # sempre intero: la pagina calcola la posizione in percentuale
    f = Image.new("RGB", (col * larg, righe * alt), "#5a070c")
    for k, p in enumerate(immagini):
        try:
            im = Image.open(p).convert("RGB")
        except Exception:
            continue
        # riempie il riquadro 2:3 tagliando l'eccesso
        w, h = im.size
        if w / h > 2 / 3:
            q = round(h * 2 / 3); im = im.crop(((w - q) // 2, 0, (w - q) // 2 + q, h))
        elif w / h < 2 / 3:
            q = round(w * 3 / 2); im = im.crop((0, (h - q) // 2, w, (h - q) // 2 + q))
        f.paste(im.resize((larg, alt), Image.LANCZOS), (k % col * larg, k // col * alt))
    f.save(os.path.join(SITO, "loc", nome), "WEBP", quality=qual, method=6)
    return os.path.getsize(os.path.join(SITO, "loc", nome))


def main():
    cat = json.load(open(os.path.join(SITO, "catalogo.json")))
    altri = [v for v in json.load(open(os.path.join(SITO, "voti.json"))) if v[6] >= VOTI_ALTRI]
    schede = json.load(open(os.path.join(SITO, "scelte.json")))
    ordine = [c["i"] for c in cat] + [v[0] for v in altri]
    q = "select imdb_id, poster_path, original_language, production_countries, keywords from movies where imdb_id in (select unnest(?)) order by vote_count"
    tm = {r[0]: r[1:] for r in duckdb.connect(sys.argv[1], read_only=True).execute(q, [ordine]).fetchall()}
    con = [i for i in ordine if i in tm and tm[i][0]]
    umore = {s["i"]: (s["u"][0], n) for n, s in enumerate(schede)}
    famosi = [c["i"] for c in cat if c["n"] >= VOTI_GRANDI and "Horror" not in c["g"] and c["i"] not in umore]
    grandi = [i for i in sorted(umore, key=umore.get) + famosi if i in tm and tm[i][0]]

    os.makedirs(os.path.join(SITO, "loc"), exist_ok=True)
    os.makedirs(TMP, exist_ok=True)
    file = lambda i, m: os.path.join(TMP, f"{i}-{m}.jpg")
    lavori = [(tm[i][0], "w185", file(i, "w185")) for i in con] + [(tm[i][0], "w342", file(i, "w342")) for i in grandi]
    with ThreadPoolExecutor(24) as p:
        list(p.map(scarica, lavori))
    piccoli, grossi = {}, {}
    fogli = []
    for l, per, col, m, larg, qual, pre, dove in ((con, 30, 6, "w185", 200, 55, "s%03d", piccoli), (grandi, 12, 4, "w342", 300, 60, "g%02d", grossi)):
        for k in range(0, len(l), per):
            nome = pre % (k // per)
            fogli.append((nome + ".webp", [file(i, m) for i in l[k:k + per]], col, larg, qual))
            for n, i in enumerate(l[k:k + per]):
                dove[i] = [k // per, n]
    with ProcessPoolExecutor(4) as p:
        peso = sum(p.map(foglio, fogli))

    righe = []
    for i in ordine:
        if i not in tm:
            continue
        _, lingua, paesi, chiavi = tm[i]
        chiavi = {x.strip().lower() for x in (chiavi or "").split("|")}
        temi = [k for k, v in RE.items() if v & chiavi]
        paesi = [PAESI.get(x.strip(), "XX") for x in re.split(r"[|,]", paesi or "") if x.strip()][:3]
        righe.append([i, *piccoli.get(i, (-1, 0)), *grossi.get(i, (-1, 0)), lingua or "", " ".join(dict.fromkeys(paesi)), " ".join(temi)])
    with open(os.path.join(SITO, "extra.json"), "w", encoding="utf-8") as f:
        f.write("[\n" + ",\n".join(json.dumps(r, ensure_ascii=False, separators=(",", ":")) for r in righe) + "\n]\n")
    print(len(con), "locandine,", len(grandi), "anche grandi,", len(fogli), "fogli,", round(peso / 1e6, 1), "MB")


if __name__ == "__main__":
    main()
