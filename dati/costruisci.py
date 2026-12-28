#!/usr/bin/env python3
"""Costruisce sito/catalogo.json, sito/scelte.json e sito/voti.json.

Unisce le schede scritte a mano (scelte-*.txt e simili.txt) ai dataset ufficiali IMDb
(https://developer.imdb.com/non-commercial-datasets/, solo uso personale).
I file generati contengono dati IMDb e per questo non vanno nel repository.

Uso: python3 dati/costruisci.py [cartella-temporanea]
"""
import datetime, email.utils, glob, json, os, subprocess, sys, urllib.request
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

QUI = os.path.dirname(os.path.abspath(__file__))
SITO = os.path.join(QUI, "..", "sito")
TMP = sys.argv[1] if len(sys.argv) > 1 else "/tmp/imdb"
BASE = "https://datasets.imdbws.com/"
FILE = ["title.ratings", "title.basics", "title.akas", "title.crew", "title.principals", "name.basics"]

VOTO_MIN, ANNO_MIN = 6.5, 1990
VOTI_RICERCA = 1000  # "Che voto ha?" trova ogni film, di qualunque anno e voto, con almeno questi voti
# Commedie e film italiani con pochi voti internazionali, che i filtri taglierebbero.
ITALIANI = set("""tt0115899 tt0122648 tt0135007 tt0166556 tt0169164 tt0252985 tt0265930 tt0289432 tt0295671 tt0345561
tt0418110 tt10492998 tt1075114 tt1167611 tt1529235 tt1680058 tt20465746 tt22001304 tt3374966 tt3438354
tt34621892 tt3894190 tt4300480 tt5897288 tt5897292 tt9392248 tt2465578""".split())


def scarica(nome):
    os.makedirs(TMP, exist_ok=True)
    dest = os.path.join(TMP, nome + ".tsv.gz")
    if not os.path.exists(dest):
        with urllib.request.urlopen(BASE + nome + ".tsv.gz") as r, open(dest + ".parte", "wb") as f:
            data = r.headers["Last-Modified"]
            while blocco := r.read(1 << 20):
                f.write(blocco)
        os.rename(dest + ".parte", dest)
        t = email.utils.parsedate_to_datetime(data).timestamp()
        os.utime(dest, (t, t))
    return dest


def righe(nome, ids=None):
    """Righe del dataset; con ids solo quelle il cui primo campo è in ids (molto più veloce)."""
    p = subprocess.Popen(["gzip", "-dc", os.path.join(TMP, nome + ".tsv.gz")], stdout=subprocess.PIPE, bufsize=1 << 20)
    ids = ids and {x.encode() for x in ids}
    next(p.stdout)
    for l in p.stdout:
        if ids is None or l[:l.index(b"\t")] in ids:
            yield l.decode().rstrip("\n").split("\t")


def estrai(nome, ids):
    return list(righe(nome, ids))


def main():
    with ThreadPoolExecutor(6) as p:
        list(p.map(scarica, FILE))

    schede = {}
    for f in sorted(glob.glob(os.path.join(QUI, "scelte-*.txt"))):
        for l in open(f, encoding="utf-8"):
            if l.strip() and not l.startswith("#"):
                i, u, cr, im, si, co, pe, oc = l.rstrip("\n").split("|")
                assert i not in schede, i
                schede[i] = dict(i=i, u=u.split(","), cr=int(cr), im=int(im), si=si, co=co, pe=pe, oc=oc)

    for l in open(os.path.join(QUI, "simili.txt"), encoding="utf-8"):
        if not l.startswith("#"):
            i, tr, si2, co2 = l.rstrip("\n").split("|")
            schede[i].update(tr=tr.split(","), si2=si2, co2=co2)
    assert all("tr" in s for s in schede.values())

    voti = {t: (float(v), int(n)) for t, v, n in righe("title.ratings") if int(n) >= VOTI_RICERCA}
    film, altri = {}, {}
    for t, tipo, prim, orig, adulti, anno, _, durata, generi in righe("title.basics", voti):
        if tipo not in ("movie", "tvMovie") or adulti == "1" or anno == "\\N":
            continue
        v, n = voti[t]
        anno, durata = int(anno), 0 if durata == "\\N" else int(durata)
        generi = "" if generi == "\\N" else generi
        horror = "Horror" in generi
        if tipo != "movie" or not durata or anno < ANNO_MIN or n < 1500 or v < 5.8:
            tieni = False
        elif t in schede or t in ITALIANI:
            tieni = True
        elif "Documentary" in generi:
            tieni = False
        elif v >= VOTO_MIN and not horror:
            tieni = n >= (15000 if anno >= 2000 else 30000)
        else:  # mai consigliati: servono solo per segnare quelli già visti
            tieni = n >= 80000
        (film if tieni else altri)[t] = dict(i=t, t=prim, o=orig, p=prim, a=anno, v=v, n=n, d=durata, g=generi)
    mancano = set(schede) - set(film)
    assert not mancano, mancano

    with ProcessPoolExecutor(3) as p:
        akas, crew, principals = p.map(estrai, ["title.akas", "title.crew", "title.principals"], [{*film, *altri}, {*film, *altri}, set(film)])

    ita = {}
    for t, _, titolo, regione, _, tipi, attr, _ in akas:
        if regione == "IT" and attr == "\\N":
            forza = 2 if "imdbDisplay" in tipi else 1 if tipi == "\\N" else 0
            if forza > ita.get(t, (0, ""))[0]:
                ita[t] = (forza, titolo)
    registi = {t: r.split(",")[:2] for t, r, _ in crew if r != "\\N"}
    cast = {}
    for r in principals:
        if r[3] in ("actor", "actress") and len(cast.setdefault(r[0], [])) < 3 and r[2] not in cast[r[0]]:
            cast[r[0]].append(r[2])
    servono = {n for l in (*registi.values(), *cast.values()) for n in l}
    nomi = {r[0]: r[1] for r in righe("name.basics", servono)}

    out, resto = [], []
    for t, f in (film | altri).items():
        f["t"] = ita.get(t, (0, f["p"]))[1]
        f["r"] = ", ".join(nomi[x] for x in registi.get(t, []) if x in nomi)
        if t in film:
            f["c"] = ", ".join(nomi[x] for x in cast.get(t, []) if x in nomi)
        if f["p"] in (f["t"], f["o"]):
            del f["p"]
        if f["o"] == f["t"]:
            del f["o"]
        if t in film:
            out.append(f)
        else:  # righe compatte: sono decine di migliaia
            resto.append([t, f["t"], f.get("o", ""), f.get("p", ""), f["a"], f["v"], f["n"], f["d"], f["g"], f["r"]])
    out.sort(key=lambda f: (-f["v"], -f["n"]))

    # Ogni scheda cita un film simile: lo collego al catalogo, così la pagina sa se l'hai visto.
    titoli = {}
    for f in out:
        for k in ("t", "o", "p"):
            if k in f:
                x = titoli.setdefault(f[k].lower(), f)
                if f["n"] > x["n"]:
                    titoli[f[k].lower()] = f
    for s in schede.values():
        s["sid"] = titoli[s["si"].lower()]["i"]
        altro = titoli[s["si2"].lower()]
        s["sid2"], s["si2"] = altro["i"], altro["t"]

    os.makedirs(SITO, exist_ok=True)
    data = datetime.date.fromtimestamp(os.path.getmtime(os.path.join(TMP, "title.ratings.tsv.gz"))).isoformat()
    scrivi = lambda n, l: open(os.path.join(SITO, n), "w", encoding="utf-8").write(
        "[\n" + ",\n".join(json.dumps(x, ensure_ascii=False, separators=(",", ":")) for x in l) + "\n]\n")
    scrivi("catalogo.json", out)
    scrivi("voti.json", sorted(resto, key=lambda f: -f[6]))
    scrivi("scelte.json", [{**film[i], **s, "agg": data, "tot": len(out) + len(resto)} if k == 0 else {**film[i], **s} for k, (i, s) in enumerate(schede.items())])
    print(len(out), "film nel catalogo,", len(resto), "solo per la ricerca del voto,", len(schede), "schede, voti del", data)


main()
