# Horton Cam protokoll – v1 (tervezet)

Utolsó frissítés: 2026-12-12

A telefonos app (Android) és az OBS-plugin (Windows) közötti kommunikáció.

## 1. Szereplők és identitás

| | Telefon (app) | Gép (OBS-plugin) |
|---|---|---|
| Szerep | TCP-szerver, ő hirdeti magát | TCP-kliens, ő kapcsolódik |
| Kulcs | ECDSA P-256, Android Keystore-ban, nem exportálható | ECDSA P-256, a plugin konfigmappájában, Windows DPAPI-val titkosítva |
| Tanúsítvány | önaláírt | önaláírt |
| Azonosító | tanúsítvány SHA-256 ujjlenyomata (`fp_phone`) | tanúsítvány SHA-256 ujjlenyomata (`fp_pc`) |

A telefont mindig az ujjlenyomata azonosítja, nem az IP-címe vagy a neve (tesztekből tanult követelmény).

## 2. Felfedezés (mDNS / DNS-SD)

- Szolgáltatás: `_hortoncam._tcp.local`, szolgáltatásnév: `HortonCam-<véletlen>` (indításonként új; a telefon
  típusa nem látszik a hálózaton)
- Port: alapból 47110 (a hirdetett port a mérvadó). A telefon csak IPv4-en, és csak a Wi-Fi/Ethernet hálózatról
  érkező kapcsolatot fogad (mobilnet, VPN, hotspot nem).
- TXT rekordok:
  - `pv=1` – protokollverzió
  - `t=<napi azonosítók>` – minden párosított géphez 16 hex karakter, egymás után (legfeljebb 12):
    `SHA-256("HCAM-TAG-v1" ‖ fp_phone ‖ fp_pc ‖ "ÉÉÉÉHHNN" UTC)` első 8 bájtja. Csak a két párosított fél tudja
    kiszámolni, és naponta változik, így a telefon nem követhető napok és hálózatok között. A gép a tegnapi, mai és
    holnapi azonosítót is keresi (óraeltérés ellen).
  - `pr=<a QR-kód 8 bájtos azonosítója, hexában>` – csak párosítási módban
- A hirdetés csak címet ad: a gép minden találatot kipróbál, és ahol nem a párosított tanúsítvány jelentkezik
  (pl. hamis hirdetés), azt a címet elfelejti. A „viszlát” (TTL=0) üzenetre a bejegyzés törlődik.

## 3. Párosítás QR-kóddal

- A QR-kód csak kérésre jelenik meg (új forrás, vagy „Párosítás indítása” gomb), 5 percig; utána eltűnik.
- Beolvasás után a telefon rákérdez: gépnév + rövid gépazonosító (az OBS a forrás tulajdonságainál és a naplóban
  mutatja), és csak jóváhagyás után párosít.

1. Az OBS-forrás, amíg nincs párosítva, a képén QR-kódot mutat:
   `hcam://pair?v=1&id=<8 bájt>&pc=<fp_pc>&s=<16 bájt titok>&n=<gép neve>` (base64url)
   A kód 5 percig érvényes és egyszer használható. Lejárat után eltűnik; új kód a „Párosítás indítása” gombbal.
2. A telefonos app beolvassa, és 5 percre párosítási módba lép (`pr=<id>` a TXT-ben).
3. A plugin megtalálja a `pr=<id>` telefont, és kölcsönös TLS 1.3-mal kapcsolódik.
   - A telefon csak olyan klienst enged be, amelynek ujjlenyomata a QR-ben kapott `fp_pc`.
4. Gép → telefon: `PAIR_PROOF = HMAC-SHA256(s, "HCAM-PAIR-PC-v1" ‖ id ‖ fp_pc ‖ fp_phone)`
5. A telefon állandó idejű összehasonlítással ellenőrzi, majd válaszol:
   `PAIR_OK = HMAC-SHA256(s, "HCAM-PAIR-PHONE-v1" ‖ id ‖ fp_phone ‖ fp_pc)` + név
6. Mindkét oldal elmenti a másik ujjlenyomatát (kulcsrögzítés), a titkot eldobja.
7. Hibás próbálkozás esetén a párosítási mód azonnal megszűnik, újra be kell olvasni a QR-t.

A kapcsolat típusát a gép **első üzenete** dönti el (a gép mindkét esetben azonnal küld): `PAIR_PROOF` = párosítás,
minden más (`HELLO`) = közvetítés. Így egy már párosított gép újrapárosítása nem bontja a gép futó közvetítését.
Ha a gép párosításkor nem `PAIR_OK`-ot kap (a telefonon még nyitva a jóváhagyó ablak, vagy régebbi app), az
várakozás, nem hiba – újrapróbálja. Hibásnak csak a rossz HMAC-ú `PAIR_OK` számít.
Egy gépen belül egy telefont egyszerre egy forrás használ; sikeres (újra)párosítás után a telefon az új forráshoz
kerül, a régi forrás jelzi, hogy a telefont egy másik forrás használja.

Biztonsági indoklás: a titok 128 bites, nem találgatható. A közbeékelődő támadó nem tud
a gép kulcsával TLS-t felépíteni, és a titkot sem ismeri.

## 4. Kapcsolat párosítás után

- Kölcsönös TLS 1.3, mindkét oldal csak a rögzített ujjlenyomatot fogadja el. A gép az ujjlenyomatot már a
  kézfogás közben ellenőrzi (idegen tanúsítványnál a saját tanúsítványát el sem küldi), és utána is.
- A telefon: egyszerre legfeljebb 8 még nem hitelesített kapcsolat (címenként 2), a kézfogás teljes időkorlátja 5 s; a kamerát
  csak hitelesített, párosított gép foglalhatja le. Ugyanaz a gép újrakapcsolódáskor átveszi a saját régi
  kapcsolatát, más gép nem.
- Időkorlátok: tétlenség 15 s (PING 2 s-onként), küldés 3 s (gépoldal).
- Megszakadáskor a plugin újracsatlakozik: 1, 2, 4, 8 s, majd 10 s-onként.
- Párosítás törlése a telefonon: az élő kapcsolat 1 s-on belül megszakad (`BYE code=unpaired`), és a gép többé
  nem kapcsolódhat. Törlés a gépen: új QR-kódos párosítás kell.
- A telefon értesítése mindig mutatja, hogy a kamera ÉLŐ-e és melyik gépnek közvetít, Leállítás gombbal.

## 5. Üzenetkeret

Minden üzenet (big-endian):

| Mező | Méret |
|---|---|
| típus | 1 bájt |
| jelzők | 1 bájt |
| fenntartott (0) | 2 bájt |
| hossz | 4 bájt |
| adat | `hossz` bájt |

Korlátok: videóképkocka max. 8 MiB, minden más max. 64 KiB. Ennél nagyobb hossz esetén a kapcsolatot azonnal bontani kell.
Ismeretlen típus: figyelmen kívül hagyandó (előre kompatibilitás), kivéve a párosítás alatt.

## 6. Üzenettípusok

| Kód | Név | Irány | Tartalom |
|---|---|---|---|
| 0x01 | HELLO | ↔ | JSON: protokollverzió, appverzió, név, képességek (kamerák, felbontások, FPS, kodekek) |
| 0x02 | CONFIG | gép → tel | JSON: kamera, szélesség, magasság, FPS, kodek, bitráta, hang be/ki |
| 0x03 | CONFIG_ACK | tel → gép | JSON: a ténylegesen beállított értékek |
| 0x10 | VIDEO_CONFIG | tel → gép | kodek-konfiguráció (H.265: VPS/SPS/PPS, H.264: SPS/PPS) |
| 0x11 | VIDEO_FRAME | tel → gép | 8 bájt PTS (µs) + képkocka; jelző bit0 = kulcskocka |
| 0x20 | AUDIO_CONFIG | tel → gép | Opus konfiguráció |
| 0x21 | AUDIO_FRAME | tel → gép | 8 bájt PTS (µs) + Opus csomag |
| 0x30 | CONTROL | gép → tel | JSON: `keyframe`, `view` (képirány-kérés), `pause` (készenlét); később zoom, fókusz/expozíció zár |
| 0x31 | STATUS | tel → gép | JSON másodpercenként: akku %, töltés, hőmérséklet, `thermal`, `thermalStep`, `paused`, `idle`, FPS, bitráta, eldobott kockák; változáskor azonnal: `view` |
| 0x40 | PING | ↔ | 8 bájt időbélyeg |
| 0x41 | PONG | ↔ | a kapott időbélyeg vissza |
| 0x50 | PAIR_PROOF | gép → tel | 32 bájt HMAC |
| 0x51 | PAIR_OK | tel → gép | 32 bájt HMAC + JSON név |
| 0x7F | BYE | ↔ | JSON: hibakód, üzenet |

## 6a. Képirány (forgatás, tükrözés)

- A telefon a gazda: a beállítás (`mode`: -1 = automatikus, 0/90/180/270; `flipH`, `flipV`) a telefonon tárolódik.
- Az OBS-ben átállított érték `CONTROL {"view":{"mode","flipH","flipV"}}` kérés; az app gombjai közvetlenül állítják.
- A telefon változáskor azonnal küld `STATUS {"view":{"mode","rot","flipH","flipV"}}` üzenetet; `rot` a ténylegesen
  alkalmazandó forgatás a kamera nyers képéhez képest (óramutató szerint). Automatikus módban:
  hátlapi kamera `rot = (érzékelő + telefonhelyzet) mod 360`, előlapi `rot = (érzékelő − telefonhelyzet) mod 360`.
- A telefon nem forgat pixelt (nem melegszik tőle): az OBS-plugin a videokártyán forgat és tükröz, és a forrás
  mérete mindig a beállított felbontás (álló képnél felcserélve), a kép ebbe illeszkedik.

## 6c. Kamera és felbontás

- A kiválasztott kamerát a telefon tárolja; az app gombjai és az OBS `CONTROL {"camera":"<id>"}` kérése is váltja.
  A telefon a `STATUS view.camera` mezőben jelzi a ténylegeset. A `CONFIG` nem tartalmaz kamerát.
- A `HELLO.cameras` lista: `id`, `facing`, `label` (pl. „Hátlapi 77° · 4K”), `fov`, `sizes`, `fps` – ebből lesz az OBS választólistája.
- `CONFIG width = height = 0`: „Maximum” – a kamera legnagyobb 16:9-es mérete, amit a hardveres enkóder is tud,
  legfeljebb 3840 széles. Az OBS-forrás ilyenkor mindig 3840x2160 helyet foglal, a kisebb kép kitölti.

## 6d. Fény

- `view.light` (be/ki) és `view.lightLevel` (0 = legerősebb) – mint a képirány: a telefon tárolja, az OBS `CONTROL view` kéréssel állítja.
- A telefon jelzi: `lightKind` = `led` (hátlapi kamera LED-je, `FLASH_MODE_TORCH`), `screen` (előlapi: az app
  teljes fényerős fehér képernyője, csak ha az app előtérben van) vagy `none`; `lightMax` = LED fényerő-fokozatok (Android 15+, ha a telefon tudja).
- Hővédelem: a fény marad, a képminőség csökken (felhasználói döntés); 4+ hőállapotnál a kamerával együtt kikapcsol.

## 6b. Hővédelem

| Android hőállapot | Lépcső | Mit csinál a telefon |
|---|---|---|
| 0–1 | 0 | teljes minőség |
| 2 (mérsékelt) | 1 | legfeljebb 24 FPS, arányosan kisebb bitráta |
| 3 (súlyos) | 2 | legfeljebb 1080p 24 FPS, max. 10 Mbps |
| 4+ (kritikus) | 3 | kamera és enkóder leáll (`paused`), a kapcsolat él |

- Rontás azonnal; javítás lépcsőnként, ha a hőállapot 2 percig folyamatosan alacsonyabb.
- Minden váltás új `CONFIG_ACK`-ot küld (`thermalStep` mezővel); az OBS a forrás méretét nem változtatja.

## 7. Videó a telefonon

- Camera2 → MediaCodec felület, hardveres enkóder.
- `KEY_FRAME_RATE` = a választott kamera-FPS (nem 60!), `CONTROL_AE_TARGET_FPS_RANGE` = [fps, fps].
- Alapértelmezés: H.265, 3840x2160, 30 FPS, 20 Mbps. Ha nem megy, H.264, majd kisebb felbontás.
- Kulcskocka 2 másodpercenként, és kérésre azonnal.

## 8. Fejlesztési mód

Megszűnt (2026-12-12): titkosítatlan kapcsolat nincs, a telefon csak párosított géppel beszél.

## 9. Megvalósítás

- Gép: mbedTLS 3.6 (TLS 1.3), a kulcs DPAPI-val titkosítva (`identity-key.bin`), mDNS: Windows DNS Service API.
- Telefon: Android Keystore (EC P-256, nem exportálható), Conscrypt TLS 1.3, `needClientAuth`, QR: CameraX + ZXing.

## Készenlét (`pause`)

Ha a gépen senki nem nézi a képet (a Horton Cam Desktopban egy alkalmazás sem használja a virtuális kamerát),
a gép a `CONFIG` `"pause": true` mezőjével (kapcsolódáskor) vagy `CONTROL {"pause": true}` üzenettel készenlétet kér.
A telefon ilyenkor leállítja a kamerát és az enkódert, a kapcsolat (PING/STATUS) megmarad, a `STATUS` `"idle": true`.
`CONTROL {"pause": false}`: a kamera újraindul (új `CONFIG_ACK`, kulcskockával kezdődő kép, ~1 mp).
A régi telefon-app nem ismeri a mezőt, és tovább közvetít; az OBS-plugin nem kér készenlétet.

## Több gép egy telefonon (átadás)

A telefon egyszerre egy gépnek közvetít. A gép a `HELLO`-ban jelzi, ha pihen: `"pause": true` (készenlét).
Új gép kapcsolódásakor, ha egy másik gép kapcsolata él:
- ha a mostani pihen (`pause`), az új pedig nem: a telefon a régit `BYE {"code":"taken"}`-nel bontja, és az újat fogadja;
- különben (a mostani közvetít, vagy az új is pihen): az újat `BYE {"code":"busy"}`-val utasítja el.
A `busy` / `taken` BYE-t kapott gép csendben, 4 mp-enként újrapróbálja, és „a telefont egy másik program
használja” állapotot mutat. Aki épp közvetít, attól soha senki nem veszi el a telefont.
