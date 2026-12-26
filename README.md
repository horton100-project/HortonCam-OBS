<img src="docs/logo.png" alt="Horton Cam" width="128" align="right">

# Horton Cam – OBS plugin (beta)

Use Android phones as wireless 4K cameras in OBS Studio – free, open source, multiple phones at once.

> **Beta.** Tested on one Windows PC with four Samsung devices (SM-A556B Android 17, SM-A725F Android 14,
> SM-A515F, SM-X526B), and on Ubuntu 26.04 (virtual machine). Feedback and bug reports are welcome.

The phone app is a separate repository: **[HortonCam-Android](https://github.com/horton100-project/HortonCam-Android)**.

📣 **News and updates on Facebook** (in Hungarian): [Horton 100 Gaming Tech](https://www.facebook.com/profile.php?id=61552259891042)

## Features

- Up to 4K 30 FPS per phone, H.265/H.264 hardware encoding on the phone, hardware decoding (D3D11VA) on the PC
- Several phones at the same time over Wi-Fi (tested: 4 × 4K, ~80 Mbit/s total)
- Pairing with a QR code shown in the OBS source, no IP addresses to type
- Mutual TLS 1.3 encryption with certificate pinning on both sides
- Camera selection (back / front / wide), "Maximum" resolution per camera
- Automatic orientation (portrait / landscape / upside down) plus manual rotation and mirroring – done on the GPU
- Light: the camera LED (back camera) or a white "screen light" (front camera)
- Phone sound (optional, off by default on the phone): the microphone as the source's audio, in sync with the picture
- Image settings in the source properties: exposure, exposure / white balance / focus lock, stabilization
- Thermal protection: the phone lowers FPS/resolution step by step when it gets hot, and recovers when it cools down

## Requirements

- Windows 10 1809 or newer, 64-bit; OBS Studio 33 or newer
- or Linux: Ubuntu 24.04 or newer (others may work) with OBS Studio 33 from the official PPA
- Android 10 or newer phone with the Horton Cam app; PC and phone on the same Wi-Fi network

## Usage

1. Install the plugin and the phone app, start the app and tap **Share camera with OBS**.
2. In OBS add the source **Horton Cam (Android camera)**. A QR code appears in the source for 5 minutes.
3. In the app tap **Pair with a new PC**, scan the QR code and confirm. The phone shows the PC ID – it must match
   the ID in the source properties / OBS log.
4. The picture appears. Camera, orientation, mirroring and light can be changed in the source properties or in the app.

## Installing on Linux

Download `HortonCam-OBS-<version>-linux-source.tar.gz` from [Releases](https://github.com/horton100-project/HortonCam-OBS/releases), then:

```
tar xzf HortonCam-OBS-*-linux-source.tar.gz
cd horton-cam
./build-linux.sh
```

Run it as your normal user (not root): it asks for sudo only to install the build packages, then builds the plugin
and installs it to `~/.config/obs-studio/plugins/horton-cam`. `./build-linux.sh --test` runs the core tests first.
Phones are found via Avahi (mDNS); the PC key is protected by the system keyring (GNOME Keyring / KWallet) when available.

## Building (Windows)

Visual Studio 2022 and CMake 3.28+ are required. Based on the official
[obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate):

```
cmake --preset windows-x64
cmake --build --preset windows-x64
```

The build downloads the OBS sources/dependencies and **Mbed TLS 3.6.8** (checked with a SHA-256 hash).
Mbed TLS is built into the plugin statically and thread-safe; the older copy shipped with OBS is not used.

### Project layout

- `core/` – **hortoncam-core**, a portable C library with no OBS dependency: protocol, mutual TLS 1.3, QR pairing,
  machine identity, discovery, decoding and the connection engine (`hc-client.h`). Platform code lives in
  `core/src/platform/` (Windows and Linux; macOS is planned). It is a git submodule of
  [HortonCam-Core](https://github.com/horton100-project/HortonCam-Core), shared with Horton Cam Desktop
  (virtual camera for Teams/Zoom). Clone with `git clone --recursive`, or run `git submodule update --init`.
- `src/` – the OBS plugin itself: source, settings, rendering (rotation/mirroring) and the pairing QR image.

The core has its own tests (Linux/macOS), including a full pairing and streaming run against a simulated phone
over real TLS 1.3:

```
cmake -S core -B build-core -DHC_CORE_TESTS=ON -DHC_CORE_DECODER=OFF
cmake --build build-core && ctest --test-dir build-core --output-on-failure
```

## Security

- The PC always connects to the phone; the PC opens no listening port.
- Pairing: a one-time 128-bit secret in the QR code (valid 5 minutes) authenticates both certificates
  (HMAC-SHA256); after that, both sides accept only the pinned certificate.
- The phone accepts connections only from the Wi-Fi network, with handshake time limits, and only a paired PC can
  start the camera. The phone notification always shows when the camera is live, with a Stop button.
- mDNS announcements contain no device name or stable ID (daily changing tags only).
- The PC key is stored encrypted with Windows DPAPI (Linux: wrapped with a key kept in the system keyring);
  the phone key is non-exportable in Android Keystore.

Protocol and design (in Hungarian): [docs/PROTOKOLL.md](docs/PROTOKOLL.md).
Please report security issues privately to **horton100gaming@gmail.com** instead of opening a public issue.

## License

GPL-2.0-or-later (see [LICENSE](LICENSE)). Third-party: Mbed TLS (Apache-2.0 OR GPL-2.0-or-later),
QR Code generator library by Project Nayuki (MIT, from obs-deps), FFmpeg (LGPL, the copy shipped with OBS).

---

### Magyarul röviden

Android telefonok vezeték nélküli 4K kameraként az OBS-ben – ingyenes, nyílt forráskódú, több telefon egyszerre.
QR-kódos párosítás, kétirányú TLS 1.3 titkosítás, kameraválasztás, automatikus képirány, fény és hővédelem,
a telefon hangja (a telefonon kapcsolható be), képbeállítások (expozíció, rögzítések, stabilizálás).
Windowson telepítővel, Linuxon a `build-linux.sh` scripttel (a saját felhasználóddal futtasd, nem rootként).
Béta verzió: visszajelzést és hibajelentést szívesen fogadunk. Biztonsági hibát kérjük e-mailben jelezz:
horton100gaming@gmail.com.
