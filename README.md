# Stasera si guarda

Una pagina che consiglia film: scrivi cosa hai voglia di vedere e ricevi cinque proposte in ordine di voto IMDb, ognuna con a quale film assomiglia, perché guardarla e il difetto da sapere prima. In cima, «Che voto ha?» dà al volo il voto IMDb di qualsiasi film.

- `sito/index.html`: la pagina (HTML, CSS e JavaScript, senza build).
- `dati/scelte-*.txt`: le schede scritte a mano, una riga per film.
- `dati/costruisci.py`: scarica i dataset ufficiali IMDb e genera `sito/catalogo.json` (i film tra cui scegliere i consigli), `sito/scelte.json` (le schede) e `sito/voti.json` (tutti gli altri film con almeno mille voti, per «Che voto ha?»).

I tre file JSON contengono dati IMDb, concessi solo per uso personale e non commerciale: per questo non sono nel repository e vanno generati.

## Provarla

```
python3 dati/costruisci.py      # circa un minuto, scarica circa 2 GB in /tmp/imdb
python3 -m http.server -d sito
```

Aperta così funziona con le schede scritte a mano e salva nel browser. Le risposte in diretta di Claude, la dettatura e il salvataggio nell'account ci sono solo quando la pagina è pubblicata come artefatto su claude.ai.

## Aggiornare i voti

Cancella `/tmp/imdb`, rilancia lo script e ripubblica i file di `sito/`.
