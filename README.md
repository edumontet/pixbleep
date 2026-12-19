# PixBleep

Afficheur LED 7 × 14 (ruban WS2811 de 100 pixels) piloté par un Wemos D1 mini (ESP8266) :
heure, date, météo (Open-Meteo, sans clé), messages envoyés depuis le téléphone.

## Comment ça marche

| Quoi | Où |
|---|---|
| Firmware | `src/` (PlatformIO) |
| Web app de pilotage (servie par le PixBleep lui-même) | `webapp/index.html` |
| Page « lanceur » publique (retrouver ses PixBleep) | `site/` → https://edumontet.github.io/pixbleep/ |
| Compilation + publication automatique | `.github/workflows/build.yml` |

À chaque **push sur `main`**, GitHub compile le firmware et publie
`firmware/manifest.json` + `firmware/pixbleep-d1mini.bin` sur GitHub Pages.
Chaque PixBleep consulte ce manifeste **30 s après le démarrage puis toutes les 6 h**
et installe tout seul la nouvelle version. La web app étant intégrée au firmware,
elle est mise à jour en même temps.

> Le dépôt doit être **public** pour que les PixBleep puissent télécharger les mises à jour
> (et pour GitHub Pages sur un compte gratuit). Dans *Settings → Pages*, choisir la source
> **GitHub Actions**.

Une version compilée à la main (numéro de build 0) ne se met jamais à jour toute seule ;
la web app propose alors un bouton « Installer ».

## Premier démarrage (utilisateur)

1. Brancher le PixBleep.
2. Se connecter au Wi-Fi **PixBleep-xxxxxx** avec le téléphone : la page de configuration s'ouvre.
3. Choisir son Wi-Fi, taper le mot de passe, enregistrer.
4. Revenir sur son Wi-Fi habituel et ouvrir l'adresse affichée
   (`http://pixbleep-xxxxxx.local` ou `http://<IP>`, l'IP défile aussi sur les LED).

## Câblage

- DATA du ruban → broche **RX** (GPIO3) via ~330 Ω
- GND du ruban → GND
- +5 V du ruban → 5 V

## Développement

```sh
pio run -e d1_mini -t upload        # premier flash par USB
pio run -e ota -t upload            # ensuite par le Wi-Fi (pixbleep.local)
```

API JSON : `GET /api/info`, `POST /api/message` (`t`), `POST /api/message/delete` (`i`),
`POST /api/message/clear`, `POST /api/settings` (`bri`, `spd`, `color`, `rbow`, `h24`, `city`),
`POST /api/update/check`, `POST /api/update/run`.

## Accès depuis Internet (relais Cloudflare, comme Bus 52)

L'appli en ligne est sur https://edumontet.github.io/pixbleep/app/ . Elle ne peut pas parler directement au PixBleep
(il est derrière la box) : elle passe par le petit relais `worker/` (Cloudflare Workers, gratuit).
Le PixBleep vient y chercher ses ordres toutes les 1,5 s quand l'appli est ouverte, toutes les 10 s sinon.

Mise en ligne du relais (une fois) :
```bash
cd worker
npx wrangler login
npx wrangler deploy        # → https://pixbleep.edumontet.workers.dev
```
Le lien d'accès personnel (avec le code secret du PixBleep) s'affiche dans l'appli locale, carte « Accès depuis Internet ».
