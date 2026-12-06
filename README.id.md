# PES 2018 Android (recompile Xbox 360 → ARM64)

Recompile ahead-of-time dari *Pro Evolution Soccer 2018* (Xbox 360) ke kode ARM64 native untuk Android.
Kode PowerPC game ini diterjemahkan ke C++ dengan [XenonRecomp](https://github.com/hedge-dev/XenonRecomp)
dan dibangun dengan Android NDK. Sebuah runtime host menggantikan kernel konsol, GPU (Vulkan) dan audionya,
dan aplikasi Kotlin menginstal file game, mengatur jalannya game dan memulai library native-nya. Aplikasi ini
juga menginstal [paket data patch](docs/patches.md) di samping game, mencadangkan save, dan mengekspor
laporan diagnostik.

Ini adalah fork **PES 2018** yang terawat dari
[dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp), yang diport ke PES 2018 oleh
[sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp). Build PES 2017 ada di hulu;
branch ini hanya menjalankan PES 2018, dengan paketnya sendiri (`com.unknuw.pes2018.unofficial`). Pekerjaan Android
di tree ini — main langsung dari image disc, teks game Bahasa Indonesia, panel pause dan dukungan Mali —
adalah karya UnknuwProjects; rumah publiknya di
[PES2018-Port-Android](https://github.com/UnknuwProjects/PES2018-Port-Android).

Status: masih dalam pengerjaan. Port ini boot ke layar judul dan memainkan pertandingan Exhibition pada 60 FPS di
Xiaomi 14T Pro (Dimensity 9300+, Mali-G720, Android 16); satu sesi tiga jam berjalan tanpa masalah,
dengan performa yang dibatasi panas HP sebelum dibatasi kodenya. Mode lain dan putaran simpan-muat save
masih belum terverifikasi. [docs/PES2018.md](docs/PES2018.md) menyebutkan persis apa yang bekerja dan apa yang tersisa.

Kamu butuh salinan game milikmu sendiri. Tidak ada apa pun darinya di repositori ini.

## Mulai cepat

1. **Periksa HP kamu:** Android arm64 8.0 atau lebih baru dengan Vulkan, dan sekitar 10 GB penyimpanan kosong (file
   game-nya sekitar 7,3 GB). HP yang teruji adalah Xiaomi 14T Pro.
2. **Dapatkan file game-nya:** lihat [Salinan game apa yang kamu butuhkan](#salinan-game-apa-yang-kamu-butuhkan) di bawah, dan
   salin ke HP.
3. **Instal aplikasinya:** instal APK dari
   [rilis terbaru](https://github.com/sharifhidayatulloh/pes2018-recomp/releases/latest)
   (`PES2018-recomp-<version>-patches.apk`) lewat USB atau dengan membukanya di HP, atau bangun dari `android/`
   dengan `./gradlew :app:assembleRelease` (lihat [Build](#build)). Izinkan instalasi dari pengelola file kamu kalau diminta.
4. **Instal game-nya:** buka **PENGATURAN → FILE GAME** dan ketuk **Instal file game** (atau ketuk **MAIN**
   kalau aplikasi sudah menemukan disc image). Di layar instalasi pilih **Jelajahi penyimpanan HP** (atau
   **Pilih dengan aplikasi Files**), pilih ISO atau folder hasil ekstraknya, dan ketuk **Instal**. Kalau berhenti, mulai
   lagi: ia melanjutkan dari yang sudah tersalin.
5. **Pilih preset:** buka **PENGATURAN**; aplikasi menyarankan Tinggi, Sedang atau Rendah untuk HP kamu. Turunkan
   kualitas render atau matikan multisampling kalau pertandingan tersendat.
6. **Main:** ketuk **MAIN**. Pakai tombol di layar (jeda lalu pilih **Edit kontrol** untuk memindahkannya) atau
   sambungkan gamepad.
7. **Instal patch (opsional):** buka **PATCH** dan ketuk **INSTAL PATCH**. Pilih paket sebagaimana diunduh
   (ZIP, RAR atau 7z) atau folder tempat ia diekstrak; sumber dipindai sebelum apa pun ditulis, lalu
   **INSTAL PATCH** menyalin paket data (FL, ONFIRE, SIMPLE dan sejenisnya) dan save edit ke samping game.
   **PULIHKAN SEBELUMNYA** mengembalikan slot yang ada sebelumnya. **PENGATURAN → FILE GAME** menampilkan folder game,
   ruang yang dipakai tiap bagian dan ringkasan patch yang hanya-baca. Bentuk folder, langkah impor dan tiap penolakan ada
   di [docs/patches.md](docs/patches.md).
8. **Cadangkan save kamu:** **PENGATURAN → FILE GAME → Data save → Cadangkan save…** membuat zip yang bisa kamu simpan di
   Downloads atau Drive; **Pulihkan save…** mengembalikan salah satunya dan menyisihkan save saat ini di sampingnya.
9. **Kalau ada yang salah:** buka **LOG** untuk ringkasan singkat, bagikan seluruh log, atau ketuk **Ekspor laporan**
   untuk ZIP diagnostik.

## Salinan game apa yang kamu butuhkan

Kode yang direcompile dibuat dari satu executable yang persis, jadi salinannya harus cocok dengannya.

- **Game dan versi:** *Pro Evolution Soccer 2018* untuk **Xbox 360, Europe** (`default.xex` sekitar 32 MB,
  XEX versi 16, yang menjadi dasar repositori ini). Region lain, versi lain, rilis PC atau PS4,
  dan game lain tidak akan bekerja. Aplikasi memeriksa `default.xex` dari SHA-256-nya dan memperingatkan kamu kalau
  berbeda. Port ini menjalankan build disc; title update bukan bagiannya.
- **Dump milikmu sendiri:** rip disc milikmu sendiri. Tidak ada apa pun dari game yang dibagikan di sini.
- **Salinan yang sama untuk build dan HP:** APK direcompile dari `default.xex` tertentu, jadi kalau kamu
  membangunnya sendiri, pakai dump disc yang sama dengan yang kamu instal di HP.

Dua bentuk sama-sama bekerja:

| Bentuk | Isi yang wajib ada | Catatan |
|---|---|---|
| **Disc image** (`.iso`) | disc image Xbox 360 dari game ini, minimal 500 MB | installer membacanya langsung dan hanya menyalin yang dibutuhkan game |
| **Folder hasil ekstrak** | `default.xex`, setiap arsip `.cpk` (36 di disc Europe) dan file `nxeart`, bersama dalam satu folder | pilih folder yang berisi `default.xex` itu sendiri, bukan induknya |

Hanya `default.xex`, file `.cpk` dan `nxeart` yang disalin. Konten disc lain (seperti `$SystemUpdate`)
diabaikan, jadi tidak masalah ada atau tidak. Seluruh set-nya sekitar 7,3 GB, jadi siapkan sekitar 10 GB kosong
selama pemasangan. Ekstrak seluruh disc, bukan pilihan sebagian file `.cpk`.

## Build

```bash
GAME=../GAME ./build.sh            # recompile PPC -> C++ and build libpes17.so (arm64-v8a)
tools/deploy.sh                    # runtime-only rebuild, package, install and launch on the connected phone
```

`GAME` adalah folder yang berisi `default.xex` dari disc. Build penuh pertama merecompile seluruh `ppc/`; build
runtime saja berikutnya jauh lebih cepat. `RECOMPILE_ONLY=1` berhenti setelah C++ dihasilkan,
`DIAGNOSTICS=ON` membangun runtime dengan trace, dump dan laporan, dan
`PROFILE=safe|balanced|aggressive` menukar ukuran kode hasil generate dengan seberapa banyak file register guest
yang tetap di variabel lokal ([docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md)). APK dibangun dari `android/` dengan
Gradle. File game masuk ke `Android/data/com.unknuw.pes2018.unofficial/files/game/` (sekitar 7,3 GB; siapkan sekitar 10 GB kosong).

## Fitur

- **Instal dari aplikasi:** pilih folder disc atau ISO kamu; salinan yang terputus melanjutkan dari tempatnya berhenti.
- **Pengelola patch:** PATCH menginstal paket data dan save edit di samping game, memindai sumber sebelum
  menulis, menyimpan satu versi sebelumnya per slot, dan bisa menghapus atau memulihkannya. File CON/STFS luar sebuah patch
  dibongkar ke CPK dalamnya dan `DpFileList.bin`. Cara menginstal patch:
  [docs/patches.md](docs/patches.md).
- **File game:** PENGATURAN → FILE GAME menampilkan folder game, ruang yang dipakai tiap bagian dan ringkasan
  hanya-baca dari patch yang terinstal.
- **Pengaturan gambar:** resolusi tampilan, pengali render internal (1x sampai 3x), kualitas render pertandingan, upscale
  penajaman FSR, multisampling untuk garis lapangan yang bersih, dan bola pertandingan yang lebih besar supaya lebih mudah diikuti di
  layar kecil.
- **Widescreen:** di layar yang lebih lebar dari 16:9 kamera game dilebarkan, jadi tampilannya mengisi layar
  bukan menampilkan bar hitam.
- **Preset performa:** Tinggi, Sedang dan Rendah, dipilih dari seperti apa HP kamu. Sedang dan Rendah menurunkan
  kualitas gambar saat HP panas atau GPU tertinggal, supaya frame rate lebih stabil.
- **Batas FPS:** 30 sampai 60, dengan 60 adalah ritme bawaan konsol sekaligus tanpa batas.
- **Kontrol sentuh:** tombol di layar yang bisa kamu pindah, ubah ukuran dan sembunyikan.
- **Gamepad:** controller fisik bekerja, termasuk opsi yang membuat controller menjadi pemain 2 sementara kontrol
  sentuh tetap pemain 1.
- **Driver GPU kustom:** impor driver Turnip (`.zip`) di HP Adreno untuk kecepatan atau kompatibilitas yang lebih baik.
- **Cadangkan dan pulihkan save:** Master League, Become a Legend, data edit dan pengaturan dalam satu zip, dengan salinan
  diambil otomatis setiap kali kamu kick off (lima terakhir disimpan).
- **Dukungan:** penampil log dengan ringkasan error singkat, berbagi seluruh log, ZIP diagnostik dari
  LOG → Ekspor laporan, dan menghapus cache shader atau log.
- **Lebih mulus dan ringan:** pipeline yang sudah dibangun disimpan di disk dan dipakai lagi saat berikutnya dibuka, dan cache tekstur
  ukurannya diambil dari memori HP.

## Melaporkan bug

Laporan tanpa bukti hanyalah tebakan. Di aplikasi, buka **LOG** dan pilih **Ekspor laporan**; ZIP-nya berisi
log, lini masa event, status patch, alasan keluar dari Android dan setiap kemacetan main thread. Ia tidak berisi
file game, save atau data akun — path dan nama disamarkan atau ditinggalkan.

Lampirkan ZIP itu ke issue baru dan sebutkan:

1. versi aplikasi dari footer (misalnya `0.2.9-patches · build 17`);
2. HP, SoC dan versi Android;
3. langkah persisnya, dan di mana ia berhenti;
4. apakah paket data terinstal, dan yang mana (lihat [docs/patches.md](docs/patches.md)).

Kalau aplikasi crash sebelum ekspornya ada, pembukaan berikutnya menawarkan crash terakhir; ekspor dari sana.

## Yang kamu butuhkan untuk membangunnya

| Kebutuhan | Dipakai untuk |
|---|---|
| Host macOS atau Linux, `cmake`, `ninja`, `clang`, `python3` 3.10+, `git` | build recompiler, generator, `build.sh` |
| Android NDK 28.x (`28.2.13676358`), Android SDK platform 35, JDK 17 | library native dan aplikasi Gradle (`minSdk` 26, hanya arm64-v8a) |
| HP Android dengan Vulkan 1.0+, `adb` | menjalankan dan profiling; teruji di Xiaomi 14T Pro |
| File disc PES 2018 (Xbox 360, Europe) milikmu sendiri, `default.xex` | masukan untuk recompiler |
| Jaringan saat build pertama | CMake mengambil SDL3 dan Dear ImGui |

## Dokumentasi

| | |
|---|---|
| [docs/PES2018.md](docs/PES2018.md) | port 2018: input, status, pengimpor patch, batasan |
| [docs/patches.md](docs/patches.md) | menginstal paket data patch: bentuk folder, langkah, error |
| [release/BUILD-2018.md](release/BUILD-2018.md) | build 0.2.x: APK, hasil pipeline, langkah uji HP |
| [docs/performance.md](docs/performance.md) | pengukuran dalam pertandingan di HP |
| [docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md) | temuan recompiler dan opsi pipeline |
| [docs/runtime.md](docs/runtime.md), [rendering](docs/rendering.md), [shaders](docs/shaders.md), [textures](docs/textures.md), [audio](docs/audio.md), [d3d9-seam](docs/d3d9-seam.md) | bagaimana runtime menggantikan konsol |
| [docs/switches.md](docs/switches.md) | switch runtime `PES17_*` (prefiksnya milik runtime, bukan judulnya) |
| [docs/pillars/](docs/pillars/README.md) | peta jalan performa mobile |
| [.claude/docs/](.claude/docs/) | serah terima sesi Claude dan catatan riset: penyiapan perangkat, alat, issue terbuka |

## Kredit

Port ini berdiri di atas karya orang lain.

- **[XenonRecomp](https://github.com/hedge-dev/XenonRecomp)** oleh hedge-dev: recompiler PowerPC → C++ dan
  XenonAnalyse, ter-vendor di `third_party/XenonRecomp` dengan perbaikan lokal (lihat `UPSTREAM.md` di sana). Ia membundel
  [fmt](https://github.com/fmtlib/fmt), [libmspack](https://github.com/kyz/libmspack),
  [simde](https://github.com/simd-everywhere/simde), [tiny-AES-c](https://github.com/kokke/tiny-AES-c),
  [toml++](https://github.com/marzer/tomlplusplus) dan [xxHash](https://github.com/Cyan4973/xxHash).
- **[mw2-recompiled](https://github.com/PaulCombal/mw2-recompiled)** oleh PaulCombal dan kontributor (dan
  GuruMachanica dan kontributor), GPL-3.0: scaffold yang menjadi dasar port ini. Runtime Xbox 360-nya (kernel,
  XAM, prosesor perintah GPU, penerjemah shader Xenos, renderer Vulkan, launcher) diadaptasi untuk port PES ini.
- **[Xenia](https://xenia.jp)** dan kontributornya: referensi untuk perilaku kernel Xbox 360, GPU Xenos,
  format tekstur dan decoder XMA; `third_party/ffmpeg-xenia` adalah subset FFmpeg milik Xenia untuk XMA.
- **ReXGlue SDK**: runtime recompile saudara yang kami bandingkan
  ([.claude/docs/REXGLUE-EVALUATION.md](.claude/docs/REXGLUE-EVALUATION.md)); SPIR-V FSR 1 di `runtime/gpu/vulkan/ffx/`
  berasal dari SDK-nya.
- **AMD FidelityFX Super Resolution 1** (EASU/RCAS, MIT): upscaler opsional.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)** oleh bylaws: memuat driver Vulkan Adreno kustom.
- **[SDL3](https://libsdl.org)**, **[Dear ImGui](https://github.com/ocornut/imgui)**,
  **[FFmpeg](https://ffmpeg.org)**, **[RenderDoc](https://renderdoc.org)** (`renderdoc_app.h`, capture GPU).
- **Barlow Condensed** (Jeremy Tribby, SIL OFL 1.1; `third_party/fonts`): huruf launcher.
- **Android NDK / SDK / Gradle** dan header **Khronos Vulkan** serta perkakas SPIR-V.
- **Konami**: *Pro Evolution Soccer 2018* adalah game dan properti mereka. Proyek ini tidak berisi apa pun darinya dan
  tidak terafiliasi dengan atau didukung oleh Konami. Ikon aplikasi (digambar oleh `tools/make_artwork.py`), latar
  menu dan wordmark adalah karya seni orisinal; nama game hanya dipakai untuk menyebutkan apa yang dijalankannya.

## Lisensi

GPL-3.0-only, lihat [LICENSE](LICENSE).
