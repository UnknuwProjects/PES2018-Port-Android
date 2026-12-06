# PES 2018 Android (recompilación de Xbox 360 → ARM64)

Una recompilación anticipada (ahead-of-time) de *Pro Evolution Soccer 2018* (Xbox 360) a código ARM64 nativo para Android.
El código PowerPC del juego se traduce a C++ con [XenonRecomp](https://github.com/hedge-dev/XenonRecomp)
y se compila con el Android NDK. Un motor anfitrión sustituye al kernel de la consola, su GPU (Vulkan) y su audio,
y una app de Kotlin instala los archivos del juego, configura la ejecución y arranca la biblioteca nativa. La app también
instala [paquetes de datos de parche](docs/patches.md) junto al juego, hace copias de las partidas guardadas y exporta un
informe de diagnósticos.

Este es el fork mantenido de **PES 2018** de
[dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp), portado a PES 2018 por
[sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp). La build de PES 2017 vive en el proyecto original;
esta rama ejecuta solo PES 2018, con su propio paquete (`com.unknuw.pes2018.unofficial`). El trabajo de Android en
este árbol — jugar directamente desde la imagen de disco, el texto del juego en indonesio, el panel de
pausa y el soporte para Mali — es de UnknuwProjects; su casa pública es
[PES2018-Port-Android](https://github.com/UnknuwProjects/PES2018-Port-Android).

Estado: trabajo en curso. El port arranca hasta la pantalla de título y juega un partido de Exhibición a 60 FPS en un
Xiaomi 14T Pro (Dimensity 9300+, Mali-G720, Android 16); una sesión de tres horas transcurrió sin problemas, con
el rendimiento limitado por el calor del teléfono antes que por el código. Otros modos y los ciclos de guardado
aún no están verificados. [docs/PES2018.md](docs/PES2018.md) dice exactamente qué funciona y qué queda.

Necesitas tu propia copia del juego. Nada de él está en este repositorio.

## Inicio rápido

1. **Revisa tu teléfono:** Android arm64 8.0 o más reciente con Vulkan, y unos 10 GB de almacenamiento libre (los archivos
   del juego ocupan unos 7,3 GB). El teléfono probado es un Xiaomi 14T Pro.
2. **Consigue los archivos del juego:** mira [Qué copia del juego necesitas](#qué-copia-del-juego-necesitas) más abajo, y
   cópialos al teléfono.
3. **Instala la app:** instala el APK desde
   [la última versión](https://github.com/sharifhidayatulloh/pes2018-recomp/releases/latest)
   (`PES2018-recomp-<version>-patches.apk`) por USB o abriéndolo en el teléfono, o compílala desde `android/`
   con `./gradlew :app:assembleRelease` (ver [Compilación](#compilación)). Permite instalaciones desde tu gestor de archivos si lo pide.
4. **Instala el juego:** abre **AJUSTES → ARCHIVOS DEL JUEGO** y toca **Instalar los archivos del juego** (o toca **JUGAR**
   cuando la app ya haya encontrado una imagen de disco). En la pantalla de instalación elige **Explorar el almacenamiento del teléfono** (o
   **Elegir con la app Archivos**), escoge el ISO o la carpeta extraída, y toca **Instalar**. Si se detiene, empieza
   de nuevo: continúa desde lo copiado.
5. **Elige un preajuste:** abre **AJUSTES**; la app sugiere Alto, Medio o Bajo para tu teléfono. Baja la calidad
   de renderizado o desactiva el multisampling si el partido se entrecorta.
6. **Juega:** toca **JUGAR**. Usa los botones en pantalla (pausa y elige **Editar controles** para moverlos) o
   conecta un mando.
7. **Instala un parche (opcional):** abre **PARCHES** y toca **INSTALAR PARCHE**. Elige el paquete tal como se descargó
   (ZIP, RAR o 7z) o la carpeta donde se extrajo; el origen se escanea antes de escribir nada, y después
   **INSTALAR PARCHE** copia el paquete de datos (FL, ONFIRE, SIMPLE y similares) y el guardado de edición junto al juego.
   **RESTAURAR ANTERIOR** devuelve la ranura que había. **AJUSTES → ARCHIVOS DEL JUEGO** muestra la carpeta del juego, el
   espacio que usa cada parte y un resumen de parches de solo lectura. La forma de la carpeta, los pasos de importación y cada rechazo están
   en [docs/patches.md](docs/patches.md).
8. **Haz copia de tus partidas:** **AJUSTES → ARCHIVOS DEL JUEGO → Datos guardados → Copia de seguridad…** crea un zip que puedes guardar en
   Descargas o Drive; **Restaurar partidas…** devuelve una y aparta las partidas actuales junto a ellas.
9. **Si algo sale mal:** abre **REGISTRO** para un resumen corto, comparte el registro completo o toca **Exportar informe**
   para un ZIP de diagnósticos.

## Qué copia del juego necesitas

El código recompilado se hace desde un ejecutable exacto, así que la copia tiene que coincidir con él.

- **Juego y versión:** *Pro Evolution Soccer 2018* para **Xbox 360, Europe** (el `default.xex` de unos 32 MB,
  XEX versión 16, desde el que se construyó este repositorio). Otras regiones, otras versiones, las versiones de PC o PS4,
  y otros juegos no funcionarán. La app comprueba `default.xex` por su SHA-256 y te avisa cuando es
  otro distinto. El port ejecuta la build del disco; una actualización de título no forma parte de él.
- **Tu propio volcado:** ripea tu propio disco. Nada del juego se distribuye aquí.
- **La misma copia para la build y el teléfono:** el APK se recompila desde un `default.xex` concreto, así que si lo
  compilas tú, usa el mismo volcado de disco que instalas en el teléfono.

Cualquiera de las dos formas vale:

| Forma | Qué debe contener | Notas |
|---|---|---|
| **Imagen de disco** (`.iso`) | una imagen de disco de Xbox 360 del juego, de al menos 500 MB | el instalador la lee directamente y copia solo lo que el juego necesita |
| **Carpeta extraída** | `default.xex`, cada archivo `.cpk` (36 en el disco europeo) y el archivo `nxeart`, juntos en una carpeta | elige la carpeta que guarda el propio `default.xex`, no su carpeta superior |

Solo se copian `default.xex`, los archivos `.cpk` y `nxeart`. El resto del contenido del disco (como `$SystemUpdate`) se
ignora, así que da igual que esté o no. El conjunto completo ocupa unos 7,3 GB, así que cuenta con unos 10 GB libres
durante la instalación. Extrae el disco entero, no una selección de los archivos `.cpk`.

## Compilación

```bash
GAME=../GAME ./build.sh            # recompile PPC -> C++ and build libpes17.so (arm64-v8a)
tools/deploy.sh                    # runtime-only rebuild, package, install and launch on the connected phone
```

`GAME` es la carpeta que guarda el `default.xex` del disco. La primera compilación completa recompila todo `ppc/`; las
reconstrucciones posteriores solo del motor son mucho más rápidas. `RECOMPILE_ONLY=1` se detiene tras generar el C++,
`DIAGNOSTICS=ON` compila el motor con trazas, volcados e informes, y
`PROFILE=safe|balanced|aggressive` cambia el tamaño del código generado por cuánto del archivo de registros del invitado
permanece en variables locales ([docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md)). El APK se compila desde `android/` con
Gradle. Los archivos del juego van a `Android/data/com.unknuw.pes2018.unofficial/files/game/` (unos 7,3 GB; cuenta con unos 10 GB libres).

## Características

- **Instalación desde la app:** elige tu carpeta de disco o tu ISO; una copia interrumpida continúa donde se detuvo.
- **Gestor de parches:** PARCHES instala un paquete de datos y un guardado de edición junto al juego, escanea el origen antes
  de escribir, guarda una versión anterior por ranura, y puede quitarla o restaurarla. Los archivos CON/STFS exteriores de un parche
  se desempaquetan a los CPK interiores y a `DpFileList.bin`. Cómo instalar un parche:
  [docs/patches.md](docs/patches.md).
- **Archivos del juego:** AJUSTES → ARCHIVOS DEL JUEGO muestra la carpeta del juego, el espacio que usa cada parte y un resumen
  de solo lectura del parche instalado.
- **Ajustes de imagen:** resolución de pantalla, multiplicador de renderizado interno (de 1x a 3x), calidad de renderizado del partido, FSR
  con escalado de nitidez, multisampling para líneas del campo limpias, y un balón de partido más grande que se sigue mejor en una
  pantalla pequeña.
- **Panorámica:** en una pantalla más ancha que 16:9 las cámaras del juego se ensanchan, para que la vista llene la pantalla
  en lugar de mostrar bandas negras.
- **Preajustes de rendimiento:** Alto, Medio y Bajo, elegidos según cómo es tu teléfono. Medio y Bajo bajan
  la calidad de imagen cuando el teléfono se calienta o la GPU se queda atrás, para mantener la tasa de fotogramas más estable.
- **Límite de FPS:** de 30 a 60, donde 60 es el propio ritmo de la consola y también sin límite.
- **Controles táctiles:** botones en pantalla que puedes mover, redimensionar y ocultar.
- **Mando:** los mandos físicos funcionan, incluida una opción que hace del mando el jugador 2 mientras los controles táctiles
  siguen siendo el jugador 1.
- **Controlador GPU personalizado:** importa un controlador Turnip (`.zip`) en teléfonos Adreno para mejor velocidad o compatibilidad.
- **Copia y restauración de partidas:** Master League, Become a Legend, datos de edición y ajustes en un solo zip, con una copia
  tomada automáticamente cada vez que juegas (se conservan las últimas cinco).
- **Soporte:** un visor de registro con un resumen corto de errores, compartir el registro completo, un ZIP de diagnósticos desde
  REGISTRO → Exportar informe, y borrar la caché de shaders o los registros.
- **Más fluido y ligero:** las pipelines construidas se guardan en disco y se reutilizan en el próximo arranque, y la caché de texturas se
  dimensiona según la memoria del teléfono.

## Informar de un fallo

Un informe sin pruebas es una suposición. En la app, abre **REGISTRO** y elige **Exportar informe**; el ZIP guarda los
registros, la línea de tiempo de eventos, el estado de los parches, los motivos de salida de Android y cualquier bloqueo del hilo principal. No contiene
archivos del juego, partidas ni datos de cuentas: las rutas y los nombres se redactan o se omiten.

Adjunta ese ZIP a un issue nuevo y di:

1. la versión de la app del pie (por ejemplo `0.2.9-patches · build 17`);
2. el teléfono, el SoC y la versión de Android;
3. los pasos exactos, y dónde se detuvo;
4. si hay un paquete de datos instalado, y cuál (ver [docs/patches.md](docs/patches.md)).

Si la app falló antes de que existiera la exportación, el próximo arranque ofrece el último fallo; exporta desde ahí.

## Qué necesitas para compilarlo

| Requisito | Para qué se usa |
|---|---|
| Anfitrión macOS o Linux, `cmake`, `ninja`, `clang`, `python3` 3.10+, `git` | compilación del recompilador, generadores, `build.sh` |
| Android NDK 28.x (`28.2.13676358`), Android SDK plataforma 35, JDK 17 | biblioteca nativa y app Gradle (`minSdk` 26, solo arm64-v8a) |
| Un teléfono Android con Vulkan 1.0+, `adb` | ejecutar y perfilar; probado en un Xiaomi 14T Pro |
| Tus propios archivos del disco de PES 2018 (Xbox 360, Europe), `default.xex` | la entrada del recompilador |
| Red en la primera compilación | CMake descarga SDL3 y Dear ImGui |

## Documentación

| | |
|---|---|
| [docs/PES2018.md](docs/PES2018.md) | el port de 2018: entrada, estado, importador de parches, límites |
| [docs/patches.md](docs/patches.md) | instalar un paquete de datos de parche: la forma de la carpeta, los pasos, los errores |
| [release/BUILD-2018.md](release/BUILD-2018.md) | la build 0.2.x: APK, resultados de la pipeline, pasos de prueba en el teléfono |
| [docs/performance.md](docs/performance.md) | mediciones dentro del partido en el teléfono |
| [docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md) | hallazgos del recompilador y opciones de la pipeline |
| [docs/runtime.md](docs/runtime.md), [rendering](docs/rendering.md), [shaders](docs/shaders.md), [textures](docs/textures.md), [audio](docs/audio.md), [d3d9-seam](docs/d3d9-seam.md) | cómo el motor sustituye a la consola |
| [docs/switches.md](docs/switches.md) | interruptores del motor `PES17_*` (el prefijo es del motor, no del título) |
| [docs/pillars/](docs/pillars/README.md) | la hoja de ruta de rendimiento móvil |
| [.claude/docs/](.claude/docs/) | traspasos de sesión de Claude y notas de investigación: configuración de dispositivos, herramientas, issues abiertos |

## Créditos

Este port se apoya en el trabajo de otras personas.

- **[XenonRecomp](https://github.com/hedge-dev/XenonRecomp)** de hedge-dev: el recompilador PowerPC → C++ y
  XenonAnalyse, incluido en `third_party/XenonRecomp` con correcciones locales (ver `UPSTREAM.md` allí). Agrupa
  [fmt](https://github.com/fmtlib/fmt), [libmspack](https://github.com/kyz/libmspack),
  [simde](https://github.com/simd-everywhere/simde), [tiny-AES-c](https://github.com/kokke/tiny-AES-c),
  [toml++](https://github.com/marzer/tomlplusplus) y [xxHash](https://github.com/Cyan4973/xxHash).
- **[mw2-recompiled](https://github.com/PaulCombal/mw2-recompiled)** de PaulCombal y colaboradores (y
  GuruMachanica y colaboradores), GPL-3.0: la estructura sobre la que se construyó este port. Su motor de Xbox 360 (kernel,
  XAM, procesador de comandos de GPU, traductor de shaders Xenos, renderizador Vulkan, launcher) se adaptó para este port de PES.
- **[Xenia](https://xenia.jp)** y sus colaboradores: la referencia para el comportamiento del kernel de Xbox 360, la GPU Xenos,
  los formatos de textura y el decodificador XMA; `third_party/ffmpeg-xenia` es el subconjunto de FFmpeg de Xenia para XMA.
- **ReXGlue SDK**: motor de recompilación hermano con el que nos comparamos
  ([.claude/docs/REXGLUE-EVALUATION.md](.claude/docs/REXGLUE-EVALUATION.md)); el SPIR-V de FSR 1 en `runtime/gpu/vulkan/ffx/`
  procede de su SDK.
- **AMD FidelityFX Super Resolution 1** (EASU/RCAS, MIT): el escalador opcional.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)** de bylaws: cargar controladores Vulkan Adreno personalizados.
- **[SDL3](https://libsdl.org)**, **[Dear ImGui](https://github.com/ocornut/imgui)**,
  **[FFmpeg](https://ffmpeg.org)**, **[RenderDoc](https://renderdoc.org)** (`renderdoc_app.h`, captura de GPU).
- **Barlow Condensed** (Jeremy Tribby, SIL OFL 1.1; `third_party/fonts`): la tipografía del launcher.
- **Android NDK / SDK / Gradle** y las cabeceras de **Khronos Vulkan** y las herramientas SPIR-V.
- **Konami**: *Pro Evolution Soccer 2018* es su juego y su propiedad. Este proyecto no contiene nada de él y
  no está afiliado a Konami ni respaldado por ella. El icono de la app (dibujado por `tools/make_artwork.py`), el fondo
  del menú y la marca verbal son obra original; el nombre del juego solo se usa para decir qué ejecuta.

## Licencia

GPL-3.0-only, ver [LICENSE](LICENSE).
