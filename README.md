# PC Dash 3DS

Painel de carro no Nintendo 3DS com os sensores do seu PC em tempo real, pela rede local.

![Telas do PC Dash: velocímetros, resumo, detalhes e ajustes](docs/painel-exemplo.png)

*Ilustração feita a partir do código do app, com valores de exemplo.*

- **Velocímetros com ponteiro** (atual, média e máxima dos últimos 5 minutos) e quatro visores configuráveis.
- **16 medidas**: temperatura, uso, clock e consumo de CPU e GPU, RAM, VRAM, VRM, placa-mãe, fans e rede.
- **Abas** de resumo, núcleos, discos e ajustes. Medidas e cor ficam salvas no cartão SD.
- **Sem configurar IP**: o 3DS encontra o PC sozinho.

Testado em um Old 3DS com Luma3DS e em um PC com Windows 11, Ryzen e GeForce.

## Como usar

**No 3DS** (precisa de custom firmware): instale `3ds/PCDash.cia` pelo FBI, ou copie `3ds/PCDash.3dsx` para a pasta `3ds` do cartão SD e abra pelo Homebrew Launcher.

**No PC**: compile o servidor (abaixo) e abra `pc/bin/PcDash.exe`. Ele fica ao lado do relógio. Para iniciar com o Windows:

```powershell
powershell -ExecutionPolicy Bypass -File pc\instalar-inicio-automatico.ps1
```

| Controle | Ação |
|---|---|
| L / R ou toque | troca de aba |
| X | alterna entre ponteiros e detalhes |
| START ou HOME | sai |

Se ficar em "Procurando o PC...", confira se os dois estão na mesma rede e se o firewall do Windows permite o PcDash.

## Como compilar

**Servidor do PC** (não precisa de SDK, usa o compilador do .NET Framework que já vem no Windows):

1. Extraia o `LibreHardwareMonitor.zip` da [versão 0.9.6](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor/releases/tag/v0.9.6) em `pc/bin`.
2. Rode `pc/build.ps1`.

Alguns sensores, como a temperatura da CPU, dependem do driver [PawnIO](https://pawnio.eu/).

**App do 3DS**:

1. Instale o [devkitPro](https://devkitpro.org/wiki/Getting_Started) com o componente 3DS Development.
2. Coloque `makerom.exe` ([Project_CTR](https://github.com/3DSGuy/Project_CTR/releases)) e `bannertool.exe` ([3ds-bannertool](https://github.com/carstene1ns/3ds-bannertool/releases)) em `3ds/tools`.
3. Rode `3ds/build.ps1`.

## Protocolo

UDP na porta 45454, um pacote de texto por segundo: `PCDASH1` na primeira linha e depois linhas `chave=valor`. O PC envia por broadcast até o 3DS responder `PCDASH?`; a partir daí envia direto para ele, porque o Wi-Fi não retransmite broadcast perdido. Sensor ausente não é enviado e aparece como `--`.

Os dados não são criptografados: use em uma rede de confiança.

## Licença

[MIT](LICENSE): pode usar, modificar e distribuir à vontade, mantendo o aviso de licença. As ferramentas e bibliotecas de terceiros abaixo têm licenças próprias.

## Créditos

[LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor), [libctru](https://github.com/devkitPro/libctru), [citro2d](https://github.com/devkitPro/citro2d), makerom e bannertool.
