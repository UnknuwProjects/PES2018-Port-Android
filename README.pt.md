# PES 2018 — Port para Android

Um port para Android de **Pro Evolution Soccer 2018** (Xbox 360, Europa) que
roda nativamente em celulares ARM64. O código PowerPC do jogo é recompilado
antecipadamente para C++ com o XenonRecomp; um runtime anfitrião cobre o
kernel, a GPU (Vulkan) e o áudio do console, e um app em Kotlin cuida da
instalação, das configurações e da inicialização.

Este repositório é a casa pública do port de
[UnknuwProjects](https://github.com/UnknuwProjects). Ele se apoia no
trabalho de outras pessoas, e o crédito importa:

- A recompilação e o runtime vêm do recomp de PES 2017 para Android de
  PaulCombal, GuruMachanica e colaboradores, mantido como
  [dzakyraf/pes2017-recomp](https://github.com/dzakyraf/pes2017-recomp).
- O port para PES 2018 desse trabalho é de
  [sharifhidayatulloh](https://github.com/sharifhidayatulloh/pes2018-recomp).
- Esta versão para Android — jogar direto da imagem de disco, o painel de
  pausa dentro do jogo, a tradução do próprio jogo, o suporte a Mali e o
  resto da lista abaixo — é de UnknuwProjects.

Os drivers de GPU para download também são trabalho de outras pessoas:
**MaliSX2** de [bmdhacks](https://github.com/bmdhacks/malisx2) para GPUs
Mali, e as builds do **Turnip** de
[K11MCH1](https://github.com/K11MCH1/AdrenoToolsDrivers) e
[StevenMXZ](https://github.com/StevenMXZ/freedreno_turnip-CI), do driver
Freedreno da Mesa, para GPUs Adreno.

**Nenhum dado do jogo está incluído ou é distribuído aqui.** Você precisa da
sua própria cópia; veja *O que você precisa*.

## O que muda em relação ao port original

- **Jogue direto da imagem de disco.** Aponte o app para o seu ISO e jogue,
  sem instalar 7,3 GB. Os arquivos do jogo, os saves e os logs ficam numa
  pasta compartilhada que você escolhe, fora de `Android/data`, então
  desinstalar o app não perde nada.
- **O jogo fala indonésio.** 11.364 textos do próprio jogo — menus, Liga
  Master, Rumo ao Estrelato, dicas de jogo, mensagens do sistema — estão
  traduzidos e embutidos no APK. O ISO nunca é modificado; a tradução é
  carregada como uma camada e pode ser desligada.
- **O app em quatro idiomas.** O launcher e o painel de pausa falam
  indonésio, inglês, espanhol e português, escolhidos num só lugar: uma
  única configuração de idioma no launcher e no painel controla a interface
  e o texto do jogo ao mesmo tempo.
- **Um painel de pausa no estilo do jogo.** Azul-marinho escuro e ciano,
  como os menus do jogo, com abas de gráficos, desempenho, controles,
  drivers e cheats (tamanho da bola, torcida), no lugar da caixa de diálogo
  padrão.
- **Suporte a Mali que funciona de cara.** O MaliSX2 pode ser baixado de
  dentro do app, o multisampling fica desligado enquanto ele está ativo
  (ele não o suporta) e os celulares Mali recebem padrões ajustados: limite
  de 30 FPS com geração de quadros e um preset de **economia de desempenho**
  de um toque no painel.
- **Controles de toque com L3 e R3 visíveis**, nos layouts Xbox e
  PlayStation, além de uma opção de preencher a tela para telas mais
  estreitas que 16:9 ([#17](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/17), [#25](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/25)).
- **Correções de problemas relatados** no projeto original: a importação de
  DLC que falhava em pacotes STFS grandes ([#10](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/10)), a detecção de recursos da
  CPU que errava em alguns celulares ([#16](https://github.com/sharifhidayatulloh/pes2018-recomp/issues/16)) e os rótulos de diálogo que
  apareciam invisíveis.

## Estado (10 de dezembro de 2026)

Os FPS de partida abaixo vêm de logs de aparelhos que nós realmente lemos,
com os ajustes que esses logs registraram. Não é um ranking: os ajustes são
diferentes, os celulares esquentam e uma partida longa não é uma curta.
Celulares relatados sem log ainda não entram na lista — envie um pelo menu
de reportar bug e o seu pode ser adicionado com números reais.

| Celular (GPU) | Driver | Ajustes | Partida |
| --- | --- | --- | --- |
| Celular de teste (Adreno 830) | Turnip | Personalizada: interno 2x, cena 100%, MSAA ligado | 60–61 FPS |
| Xiaomi 14T Pro (Mali-G720) | não registrado | Exhibition, ajustes não registrados | 60 FPS |
| Xiaomi 22101316G (Mali-G68) | Do sistema | Personalizada: cena 63% + resolução dinâmica, limite 30 + geração de quadros, torcida desligada | mediana 27 FPS, quadros reais |
| Xiaomi 22101316G (Mali-G68) | MaliSX2 | Média | 25–30 FPS no limite 30 + geração de quadros |
| Xiaomi 22101316G (Mali-G68) | Do sistema | Cena 50% fixa, sessão longa | 53–61 FPS |

Com a geração de quadros ligada, a tela mostra quadros criados entre os
reais; a tabela diz qual número é qual.

### Predefinições de qualidade

Uma predefinição ajusta todas as opções de desempenho e gráficos de uma vez.
Mudar qualquer uma depois a transforma em Personalizada.

| Predefinição | Escala da cena | Torcida | Meta |
| --- | --- | --- | --- |
| Mínimo | 50% | Desligada | 30 FPS + geração de quadros |
| Baixa | 60% | Desligada | 30 FPS + geração de quadros |
| Média | 75% (Mali 60%) | Reduzida | 60 FPS (Mali 30 + geração de quadros) |
| Alta | 85% (Mali 70%) | Completa | 60 FPS |
| Máximo | 100%, resolução interna até 4x | Completa | 60 FPS |

### Problemas conhecidos

- Em celulares largos a visão 3D alarga com o formato da tela, mas o HUD
  16:9 ainda estica junto — o radar e as barras ficam mais largos que no
  original.
- O salvamento automático da Liga Master precisa ser ligado nos Detailed
  Settings do jogo e vinculado antes com um salvamento manual; os replays
  na Liga Master ainda não podem ser pulados.
- Escudos de clubes licenciados não vêm incluídos. Instale um patch de
  escudos ou de edição pelo menu Patch se quiser.
- Com o MaliSX2 ativo, o MSAA fica desligado — esse driver não o suporta.
- Alguns componentes de patch só recebem o nome da categoria depois de
  instalados; antes aparecem honestamente como não reconhecidos.
- Celulares antigos sem ARMv8.2 precisam do APK `-compat` da versão
  publicada.

## O que você precisa

- Um celular **Android arm64**, recomendado Android 10 ou mais recente, com
  Vulkan e cerca de 10 GB de espaço livre.
- A sua própria cópia de **PES 2018 para Xbox 360, Europa** (XEX versão 16).
  Outras regiões e versões não vão funcionar — o app verifica o SHA-256 do
  executável e avisa se o seu for diferente. Serve tanto uma imagem de disco
  (ISO) quanto a pasta extraída.

## Instalação

1. Baixe `PES2018.apk` da
   [versão mais recente](https://github.com/UnknuwProjects/PES2018-Port-Android/releases/latest)
   e instale. O Android pode pedir para permitir instalações a partir do seu
   gerenciador de arquivos; o Play Protect pode oferecer verificar o app, o
   que é normal para apps instalados fora da Play Store.
2. Abra o app e escolha a pasta onde está o seu jogo, ou o próprio arquivo
   ISO.
3. Num celular Mali, abra a tela **Driver** e baixe o **MaliSX2** — na
   maioria das GPUs Mali ele é bem mais suave que o driver de fábrica.
4. Toque em **Kick Off** e jogue. O painel de pausa abre durante a partida;
   o preset de economia fica na aba Desempenho dele.

## Verifique o seu download

Os APKs de lançamento são assinados com a chave do próprio projeto. Se a
impressão digital do APK que você baixou for outra, ele não veio daqui:

```
SHA-256: 8F:D1:4C:92:1C:12:F6:54:99:42:74:A3:87:84:E4:1C:78:EF:FD:1A:0D:3A:F9:CF:D7:8A:87:B4:FB:AF:82:1E
```

## Suporte

Relatos de bugs vão pelo [GitHub Issues](https://github.com/UnknuwProjects/PES2018-Port-Android/issues) — um relato com o modelo do celular, a versão
do Android e o log do jogo (na pasta `logs` ao lado do seu jogo) é um relato
que dá para corrigir de verdade.

Se o port valeu algo para você:
[Saweria](https://saweria.co/Unknuw) ·
[Sociabuzz](https://sociabuzz.com/unknuw/tribe)

## Licença

GPL-3.0 — veja [LICENSE](LICENSE). O jogo pertence aos seus respectivos
donos; nada dele está neste repositório.
