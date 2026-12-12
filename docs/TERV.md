# Horton Cam – terv és döntések

Utolsó frissítés: 2026-12-12

## Cél

Android telefonok kamerájának használata élő OBS-forrásként, 4K-ban, ingyen.
Első cél: 2 eszköz stabilan, játék mellett. Később: 4 eszköz.

## Döntések

| Téma | Döntés |
|---|---|
| Felépítés | Saját **Horton Cam Android-app** + **Horton Cam OBS-plugin** (Windows) |
| Kapcsolat | **Wi-Fi** az alap, fejlesztői mód nélkül |
| USB | Átmenetileg „haladó mód” adb-vel (scrcpy-server), annak, aki vállalja |
| USB hibakeresés nélkül | Jövőbeli fejlesztés, előbb utánajárás (pl. Android Open Accessory) |
| Terjesztés | Google Play (zárt teszt: 12 tesztelő / 14 nap) + APK a GitHubon |
| GitHub | Csak tesztelt, hardeningelt kód kerül fel |
| Kódaláírás | Később, ha a projekt sikeres (SignPath Foundation) |
| Párosítás | QR-kód az OBS-forrás képén, a telefon beolvassa (6 jegyű kód elvetve: offline kitalálható) |
| Android | Natív Kotlin, minSdk 29 (Android 10), `hu.horton100.cam` |
| Kapcsolódás iránya | A gép kapcsolódik a telefonhoz (nem kell portot nyitni a gépen) |
| Hang | A telefon mikrofonja opcionálisan, forrásonként, alapból kikapcsolva |
| Licenc | GPL (az OBS miatt) |

## A tesztekből tanult követelmények (2026-12-12)

Tesztelt eszközök: Galaxy A72 (Snapdragon 720G, Android 14), Galaxy A55 (Exynos 1480, Android 17).
Gép: Ryzen 7 7700, RX 6750 XT, Windows, OBS 33.

1. **Enkóder FPS:** a MediaCodec `KEY_FRAME_RATE` értéke a valós kamera-FPS legyen (pl. 30), ne 60.
   A Qualcomm enkóder 60-nal 1080p fölött elutasítja a beállítást (blocks-per-second korlát).
2. **4K 30 FPS** mindkét telefonon stabil H.265-ben és H.264-ben is, 20 Mbps-on, USB-n és Wi-Fin is
   (60 mp rögzítés: 29,9–30 FPS, 0–4 kihagyott képkocka).
3. **Képméret:** a H.265 kép a dekóderben 3840x2176 lehet, 2160-ra kell vágni.
4. **Azonosítás:** a telefont saját egyedi azonosító alapján kell kezelni, mert ugyanaz a telefon
   több kapcsolaton is megjelenhet.
5. **Párhuzamos indítás:** a kapcsolatokat egymás után kell felépíteni, mindegyik saját porttal.
6. **Statisztika:** késleltetés, ingadozás és elveszett képkockák mérése beépítve.
7. **Gépoldal:** hardveres dekódolás (D3D11VA) az RX 6750 XT-n. Opció: dekódolás az integrált GPU-n.
8. A Samsung kamerák 24 és 30 FPS-t kínálnak; az előlapi kamerák nem adnak 16:9-es 4K-t.

## További tanulságok (2026-12-12 délután)

- OBS 33 FFmpeg 8-at (avcodec-62) használ → a plugint az OBS 33.0.3 forrására és az obs-deps 2026-10-23 csomagra kell fordítani.
- Android 17 (targetSdk 37): `ACCESS_LOCAL_NETWORK` futásidejű engedély kell a helyi hálózathoz.
- Fejlesztéshez: Horton ADB (külön projekt) – Wi-Fi-s párosítás és APK-telepítés.

## Ütemterv

1. ✅ Előzetes tesztek (scrcpy) – USB, Wi-Fi, 2 eszköz egyszerre
2. ✅ OBS-plugin fordítási lánc (üres plugin)
3. ✅ Protokoll megtervezése – lásd `PROTOKOLL.md`
4. ✅ Android-app váza: kamera + hardveres enkóder + hálózati küldés
5. ✅ OBS-plugin: fogadás, dekódolás, kép az OBS-ben (2026-12-12: 2 telefon, 4K H.265 30 FPS, Wi-Fi, HW dekódolás, 0 eldobott kocka, RTT 2–55 ms)
6. ✅ Párosítás (QR), TLS 1.3 titkosítás, mDNS-keresés, újracsatlakozás (2026-12-12: 4 eszköz párosítva, 4K, 0 eldobott kocka)
7. Tartós teszt játék közben, 4 eszközzel – később (a nyilvános tesztelők visszajelzéseivel együtt)
8. USB haladó mód (adb) – jövőbeli fejlesztés (a Wi-Fi jelenleg bőven elég)
9. ✅ Bővítés 4 eszközre (2026-12-12: 4 × 4K Wi-Fin, ~80 Mbps)
10. Hővédelem (óvatos lépcsők: 2 → 24 FPS, 3 → 1080p, 4+ → szünet; vissza 2 perc hűvösebb állapot után) + figyelmeztetés az OBS-ben – megírva, tesztelendő
10a. Képirány: automatikus (telefonhelyzet) + kézi forgatás/tükrözés az OBS-ben és az appban is; GPU-s forgatás a pluginban – megírva, tesztelendő
10c. Kameraválasztás (OBS-ben és appban), „Maximum” felbontás alapból – megírva, tesztelendő
10d. ✅ Hiba javítva: a gépazonosító minden OBS-indításkor újra készült (PEM lezáró nulla) → újrapárosítás kellett
10e. Fény: hátlapi LED (fényerővel, ha támogatott) / előlapi képernyő-fény, OBS-ből és appból – megírva, tesztelendő
10b. App: kis élőkép (ahogy az OBS-ben látszik), kijelző: 1 perc után elsötétül / mindig ébren / kikapcsolhat – megírva, tesztelendő
11. Választható erősebb zajszűrés (gyengébb kamerájú eszközökhöz)
12. Hardening-ellenőrzés: független átnézés kész (2026-12-12; nincs kritikus/súlyos hiba). Javítva: kézfogás-időkorlát és DoS-védelem,
    csak Wi-Fi, szálbiztos mbedTLS 3.6.8 beépítve (az OBS-é 3.6.4, szálbiztonság nélkül), beállításírás az UI-szálon,
    megszakítható várakozások, élő értesítés + Leállítás, azonnali visszavonás, mDNS: napi azonosító + minden találat
    kipróbálása, QR csak kérésre + megerősítés a telefonon, szövegszűrés, kulcs-biztonsági mentés, mentési szabályok.
    Utána: GitHub (HortonCam-OBS, HortonCam-Android, GPL-2.0-or-later, nyilvános béta), majd zárt Play-teszt

## Ismert apróságok (béta)
- Ha az OBS forrás tulajdonságai ablak a telefon szinkronja ELŐTT volt megnyitva, és ott módosítunk valamit,
  az ablak régi képirány/fény értékeit küldheti a telefonnak (a telefonon újra beállítható). Javítás: csak a
  ténylegesen módosított mezőt küldeni.
- Telefononként globális 4 nem hitelesített kapcsolat; IP-címenkénti korlát később.
- CGNAT/Tailscale (100.64.0.0/10) címről a telefon nem fogad kapcsolatot.
