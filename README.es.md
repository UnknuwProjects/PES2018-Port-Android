# PES 2018 — Port para Android

Un port para Android de **Pro Evolution Soccer 2018** (Xbox 360, Europa) que
funciona de forma nativa en teléfonos ARM64. El código PowerPC del juego se
recompila por adelantado a C++ con XenonRecomp; un runtime anfitrión cubre el
kernel, la GPU (Vulkan) y el audio de la consola, y una app en Kotlin se
encarga de la instalación, los ajustes y el inicio.

Este repositorio es la casa pública del port de
[UnknuwProjects](https://github.com/UnknuwProjects). Se apoya en el trabajo
de otros, y el crédito importa:

- La recompilación y el runtime vienen del recomp de PES 2017 para Android
  de PaulCombal, GuruMachanica y colaboradores, mantenido como
  [dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp).
- El port a PES 2018 de ese trabajo es de
  [sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp).
- Esta versión de Android — jugar directamente desde la imagen de disco, el
  panel de pausa dentro del juego, la traducción del propio juego, el
  soporte para Mali y el resto de la lista — es de UnknuwProjects.

Los drivers de GPU descargables también son trabajo de otros: **MaliSX2**
de [bmdhacks](https://github.com/bmdhacks/malisx2) para GPU Mali, y las
builds de **Turnip** de [K11MCH1](https://github.com/K11MCH1/AdrenoToolsDrivers)
y [StevenMXZ](https://github.com/StevenMXZ/freedreno_turnip-CI), del driver
Freedreno de Mesa, para GPU Adreno.

**Aquí no se incluye ni se distribuye ningún dato del juego.** Necesitas tu
propia copia; mira *Qué necesitas*.

## Qué cambia frente al port original

- **Juega directamente desde la imagen de disco.** Apunta la app a tu ISO y
  juega, sin instalar 7,3 GB. Los archivos del juego, las partidas guardadas
  y los registros viven en una carpeta compartida que tú eliges, fuera de
  `Android/data`, así que desinstalar la app no pierde nada.
- **El juego habla indonesio.** 11.364 textos del propio juego — menús, Liga
  Máster, Ser una Leyenda, consejos de juego, mensajes del sistema — están
  traducidos e incluidos en el APK. La ISO nunca se modifica; la traducción
  se carga como una capa y se puede desactivar.
- **La app en cuatro idiomas.** El launcher y el panel de pausa hablan
  indonesio, inglés, español y portugués, elegidos en un solo lugar: un único
  ajuste de idioma en el launcher y en el panel controla la interfaz y el
  texto del juego a la vez.
- **Un panel de pausa con el estilo del juego.** Azul marino oscuro y cian,
  como los menús del juego, con pestañas de gráficos, rendimiento,
  controles, drivers y trucos (tamaño del balón, público), en lugar del
  diálogo de serie.
- **Soporte para Mali que funciona desde el principio.** MaliSX2 se puede
  descargar desde la propia app, el multisampling se mantiene desactivado
  mientras está activo (no lo soporta) y los teléfonos Mali reciben ajustes
  afinados: límite de 30 FPS con generación de fotogramas y un preset de
  **ahorro de rendimiento** de un toque en el panel.
- **Controles táctiles con L3 y R3 visibles**, en disposición Xbox y
  PlayStation, además de una opción de pantalla completa para pantallas más
  estrechas que 16:9 ([#17](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/17), [#25](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/25)).
- **Correcciones de problemas reportados** en el proyecto original: la
  importación de DLC que fallaba con paquetes STFS grandes ([#10](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/10)), la
  detección de funciones de la CPU que fallaba en algunos teléfonos ([#16](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/16)) y
  etiquetas de diálogo que se renderizaban invisibles.

## Qué necesitas

- Un teléfono **Android arm64**, se recomienda Android 10 o más reciente,
  con Vulkan y unos 10 GB de espacio libre.
- Tu propia copia de **PES 2018 para Xbox 360, Europa** (XEX versión 16).
  Otras regiones y versiones no funcionarán: la app comprueba el SHA-256 del
  ejecutable y te avisa si el tuyo es distinto. Sirve tanto una imagen de
  disco (ISO) como la carpeta extraída.

## Instalación

1. Descarga `PES2018.apk` desde la
   [última versión](https://github.com/UnknuwProjects/PES2018-Port-Android/releases/latest)
   e instálalo. Android puede pedirte que permitas instalaciones desde tu
   gestor de archivos; Play Protect puede ofrecer analizar la app, algo
   normal en apps instaladas fuera de Play Store.
2. Abre la app y elige la carpeta donde está tu juego, o el propio archivo
   ISO.
3. En un teléfono Mali, abre la pantalla **Driver** y descarga **MaliSX2**:
   en la mayoría de GPU Mali se nota mucho más fluido que el driver de serie.
4. Toca **Kick Off** y a jugar. El panel de pausa se abre durante el partido;
   el preset de ahorro está en su pestaña Rendimiento.

## Verifica tu descarga

Los APK de lanzamiento se firman con la clave propia del proyecto. Si la
huella del APK que descargaste es otra, no viene de aquí:

```
SHA-256: 8F:D1:4C:92:1C:12:F6:54:99:42:74:A3:87:84:E4:1C:78:EF:FD:1A:0D:3A:F9:CF:D7:8A:87:B4:FB:AF:82:1E
```

## Soporte

Los informes de errores van por [GitHub Issues](https://github.com/UnknuwProjects/PES2018-Port-Android/issues) — un informe con el modelo de tu teléfono, la
versión de Android y el registro del juego (en la carpeta `logs` junto a tu
juego) es un informe que sí se puede corregir.

Si el port te ha servido de algo:
[Saweria](https://saweria.co/Unknuw) ·
[Sociabuzz](https://sociabuzz.com/unknuw/tribe)

## Licencia

GPL-3.0 — mira [LICENSE](LICENSE). El juego pertenece a sus respectivos
propietarios; nada de él está en este repositorio.
