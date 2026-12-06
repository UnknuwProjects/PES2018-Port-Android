# PES 2018 Android (recompilação de Xbox 360 → ARM64)

Uma recompilação ahead-of-time do *Pro Evolution Soccer 2018* (Xbox 360) para código ARM64 nativo para Android.
O código PowerPC do jogo é traduzido para C++ com o [XenonRecomp](https://github.com/hedge-dev/XenonRecomp)
e compilado com o Android NDK. Um runtime anfitrião substitui o kernel do console, a GPU (Vulkan) e o áudio,
e um app em Kotlin instala os arquivos do jogo, configura a execução e inicia a biblioteca nativa. O app também
instala [pacotes de dados de patch](docs/patches.md) ao lado do jogo, faz backup dos saves e exporta um
relatório de diagnósticos.

Este é o fork mantido de **PES 2018** do
[dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp), portado para o PES 2018 por
[sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp). A build do PES 2017 vive no projeto original;
este branch roda só o PES 2018, com seu próprio pacote (`com.unknuw.pes2018.unofficial`). O trabalho de Android
nesta árvore — jogar direto da imagem de disco, o texto do jogo em indonésio, o painel de pausa e o
suporte a Mali — é de UnknuwProjects; sua casa pública é
[PES2018-Port-Android](https://github.com/UnknuwProjects/PES2018-Port-Android).

Status: trabalho em andamento. O port abre até a tela de título e joga uma partida de Exhibition a 60 FPS em um
Xiaomi 14T Pro (Dimensity 9300+, Mali-G720, Android 16); uma sessão de três horas rodou sem problemas, com
o desempenho limitado pelo calor do celular antes de ser limitado pelo código. Outros modos e ciclos de save
ainda não foram verificados. [docs/PES2018.md](docs/PES2018.md) diz exatamente o que funciona e o que falta.

Você precisa da sua própria cópia do jogo. Nada dele está neste repositório.

## Início rápido

1. **Verifique seu celular:** Android arm64 8.0 ou mais recente com Vulkan, e cerca de 10 GB de armazenamento livre (os arquivos
   do jogo têm cerca de 7,3 GB). O celular testado é um Xiaomi 14T Pro.
2. **Pegue os arquivos do jogo:** veja [Qual cópia do jogo você precisa](#qual-cópia-do-jogo-você-precisa) abaixo, e
   copie-os para o celular.
3. **Instale o app:** instale o APK do
   [lançamento mais recente](https://github.com/sharifhidayatulloh/pes2018-recomp/releases/latest)
   (`PES2018-recomp-<version>-patches.apk`) por USB ou abrindo-o no celular, ou compile de `android/`
   com `./gradlew :app:assembleRelease` (ver [Compilação](#compilação)). Permita instalações do seu gerenciador de arquivos, se pedido.
4. **Instale o jogo:** abra **CONFIGURAÇÕES → ARQUIVOS DO JOGO** e toque em **Instalar os arquivos do jogo** (ou toque em **JOGAR**
   quando o app já tiver encontrado uma imagem de disco). Na tela de instalação, escolha **Explorar o armazenamento do celular** (ou
   **Escolher com o app Arquivos**), selecione o ISO ou a pasta extraída, e toque em **Instalar**. Se parar, comece
   de novo: ele continua do que foi copiado.
5. **Escolha uma predefinição:** abra **CONFIGURAÇÕES**; o app sugere Alta, Média ou Baixa para o seu celular. Reduza a
   qualidade de renderização ou desligue o multisampling se a partida engasgar.
6. **Jogue:** toque em **JOGAR**. Use os botões na tela (pause e escolha **Editar controles** para movê-los) ou
   conecte um controle.
7. **Instale um patch (opcional):** abra **PATCHES** e toque em **INSTALAR PATCH**. Escolha o pacote do jeito que foi baixado
   (ZIP, RAR ou 7z) ou a pasta onde ele foi extraído; a origem é escaneada antes que qualquer coisa seja gravada, e então
   **INSTALAR PATCH** copia o pacote de dados (FL, ONFIRE, SIMPLE e similares) e o save de edição para ao lado do jogo.
   **RESTAURAR ANTERIOR** traz de volta o slot que estava lá. **CONFIGURAÇÕES → ARQUIVOS DO JOGO** mostra a pasta do jogo, o
   espaço que cada parte usa e um resumo de patches somente leitura. O formato da pasta, os passos de importação e cada recusa estão
   em [docs/patches.md](docs/patches.md).
8. **Faça backup dos seus saves:** **CONFIGURAÇÕES → ARQUIVOS DO JOGO → Dados salvos → Fazer backup dos saves…** cria um zip que você pode guardar em
   Downloads ou no Drive; **Restaurar saves…** traz um de volta e põe os saves atuais de lado, ao lado deles.
9. **Se algo der errado:** abra **LOG** para um resumo curto, compartilhe o log inteiro ou toque em **Exportar relatório**
   para um ZIP de diagnósticos.

## Qual cópia do jogo você precisa

O código recompilado é feito a partir de um executável exato, então a cópia precisa corresponder a ele.

- **Jogo e versão:** *Pro Evolution Soccer 2018* para **Xbox 360, Europe** (o `default.xex` de cerca de 32 MB,
  XEX versão 16, a partir do qual este repositório foi construído). Outras regiões, outras versões, os lançamentos de PC ou PS4,
  e outros jogos não funcionarão. O app verifica o `default.xex` pelo SHA-256 dele e avisa quando é
  outro. O port roda a build do disco; uma title update não faz parte dele.
- **Seu próprio dump:** ripeie seu próprio disco. Nada do jogo é distribuído aqui.
- **A mesma cópia para a build e o celular:** o APK é recompilado a partir de um `default.xex` específico, então, se você
  compilá-lo, use o mesmo dump de disco que instala no celular.

Qualquer uma das duas formas serve:

| Forma | O que precisa conter | Notas |
|---|---|---|
| **Imagem de disco** (`.iso`) | uma imagem de disco do Xbox 360 do jogo, de pelo menos 500 MB | o instalador a lê direto e copia só o que o jogo precisa |
| **Pasta extraída** | `default.xex`, cada arquivo `.cpk` (36 no disco europeu) e o arquivo `nxeart`, juntos numa pasta | escolha a pasta que guarda o próprio `default.xex`, não a pasta pai dela |

Só `default.xex`, os arquivos `.cpk` e `nxeart` são copiados. Outro conteúdo do disco (como `$SystemUpdate`) é
ignorado, então não importa se está lá ou não. O conjunto completo tem cerca de 7,3 GB, então conte com cerca de 10 GB livres
durante a instalação. Extraia o disco inteiro, não uma seleção dos arquivos `.cpk`.

## Compilação

```bash
GAME=../GAME ./build.sh            # recompile PPC -> C++ and build libpes17.so (arm64-v8a)
tools/deploy.sh                    # runtime-only rebuild, package, install and launch on the connected phone
```

`GAME` é a pasta que guarda o `default.xex` do disco. A primeira compilação completa recompila todo o `ppc/`; reconstruções
posteriores só do runtime são muito mais rápidas. `RECOMPILE_ONLY=1` para depois que o C++ é gerado,
`DIAGNOSTICS=ON` compila o runtime com rastros, dumps e relatórios, e
`PROFILE=safe|balanced|aggressive` troca o tamanho do código gerado por quanto do arquivo de registradores do convidado
fica em variáveis locais ([docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md)). O APK é compilado de `android/` com
Gradle. Os arquivos do jogo vão para `Android/data/com.unknuw.pes2018.unofficial/files/game/` (cerca de 7,3 GB; conte com cerca de 10 GB livres).

## Recursos

- **Instalação pelo app:** escolha sua pasta de disco ou ISO; uma cópia interrompida continua de onde parou.
- **Gerenciador de patches:** PATCHES instala um pacote de dados e um save de edição ao lado do jogo, escaneia a origem antes
  de gravar, mantém uma versão anterior por slot, e pode removê-la ou restaurá-la. Os arquivos CON/STFS externos de um patch
  são desempacotados para os CPKs internos e o `DpFileList.bin`. Como instalar um patch:
  [docs/patches.md](docs/patches.md).
- **Arquivos do jogo:** CONFIGURAÇÕES → ARQUIVOS DO JOGO mostra a pasta do jogo, o espaço que cada parte usa e um resumo
  somente leitura do patch instalado.
- **Configurações de imagem:** resolução da tela, multiplicador de renderização interna (de 1x a 3x), qualidade de renderização da partida, FSR
  com upscale de nitidez, multisampling para linhas do gramado limpas, e uma bola de partida maior, mais fácil de acompanhar numa
  tela pequena.
- **Widescreen:** numa tela mais larga que 16:9, as câmeras do jogo são alargadas, para a vista preencher a tela
  em vez de mostrar faixas pretas.
- **Predefinições de desempenho:** Alta, Média e Baixa, escolhidas pelo que seu celular parece. Média e Baixa reduzem
  a qualidade de imagem quando o celular esquenta ou a GPU fica para trás, para manter a taxa de quadros mais estável.
- **Limite de FPS:** de 30 a 60, onde 60 é o próprio ritmo do console e também sem limite.
- **Controles de toque:** botões na tela que você pode mover, redimensionar e ocultar.
- **Controle:** controles físicos funcionam, incluindo uma opção que torna o controle o jogador 2 enquanto os controles de toque
  continuam sendo o jogador 1.
- **Driver de GPU personalizado:** importe um driver Turnip (`.zip`) em celulares Adreno para melhor velocidade ou compatibilidade.
- **Backup e restauração de saves:** Master League, Become a Legend, dados de edição e configurações num único zip, com uma cópia
  feita automaticamente a cada pontapé inicial (as últimas cinco são mantidas).
- **Suporte:** um visualizador de log com um resumo curto de erros, compartilhamento do log inteiro, um ZIP de diagnósticos em
  LOG → Exportar relatório, e limpar o cache de shaders ou os logs.
- **Mais suave e leve:** pipelines construídas são guardadas em disco e reutilizadas no próximo início, e o cache de texturas é
  dimensionado a partir da memória do celular.

## Relatar um bug

Um relato sem evidência é um palpite. No app, abra **LOG** e escolha **Exportar relatório**; o ZIP guarda os
logs, a linha do tempo de eventos, o estado dos patches, os motivos de saída do Android e qualquer travamento da thread principal. Ele não contém
arquivos do jogo, saves ou dados de conta — caminhos e nomes são redigidos ou omitidos.

Anexe esse ZIP a uma nova issue e diga:

1. a versão do app do rodapé (por exemplo `0.2.9-patches · build 17`);
2. o celular, o SoC e a versão do Android;
3. os passos exatos, e onde parou;
4. se um pacote de dados está instalado, e qual (ver [docs/patches.md](docs/patches.md)).

Se o app travou antes de a exportação existir, o próximo início oferece o último travamento; exporte de lá.

## O que você precisa para compilar

| Requisito | Usado para |
|---|---|
| Anfitrião macOS ou Linux, `cmake`, `ninja`, `clang`, `python3` 3.10+, `git` | compilação do recompilador, geradores, `build.sh` |
| Android NDK 28.x (`28.2.13676358`), Android SDK plataforma 35, JDK 17 | biblioteca nativa e app Gradle (`minSdk` 26, só arm64-v8a) |
| Um celular Android com Vulkan 1.0+, `adb` | rodar e perfilar; testado em um Xiaomi 14T Pro |
| Seus próprios arquivos do disco do PES 2018 (Xbox 360, Europe), `default.xex` | a entrada do recompilador |
| Rede na primeira compilação | O CMake busca SDL3 e Dear ImGui |

## Documentação

| | |
|---|---|
| [docs/PES2018.md](docs/PES2018.md) | o port de 2018: entrada, status, importador de patches, limites |
| [docs/patches.md](docs/patches.md) | instalar um pacote de dados de patch: o formato da pasta, os passos, os erros |
| [release/BUILD-2018.md](release/BUILD-2018.md) | a build 0.2.x: APK, resultados da pipeline, passos de teste no celular |
| [docs/performance.md](docs/performance.md) | medições dentro da partida no celular |
| [docs/RECOMP_RESEARCH.md](docs/RECOMP_RESEARCH.md) | descobertas do recompilador e opções da pipeline |
| [docs/runtime.md](docs/runtime.md), [rendering](docs/rendering.md), [shaders](docs/shaders.md), [textures](docs/textures.md), [audio](docs/audio.md), [d3d9-seam](docs/d3d9-seam.md) | como o runtime substitui o console |
| [docs/switches.md](docs/switches.md) | interruptores do runtime `PES17_*` (o prefixo é do runtime, não do título) |
| [docs/pillars/](docs/pillars/README.md) | o roteiro de desempenho mobile |
| [.claude/docs/](.claude/docs/) | passagens de sessão do Claude e notas de pesquisa: configuração de dispositivos, ferramentas, issues abertas |

## Créditos

Este port se apoia no trabalho de outras pessoas.

- **[XenonRecomp](https://github.com/hedge-dev/XenonRecomp)** de hedge-dev: o recompilador PowerPC → C++ e
  o XenonAnalyse, incluídos em `third_party/XenonRecomp` com correções locais (ver `UPSTREAM.md` lá). Ele agrupa
  [fmt](https://github.com/fmtlib/fmt), [libmspack](https://github.com/kyz/libmspack),
  [simde](https://github.com/simd-everywhere/simde), [tiny-AES-c](https://github.com/kokke/tiny-AES-c),
  [toml++](https://github.com/marzer/tomlplusplus) e [xxHash](https://github.com/Cyan4973/xxHash).
- **[mw2-recompiled](https://github.com/PaulCombal/mw2-recompiled)** de PaulCombal e contribuidores (e
  GuruMachanica e contribuidores), GPL-3.0: a estrutura sobre a qual este port foi construído. O runtime de Xbox 360 dele (kernel,
  XAM, processador de comandos da GPU, tradutor de shaders Xenos, renderizador Vulkan, launcher) foi adaptado para este port do PES.
- **[Xenia](https://xenia.jp)** e seus contribuidores: a referência para o comportamento do kernel do Xbox 360, a GPU Xenos,
  os formatos de textura e o decodificador XMA; `third_party/ffmpeg-xenia` é o subconjunto do FFmpeg da Xenia para XMA.
- **ReXGlue SDK**: runtime de recompilação irmão com o qual nos comparamos
  ([.claude/docs/REXGLUE-EVALUATION.md](.claude/docs/REXGLUE-EVALUATION.md)); o SPIR-V do FSR 1 em `runtime/gpu/vulkan/ffx/`
  vem do SDK dele.
- **AMD FidelityFX Super Resolution 1** (EASU/RCAS, MIT): o upscaler opcional.
- **[libadrenotools](https://github.com/bylaws/libadrenotools)** de bylaws: carregar drivers Vulkan Adreno personalizados.
- **[SDL3](https://libsdl.org)**, **[Dear ImGui](https://github.com/ocornut/imgui)**,
  **[FFmpeg](https://ffmpeg.org)**, **[RenderDoc](https://renderdoc.org)** (`renderdoc_app.h`, captura de GPU).
- **Barlow Condensed** (Jeremy Tribby, SIL OFL 1.1; `third_party/fonts`): a fonte do launcher.
- **Android NDK / SDK / Gradle** e os cabeçalhos **Khronos Vulkan** e as ferramentas SPIR-V.
- **Konami**: *Pro Evolution Soccer 2018* é o jogo e a propriedade deles. Este projeto não contém nada dele e
  não é afiliado à Konami nem endossado por ela. O ícone do app (desenhado por `tools/make_artwork.py`), o fundo
  do menu e a marca verbal são arte original; o nome do jogo é usado só para dizer o que ele roda.

## Licença

GPL-3.0-only, ver [LICENSE](LICENSE).
