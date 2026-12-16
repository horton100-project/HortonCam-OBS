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
- CGNAT/Tailscale (100.64.0.0/10) címről a telefon nem fogad kapcsolatot.
- OBS 33-tól a mostani telepítési hely (plugins/horton-cam/bin/64bit) „Legacy”: még betöltődik, de legkésőbb az
  OBS 34 (kb. 2027 augusztus) előtt át kell állni az új szerkezetre (Windows-telepítő, ZIP, Linux-script).
- Kivizsgálandó: az OBS kilépéskor „Number of memory leaks: 1”-et ír (0.1.0 óta ugyanannyi, nem a 0.2.0 hozta).
  Ellenőrzés: egy OBS-indítás/bezárás a plugin nélkül – ha akkor is 1, nem a miénk.

## Fejlesztési javaslatok (2026-12-12)
- **OBS-plugin minden OBS-platformra** (Windows, Linux, macOS). Platformfüggő részek: mDNS (Windows DNS-SD →
  Linux Avahi / macOS dns_sd), kulcstárolás (DPAPI → macOS Keychain / Linux libsecret vagy védett fájl),
  hardveres dekódolás (D3D11VA → VAAPI / VideoToolbox), hálózat (Winsock → POSIX).
- **Horton Cam Desktop (virtuális kamera)**: a telefonok Teams/Zoom/Slack/böngésző kameraként, OBS nélkül.
  Platformonként: Windows 11 Media Foundation virtuális kamera; Linux v4l2loopback; macOS Camera Extension
  (Apple Developer ID aláírás + hitelesítés szükséges).
- Közös alap: platformfüggetlen „magkönyvtár” (protokoll, TLS, párosítás, dekódolás), erre épül a plugin és a Desktop app.

### Döntés (2026-12-12)
- A javasolt felépítés elfogadva: közös C magkönyvtár, erre épül az OBS-plugin és a Horton Cam Desktop.
- Desktop app felülete: Avalonia (C#), a C magot hívja.
- Sorrend: 1) plugin szétválasztása mag + Windows-részekre, Windows újratesztelés; 2) OBS-plugin Linuxra (Ubuntu VM); 3) Desktop Windows 11 (MF virtuális kamera), majd Linux (v4l2loopback); 4) macOS a végén (virtuális kamerához fizetős Apple Developer ID + notarizálás kell).

### 1. lépés: magkönyvtár (2026-12-13) – Windows-teszt előtt
- Új mappa: `core/` (hortoncam-core, statikus C könyvtár, OBS-függés nélkül):
  protokoll, TLS 1.3 (Mbed TLS 3.6.8), párosítás, gépazonosító, felderítés, dekóder, kapcsolatkezelő motor (`hc-client`).
- Platformréteg: `core/src/platform/` – Windows (Winsock, DPAPI, SRWLOCK, DNS Service API) és POSIX (Linux/macOS).
- JSON a magban: jansson (ugyanaz, amit az OBS is használ; obs-deps-ben megvan).
- A plugin (`src/`) már csak OBS-specifikus: forrás, beállítások, kirajzolás, QR-kép.
- Tesztek (`core/tests`, Linuxon): alapfüggvények (független Python-számítással egyeztetett HMAC/napi azonosító/base64url),
  gépazonosító (létrehozás, újratöltés, sérült fájl), teljes folyamat ál-telefonnal valódi TLS 1.3-mal
  (párosítás, hamis HMAC, párosított kapcsolat, idegen telefon elutasítása, túl nagy üzenet). ASan/UBSan alatt is tiszta.
- Javítva: párosításkor, amíg a telefonon nyitva a jóváhagyó ablak, a napló 1 mp-enként „nem hiteles válasz” hibát írt;
  most egyszer „Várakozás a telefon jóváhagyására” (a „nem hiteles” csak valóban hibás válasznál).
- Javítva: ha két OBS-forrás ugyanahhoz a telefonhoz volt párosítva, 10 mp-enként kiütötték egymást.
  Most egy telefont egyszerre egy forrás használ; a másik kiírja, hogy a telefon foglalt, és átveszi, ha felszabadul.
- Javítva (app + plugin): már párosított telefon újrapárosítása kiütötte a futó közvetítést, és csak a gép
  telefonon való törlése után sikerült. Most a gép első üzenete dönti el, párosítás-e (PROTOKOLL.md 3.),
  és újrapárosítás után a telefon az új forráshoz kerül.
- Független biztonsági átnézés (2026-12-15) javításai:
  - a TLS-olvasás/írás nem akadhat el (félbeszakadt rekord, nem olvasó telefon): nem blokkoló socket, 15/5 s határidő,
    és leállításkor azonnal kilép (korábban OBS-fagyást okozhatott, ha a telefon adás közben esett le a Wi-Fi-ről);
  - párosításkor hamis mDNS-hirdetések nem tarthatják fel a valódi telefont (16 találat, véletlen sorrend,
    a sikertelen címek a végére, rövidebb várakozás);
  - véletlenszám-hiba esetén nincs párosítás; a forrás frissítése/törlése sorosítva;
  - beállítás-módosítás QR-kód közben nem szakítja meg a párosítást;
  - közvetítés/felvétel/virtuális kamera alatt a QR-kód (benne a titok) nem látszik a képen;
  - telefon: IP-címenként legfeljebb 2 nem hitelesített kapcsolat (összesen 8);
  - méret nélküli CONFIG_ACK esetén is van dekóder-korlát.
  - Linux-lépéshez feljegyezve: a plugin .so-ban a statikus mbedTLS szimbólumai legyenek rejtettek
    (-Wl,--exclude-libs,ALL), hogy ne ütközzenek más mbedTLS-sel az OBS folyamatában.
- Javítva: a nyitott tulajdonságablak a telefon jelzésekor frissül (korábban régi képirány/fény értékeket küldhetett vissza).
- Mellékesen javítva: a telefontól jött szöveg csonkolásakor a végén maradhatott egy fél UTF-8 karakter (régi hiba).
- Nyitott kérdések a Linux-lépéshez: kulcsvédelem Linuxon (most: fájl 0600 jogosultsággal; lehetőség: Secret Service/libsecret),
  mDNS Linuxon Avahi-val, macOS-en dns_sd (most: csak kézi cím).

### 2. lépés: OBS-plugin Linuxra – döntések (2026-12-15)
- Kulcstárolás Linuxon: rendszer kulcstár (Secret Service: GNOME Keyring / KWallet), ha van; különben védett fájl (0600),
  és ezt a napló jelzi.
- Első tesztrendszer: Dávid Ubuntu 26.04 VM-je, OBS a hivatalos PPA-ból (ppa:obsproject/obs-studio, „resolute”).
- Teendők: Avahi-s mDNS, Secret Service kulcstár, VAAPI/szoftveres dekódolás, Linux build + telepítő script,
  rejtett mbedTLS-szimbólumok a .so-ban (-Wl,--exclude-libs,ALL), a PPA-s OBS verziójához illő libobs.

### 2. lépés állapota (2026-12-15)
- Linux (Ubuntu 26.04 VM, OBS 33.0.2 PPA): fordítás + mag-tesztek a 26.04-es fordítóval rendben; Avahi-felderítés,
  GNOME Keyring kulcstár, párosítás, kép (szoftveres dekódolás), képirány, újraindítás, újrapárosítás, repülőmód: rendben.
  A VM gyenge (2 mag): két 4K kép szoftveres dekódolását nem bírja – valódi Linuxos gépen is érdemes kipróbálni.
- Új: párosítás után és újrakapcsolódáskor az utoljára működő címet próbálja először (nem vár 15–25 mp-et a felderítésre).
- A build-linux.sh rootként nem fut (a plugin a futtató felhasználónak települ).

## Horton Cam Desktop – állapot (2026-12-15)

Döntések: 1080p 30 FPS virtuális kamera; telefononként egy tartós (System) kamera, 8 hely; saját gépazonosító;
indítás a Windowszal a tálcára (kikapcsolható); álló kép alapból sávos, telefononként kitöltés (vágás);
készenlét: ha 10 mp-ig egy app sem használja a kamerát, a telefon szünetel (`pause`, app 0.3.0-beta);
élő előnézet csak amíg az ablak nyitva; a kameranév átnevezhető (alap: „Horton Cam - <telefon>”); magyar + angol felület.

Kész és tesztelve (A55, Windows 11, Teams): kamera-DLL osztott memóriával (Global\HortonCamVCam0–7, csak SYSTEM,
LocalService és interaktív felhasználók), „Indítsd el az appot” kép, újraindítás után is megmarad; natív réteg
(párosítás, újracsatlakozás, méretezés/forgatás, állapotképek, készenlét, kitöltés); sima felhasználó is felveszi a kamerát.
A mag tesztjei: 10 eset (új: készenlét, kapcsolat-jelző), sima + ASan/UBSan.

Avalonia tálcás app: első változat tesztelve (párosítás, előnézet, átnevezés, képirány, kameraválasztás, készenlét
az ablak bezárása után, Teams). Kinézet a Horton SSH mintájára: 4 elrendezés (Fluent, Kártyás, Kompakt, Klasszikus),
menet közben váltható, első megnyitáskor választó; téma (Windows szerint / sötét / világos), Horton acélkék kiemelőszín,
állapotcímkék – tesztelve. Hátra: telepítő (admin: DLL + regisztráció),
HortonCam-Core repó + submodule, kiadás scripttel, majd Linux (v4l2loopback) és macOS.

## Első közös kiadás (2026-12-16)
OBS-plugin 0.4.0-beta, Android-app 0.3.0-beta, Horton Cam Desktop 0.1.0-beta; a mag külön repóban (HortonCam-Core,
submodule a pluginban és a Desktopban). Átadás a gépek között: a pihenő gép átadja a telefont, a közvetítőtől senki nem
veszi el (BYE busy/taken, HELLO pause). Kiadás: egyetlen kiadas.bat (fordítás, Desktop-aláírás, feltöltés, kiadások).
Még nyitott: valódi Teams-hívás + OBS egyszerre (a beállítások előnézetével tesztelve), Desktop önálló függőségei
(most az OBS-plugin .deps mappáját használja), Linux/macOS Desktop.

Desktop 0.1.2-beta (2026-12-16): a frissítő a 0.1.0/0.1.1-ben a statikus mezők sorrendje miatt nem indult el; javítva,
az éles frissítés (GitHubról, aláírás-ellenőrzéssel, csendes telepítéssel, újraindulással) tesztelve.
OBS-plugin 0.4.1-beta: a sehol nem látszó forrás 3 mp után készenlétbe teszi a telefont (átadható); oda-vissza átadás
Teams ↔ OBS tesztelve (kb. 10 mp a Desktop várakozása miatt, ez így marad).
