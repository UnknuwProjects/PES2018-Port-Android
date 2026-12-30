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

## Cómo corre en teléfonos reales (10 de diciembre de 2026)

Cada número de aquí viene de un registro de dispositivo que sí hemos
leído, con los ajustes que ese registro guardó, no de capturas ni
suposiciones. Los ajustes difieren entre resultados y los teléfonos se
calientan en un partido largo, así que lee cada número junto a su
configuración. Un teléfono reportado sin registro aún no aparece: envía
uno desde el menú **Reporte de errores** del juego y podrá añadirse aquí
con números reales.

<table>
<thead><tr><th>⚽ Teléfono</th><th>Driver y configuración</th><th>Partido</th><th>Sensación</th></tr></thead>
<tbody>
<tr><td><strong>Móvil de prueba · Adreno 830</strong></td><td>Turnip · personalizado: interno 2x, escena 100%, MSAA activado</td><td align="center"><img alt="60-61 FPS" src="https://img.shields.io/badge/FPS-60--61-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Fluido</td></tr>
<tr><td><strong>Xiaomi 14T Pro · Mali-G720</strong></td><td>Exhibition · driver y ajustes no registrados</td><td align="center"><img alt="60 FPS" src="https://img.shields.io/badge/FPS-60-1faa59?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Fluido</td></tr>
<tr><td rowspan="3"><strong>Xiaomi 22101316G · Mali-G68</strong><br><sub>el teléfono del desarrollador: un teléfono, tres configuraciones</sub></td><td>Driver de serie · escena 50% fija, partido largo</td><td align="center"><img alt="53-61 FPS" src="https://img.shields.io/badge/FPS-53--61-7fb069?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟢 Fluido</td></tr>
<tr><td>MaliSX2 · preajuste Medio, límite 30 + generación de fotogramas</td><td align="center"><img alt="25-30 FPS" src="https://img.shields.io/badge/FPS-25--30-c9a227?style=flat-square&labelColor=0b1e3a"></td><td align="center">🟡 Jugable</td></tr>
<tr><td>Driver de serie · escena 63% + resolución dinámica, límite 30 + generación de fotogramas, público desactivado</td><td align="center"><img alt="mediana de 27 FPS, fotogramas reales" src="https://img.shields.io/badge/FPS-27_mediana-e07b24?style=flat-square&labelColor=0b1e3a"><br><sub>fotogramas reales</sub></td><td align="center">🟡 Jugable</td></tr>
</tbody>
</table>

La generación de fotogramas inserta fotogramas creados entre los reales,
así que un límite de 30 con generación se siente más suave que el conteo
de fotogramas reales por sí solo. Los resultados de arriba dicen cuál es
cuál.

### Preajustes de calidad, del más ligero al más pesado

Un preajuste fija todos los ajustes de rendimiento y gráficos a la vez;
cambiar cualquiera después lo convierte en Personalizado.

- `█████░░░░░` **Mínimo** — escena 50%, público desactivado, objetivo 30 FPS + generación de fotogramas
- `██████░░░░` **Bajo** — escena 60%, público desactivado, objetivo 30 FPS + generación de fotogramas
- `███████░░░` **Medio** — escena 75% (60% en Mali), público reducido, objetivo 60 FPS (30 + generación de fotogramas en Mali)
- `████████░░` **Alto** — escena 85% (70% en Mali), público completo, objetivo 60 FPS
- `██████████` **Máximo** — escena 100%, resolución interna hasta 4x, público completo, objetivo 60 FPS

### Problemas conocidos

- En teléfonos anchos la vista 3D se ensancha con la pantalla, pero el HUD
  16:9 todavía se estira con ella: el radar y las barras se ven más anchos
  que en el original.
- El guardado automático de la Liga Master debe activarse en los Detailed
  Settings del juego y vincularse primero con un guardado manual; las
  repeticiones en la Liga Master aún no se pueden saltar.
- Los escudos de clubes con licencia no vienen incluidos. Instala un parche
  de escudos o de edición desde el menú Patch si los quieres.
- Con MaliSX2 activo, el MSAA permanece desactivado: ese controlador no lo
  soporta.
- Algunos componentes de parche solo reciben su categoría después de
  instalarse; antes se muestran honestamente como no reconocidos.
- Los teléfonos antiguos sin ARMv8.2 necesitan el APK `-compat` de la
  versión publicada.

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
3. Abre **Controlador gráfico** para ver los controladores disponibles y elegir uno.
   - **Mali-G57, G68, G77, G78** — si **MaliSX2** aún no aparece, toca **Descargar un controlador**.
   - **Adreno** — si ya tienes un ZIP de Turnip compatible de una fuente de confianza, toca **Importar un controlador (.zip)** y elige el ZIP sin descomprimirlo. Si lo guardaste con [Driver Driver](https://github.com/chosen-man/driver-driver/blob/main/docs/start/es.md), busca la carpeta del creador.
   - Al importar el ZIP, el controlador queda seleccionado. Para volver a usar **El controlador del teléfono**, toca la primera fila.
4. Toca **JUGAR** para empezar. El panel de pausa se abre durante el partido;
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
