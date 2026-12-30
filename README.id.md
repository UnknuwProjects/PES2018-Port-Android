# PES 2018 — Port Android

Port Android dari **Pro Evolution Soccer 2018** (Xbox 360, Eropa) yang berjalan
natif di HP ARM64. Kode PowerPC game ini dikompilasi ulang sejak awal ke C++
dengan XenonRecomp; runtime tuan rumah menangani kernel, GPU (Vulkan) dan
audio konsolnya, dan aplikasi Kotlin mengurus penyiapan, pengaturan dan
peluncuran.

Repo ini adalah rumah publik port oleh
[UnknuwProjects](https://github.com/UnknuwProjects). Port ini berdiri di atas
pekerjaan orang lain, dan kreditnya penting:

- Kompilasi ulang dan runtime-nya berasal dari PES 2017 Android recomp oleh
  PaulCombal, GuruMachanica dan para kontributor, yang dipelihara sebagai
  [dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp).
- Port PES 2018 dari pekerjaan itu adalah karya
  [sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp).
- Rilis Android ini — main langsung dari image disc, panel pause dalam game,
  terjemahan Bahasa Indonesia untuk game-nya sendiri, dukungan Mali dan
  sisanya di daftar bawah — adalah karya UnknuwProjects.

Driver GPU yang bisa diunduh juga karya orang lain: **MaliSX2** oleh
[bmdhacks](https://github.com/bmdhacks/malisx2) untuk GPU Mali, dan build
**Turnip** oleh [K11MCH1](https://github.com/K11MCH1/AdrenoToolsDrivers)
dan [StevenMXZ](https://github.com/StevenMXZ/freedreno_turnip-CI), dari
driver Freedreno milik Mesa, untuk GPU Adreno.

**Tidak ada data game yang disertakan atau dibagikan di sini.** Kamu butuh
salinan game milikmu sendiri; lihat *Yang kamu butuhkan*.

## Bedanya dari port aslinya

- **Main langsung dari image disc.** Arahkan aplikasi ke ISO milikmu dan
  main — tanpa install 7,3 GB. File game, simpanan dan log tinggal di folder
  bersama yang kamu pilih, di luar `Android/data`, jadi mencopot aplikasi
  tidak menghilangkan apa pun.
- **Game-nya berbahasa Indonesia.** 11.364 string milik game sendiri — menu,
  Liga Master, Menjadi Legenda, tips permainan, pesan sistem — diterjemahkan
  dan tertanam di APK. ISO tidak pernah diubah; terjemahannya dimuat sebagai
  overlay dan bisa dimatikan.
- **Aplikasi empat bahasa.** Launcher dan panel pause berbahasa Indonesia,
  Inggris, Spanyol dan Portugis, dipilih di satu tempat: satu pengaturan
  bahasa di launcher dan di panel mengatur antarmuka dan teks game sekaligus.
- **Panel pause bergaya game-nya sendiri.** Navy gelap dan cyan, seperti menu
  game-nya, dengan tab grafik, performa, kontrol, driver dan cheat (ukuran
  bola, penonton) — menggantikan dialog bawaan.
- **Dukungan Mali yang langsung bekerja.** MaliSX2 bisa diunduh dari dalam
  aplikasi, multisampling dijaga mati selama driver itu aktif (dia memang
  tidak mendukungnya), dan HP Mali mendapat bawaan yang disetel: batas 30 FPS
  dengan frame generation dan preset **Hemat performa** satu sentuh di panel.
- **Kontrol sentuh dengan L3 dan R3 tampil**, dalam layout Xbox maupun
  PlayStation, plus opsi fill screen untuk layar yang lebih sempit dari 16:9 ([#17](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/17), [#25](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/25)).
- **Perbaikan untuk issue yang dilaporkan** di proyek aslinya: impor DLC yang
  gagal di paket STFS besar ([#10](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/10)), deteksi fitur CPU yang salah baca di
  sebagian HP ([#16](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/16)), dan label dialog yang tampil tak terlihat.

## Jalan di HP nyata (10 Desember 2026)

Semua angka di sini dari log perangkat yang benar-benar sudah kami baca,
dengan pengaturan yang tercatat di log itu — bukan dari screenshot atau
tebakan. Pengaturan tiap hasil beda-beda dan HP memanas di pertandingan
panjang, jadi baca angkanya bareng pengaturannya. HP yang dilaporkan tanpa
log belum masuk daftar: kirim log lewat menu **Lapor Bug** di game dan
HP-mu bisa ditambahkan di sini dengan angka nyata.

<table>
<thead><tr><th>⚽ HP</th><th>Driver &amp; pengaturan</th><th>Pertandingan</th><th>Rasanya</th></tr></thead>
<tbody>
<tr><td><strong>HP tester · Adreno 830</strong></td><td>Turnip · kustom: internal 2x, skala render 100%, MSAA aktif</td><td align="center"><img alt="60-61 FPS" src="https://img.shields.io/badge/FPS-60--61-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Lancar</td></tr>
<tr><td><strong>Xiaomi 14T Pro · Mali-G720</strong></td><td>Exhibition · driver dan pengaturan tidak tercatat</td><td align="center"><img alt="60 FPS" src="https://img.shields.io/badge/FPS-60-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Lancar</td></tr>
<tr><td rowspan="3"><strong>Xiaomi 22101316G · Mali-G68</strong><br><sub>HP pengembangnya sendiri — satu HP, tiga pengaturan</sub></td><td>Driver bawaan · skala render 50% tetap, pertandingan panjang</td><td align="center"><img alt="53-61 FPS" src="https://img.shields.io/badge/FPS-53--61-7fb069?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Lancar</td></tr>
<tr><td>MaliSX2 · preset Sedang, batas 30 + frame generation</td><td align="center"><img alt="25-30 FPS" src="https://img.shields.io/badge/FPS-25--30-c9a227?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟡 Bisa dimainkan</td></tr>
<tr><td>Driver bawaan · skala render 63% + resolusi dinamis, batas 30 + frame generation, penonton mati</td><td align="center"><img alt="median 27 FPS, frame asli" src="https://img.shields.io/badge/FPS-27_median-e07b24?style=flat-square&labelColor=0b1e3a"><br><sub>frame asli</sub></td><td align="center">🟡 Bisa dimainkan</td></tr>
</tbody>
</table>

Frame generation menyisipkan frame buatan di antara frame asli, jadi batas
30 dengan frame generation terasa lebih halus dari jumlah frame aslinya
saja. Hasil di atas menyebut angka yang mana.

### Preset kualitas, dari paling ringan ke paling berat

Satu preset mengatur semua pengaturan performa dan grafis sekaligus;
mengubah salah satunya sesudah itu membuatnya jadi Kustom.

- `█████░░░░░` **Rata Tanah** — skala render 50%, penonton mati, target 30 FPS + frame generation
- `██████░░░░` **Rendah** — skala render 60%, penonton mati, target 30 FPS + frame generation
- `███████░░░` **Sedang** — skala render 75% (60% di Mali), penonton dikurangi, target 60 FPS (30 + frame generation di Mali)
- `████████░░` **Tinggi** — skala render 85% (70% di Mali), penonton penuh, target 60 FPS
- `██████████` **Rata Kanan** — skala render 100%, resolusi internal sampai 4x, penonton penuh, target 60 FPS

### Masalah yang diketahui

- Di HP lebar tampilan 3D melebar mengikuti bentuk layar, tapi HUD 16:9
  masih ikut meregang — radar dan bar-nya terlihat lebih lebar dari aslinya.
- Auto-save Liga Master harus dinyalakan di Detailed Settings game dan
  diikat dengan satu save manual dulu; replay di Liga Master belum bisa
  di-skip.
- Logo klub berlisensi tidak disertakan. Pasang patch logo atau edit dari
  menu Patch kalau mau.
- Saat MaliSX2 aktif, MSAA tetap mati — driver itu tidak mendukungnya.
- Sebagian komponen patch baru dapat nama kategorinya sesudah terinstal;
  sebelumnya jujur tertulis tidak dikenali.
- HP lama tanpa ARMv8.2 perlu APK `-compat` dari rilis.

## Yang kamu butuhkan

- HP **Android arm64**, disarankan Android 10 atau lebih baru, dengan Vulkan
  dan ruang kosong sekitar 10 GB.
- Salinan milikmu sendiri dari **PES 2018 untuk Xbox 360, Eropa** (XEX versi
  16). Region dan versi lain tidak akan bekerja — aplikasi memeriksa SHA-256
  executable-nya dan memberi tahu kalau milikmu berbeda. Image disc (ISO)
  maupun folder hasil ekstrak sama-sama bisa.

## Cara pasang

1. Unduh `PES2018.apk` dari
   [rilis terbaru](https://github.com/UnknuwProjects/PES2018-Port-Android/releases/latest)
   dan pasang. Android mungkin memintamu mengizinkan pemasangan dari file
   manager; Play Protect mungkin menawarkan memindai aplikasinya — itu wajar
   untuk aplikasi yang dipasang di luar Play Store.
2. Buka aplikasinya dan pilih folder tempat game-mu berada, atau file
   ISO-nya langsung.
3. Buka **Driver grafis** untuk melihat driver yang tersedia. Pilih driver yang ingin dipakai.
   - **Mali-G57, G68, G77, G78** — kalau **MaliSX2** belum ada di daftar, ketuk **Unduh driver**.
   - **Adreno** — kalau sudah punya ZIP Turnip yang cocok dari sumber tepercaya, ketuk **Impor driver (.zip)** dan pilih ZIP tanpa mengekstraknya. Kalau kamu pakai [Driver Driver](https://github.com/chosen-man/driver-driver/blob/main/docs/start/id.md), cek folder kreatornya.
   - Setelah diimpor, driver langsung terpilih. Untuk kembali ke **Driver bawaan HP**, ketuk baris pertama.
4. Ketuk **MAIN** untuk mulai. Panel pause terbuka di tengah pertandingan;
   preset Hemat performa ada di tab Performa-nya.

## Periksa unduhanmu

APK rilis ditandatangani dengan kunci proyek ini sendiri. Kalau sidik jari
APK yang kamu unduh berbeda dari ini, itu bukan dari sini:

```
SHA-256: 8F:D1:4C:92:1C:12:F6:54:99:42:74:A3:87:84:E4:1C:78:EF:FD:1A:0D:3A:F9:CF:D7:8A:87:B4:FB:AF:82:1E
```

## Dukungan

Laporan bug lewat [GitHub Issues](https://github.com/UnknuwProjects/PES2018-Port-Android/issues) —
laporan yang disertai model HP, versi Android dan log game (di folder `logs`
di samping game-mu) adalah laporan yang benar-benar bisa diperbaiki.

Kalau port ini berharga buatmu:
[Saweria](https://saweria.co/Unknuw) ·
[Sociabuzz](https://sociabuzz.com/unknuw/tribe)

## Lisensi

GPL-3.0 — lihat [LICENSE](LICENSE). Game-nya sendiri milik pemiliknya
masing-masing; tidak ada bagian darinya di repo ini.
