# Stasera si guarda

Una pagina che consiglia film: scrivi cosa hai voglia di vedere e ricevi cinque proposte in ordine di voto IMDb, ognuna con a quale film assomiglia, perché guardarla e il difetto da sapere prima. In cima, «Che voto ha?» dà al volo il voto IMDb di qualsiasi film.

- **Quiz**: film a raffica (visto o no, piaciuto o no, e perché) e un'intervista. Da lì nasce «Cosa ho capito di te».
- **Mescola**: scegli due film e cerca quelli che stanno in mezzo, dicendo cosa prendono da ciascuno.
- **Sfoglia**: la parete delle locandine, con tutti i filtri e l'ordinamento.
- **Miei film**: quello che hai segnato, con il perché.
- **Trova film simili**: nella scheda di ogni film, quelli che gli somigliano tra i mai visti e i già visti, con cos'hanno in comune.

- `sito/index.html`: la pagina (HTML, CSS e JavaScript, senza build).
- `dati/scelte-*.txt`: le schede scritte a mano, una riga per film.
- `dati/simili.txt`: per ogni scheda i tratti del film e un secondo paragone, così i «molto simile a» non si ripetono.
- `sito/domande.json`: le domande del quiz e dell'intervista, i nomi dei tratti e qualche combinazione scelta a mano.
- `dati/costruisci.py`: scarica i dataset ufficiali IMDb e genera `sito/catalogo.json` (i film tra cui scegliere i consigli), `sito/scelte.json` (le schede) e `sito/voti.json` (tutti gli altri film con almeno mille voti, per «Che voto ha?»).

- `dati/locandine.py`: prende da TMDB locandine, paesi, lingue e temi e genera `sito/extra.json` e i fogli di immagini in `sito/loc/`.
- `dati/somiglianze.py`: dalla stessa copia dei dati TMDB genera `sito/simili.json` e `sito/simili-altri.json`, usati da «Trova film simili». Le parole chiave in italiano sono in `dati/parole.txt`.

Catalogo, schede, voti, `extra.json`, somiglianze e locandine contengono dati IMDb e TMDB, concessi solo per uso personale e non commerciale: per questo non sono nel repository e vanno generati.

## Provarla

```
python3 dati/costruisci.py      # circa un minuto, scarica circa 2 GB in /tmp/imdb
python3 -m http.server -d sito
```

Aperta così funziona con le schede scritte a mano e salva nel browser. Le risposte in diretta di Claude, la dettatura e il salvataggio nell'account ci sono solo quando la pagina è pubblicata come artefatto su claude.ai.

## Aggiornare i voti

Cancella `/tmp/imdb`, rilancia lo script e ripubblica i file di `sito/`.
