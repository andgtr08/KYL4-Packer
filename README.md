# KYL4 Packer

Ferramenta C++20 para criar archives KYL4 (`.zar`) compatíveis com leitores que implementam o formato KYL4/LZ4, incluindo o leitor da Kyty Beta 12. O projeto reaproveita a estrutura de arquivos do ZArchive e escreve os blocos de dados com LZ4 HC.

O repositório inclui o código-fonte da biblioteca LZ4 1.10.0 usada pelo writer. A dependência Zstandard é opcional: ela só habilita a leitura de archives ZArchive antigos comprimidos com Zstandard. O empacotamento KYL4 e a verificação de archives KYL4 não precisam de uma instalação externa de LZ4 nem de Zstandard.

## Estado e compatibilidade

- O writer gera KYL4 com blocos LZ4 HC independentes.
- O reader seleciona LZ4 para a versão KYL4 e pode selecionar Zstandard para a versão ZArchive original quando o projeto é compilado com Zstandard disponível.
- O programa pode verificar o SHA-256 do archive e comparar, byte a byte, cada arquivo gravado com a pasta de origem.
- A verificação usa o reader incluído neste projeto. Ela não substitui a confirmação de que a versão de destino da Kyty Beta 12 abre e usa o archive corretamente.
- Sem Zstandard durante a compilação, archives ZArchive antigos comprimidos com Zstandard não podem ser extraídos por este build. A escrita KYL4 continua disponível.

## Formato KYL4 implementado

O layout conserva os campos e a ordem do ZArchive. A identificação do formato fica no campo de versão do footer.

| Campo | Valor ou regra |
| --- | --- |
| Magic complementar | `0x169F52D6` |
| Versão ZArchive original | `0x61BF3A01` |
| Versão KYL4 | `0x4B594C34` (`KYL4`) |
| Tamanho do footer | 144 bytes |
| Tamanho descomprimido do bloco | 65.536 bytes |
| Blocos por registro de offsets | 16 |
| Tamanho do registro de offsets | 40 bytes |
| Ordem dos inteiros no archive | Big-endian |
| Formato de compressão | Bloco LZ4 independente, sem LZ4 Frame |

Cada bloco é comprimido independentemente. Se a compressão não produzir menos de 65.536 bytes, o bloco é armazenado sem compressão. O registro guarda cada tamanho comprimido menos um, permitindo representar tamanhos de 1 a 65.536 em 16 bits. O último bloco parcial recebe padding com zeros; o tamanho lógico original do arquivo permanece na árvore de arquivos.

Os blocos podem ser comprimidos em paralelo, mas o writer aguarda os resultados e os grava na ordem original. Assim, os offsets, a tabela de tamanhos e o hash continuam consistentes. A fila de trabalho é limitada pelo número de workers escolhido.

O SHA-256 cobre os dados e as seções anteriores ao footer, além do footer serializado com o campo de hash preenchido com zeros. O digest resultante é então armazenado no footer.

## Build no Windows

### Requisitos

- Windows x64.
- CMake 3.15 ou mais recente.
- Visual Studio 2022 com o workload **Desktop development with C++** e Windows SDK.
- Git, caso o código seja obtido clonando o repositório.

O LZ4 necessário para criar KYL4 está incluído em `third_party/lz4`. Não é preciso baixá-lo separadamente.

### Compilar Release

Execute na pasta raiz do repositório:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target zarchiveTool
```

O executável será criado em:

```text
build\Release\KYL4-Packer.exe
```

O diretório `build/` está no `.gitignore` e não faz parte do código-fonte publicado.

### Habilitar leitura de archives Zstandard antigos

Sem Zstandard instalado, o CMake continua a compilação e informa que a extração de archives ZArchive Zstandard ficará desabilitada. Para habilitá-la, instale Zstandard e configure o CMake para localizar seu pacote, por exemplo com vcpkg:

```powershell
vcpkg install zstd:x64-windows-static
cmake -S . -B build-zstd -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build-zstd --config Release --target zarchiveTool
```

Esse suporte é apenas para leitura de arquivos antigos. O writer KYL4 continua usando LZ4.

## Uso do executável

### Empacotar uma pasta

```powershell
build\Release\KYL4-Packer.exe "D:\GTA VI" "G:\GTA VI-KYL4.zar" `
  --level 12 --threads 16 --max-size-gb 270 --verify
```

O segundo caminho é opcional. Se omitido, o programa cria um `.zar` ao lado da pasta de origem. O programa não substitui um arquivo de saída existente.

### Extrair um archive

```powershell
build\Release\KYL4-Packer.exe "G:\GTA VI-KYL4.zar" "D:\GTA VI extraído"
```

Se o destino for omitido, o programa cria uma pasta com o sufixo `_extracted` ao lado do archive. Este build lê KYL4; a leitura de archives Zstandard antigos depende da disponibilidade opcional de Zstandard na compilação.

### Parâmetros

| Parâmetro | Valores | Padrão | Descrição |
| --- | --- | --- | --- |
| `input_directory` | Caminho de pasta | Obrigatório | Pasta cujos arquivos serão incluídos no archive. |
| `output_file.zar` | Caminho de arquivo | Pasta irmã com extensão `.zar` | Destino do archive. O arquivo não pode existir previamente. |
| `--level N` | 3 a 12 | 12 | Nível LZ4 HC. Níveis maiores podem levar mais tempo para comprimir; a leitura continua usando blocos LZ4. |
| `--threads N` | 1 a 16 | Até 16, conforme os threads lógicos detectados | Quantidade máxima de blocos comprimidos simultaneamente. |
| `--max-size-gb N` | Número inteiro positivo | 280 | Limite do archive em GB decimais (`1 GB = 1.000.000.000 bytes`). O limite inclui dados, tabelas e footer. |
| `--verify` | Flag | Ativado por padrão | Reabre o archive, verifica o SHA-256 e compara cada arquivo com a origem. |
| `--no-verify` | Flag | — | Desativa a verificação posterior. Use apenas quando aceitar abrir mão dessa conferência. |

A verificação lê o archive inteiro e os dados de origem; em pastas grandes, ela pode levar bastante tempo. O empacotador também verifica o espaço disponível antes de começar e interrompe a gravação se atingir `--max-size-gb`.

## Script para o GTA 6

O script `scripts/GTA6-KYL4.ps1` automatiza uma amostra e, depois da validação manual, o processamento completo. Ele usa por padrão:

- Origem: `D:\GTA VI`
- Saída de amostra: `G:\GTA VI.sample.zar`
- Saída completa: `G:\GTA VI.zar`
- HC nível 12, 16 workers e verificação ativada

### Primeiro: gerar uma amostra

```powershell
& .\scripts\GTA6-KYL4.ps1
```

O modo padrão seleciona até 100 arquivos distribuídos pela lista ordenada de caminhos, respeitando o limite agregado de 2 GB. Copia os arquivos selecionados para uma pasta temporária, empacota e verifica o resultado, registra um log ao lado do `.zar` e remove a pasta temporária. O log inclui uma projeção aproximada do tamanho completo; ela não garante a taxa de compressão dos arquivos que não entraram na amostra.

Teste o `.zar` resultante na versão da Kyty Beta 12 que será usada. Só prossiga quando o leitor reconhecer o archive e os dados forem acessíveis.

### Depois: processar a pasta completa

Após validar a amostra, escolha um caminho de saída que preserve o ZAR Zstandard original e execute:

```powershell
& .\scripts\GTA6-KYL4.ps1 -Full `
  -OutputFile 'G:\GTA VI-KYL4.zar' `
  -MaxSizeGb 270
```

O script exige espaço livre suficiente para o teto configurado, recusa sobrescrever a saída e registra o processo em um log com data e hora. Com `-MaxSizeGb 270`, o archive não ultrapassa 270 GB decimais. O valor pode ser alterado até 280 GB, mas a margem livre no destino da Kyty deve ser considerada.

### Parâmetros do script

| Parâmetro | Padrão | Descrição |
| --- | --- | --- |
| `-SourceDirectory` | `D:\GTA VI` | Pasta que será empacotada. |
| `-OutputFile` | Amostra: `G:\GTA VI.sample.zar`; completo: `G:\GTA VI.zar` | Caminho do archive. O script recusa destinos existentes. |
| `-PackerPath` | `..\build\Release\KYL4-Packer.exe` relativo ao script | Caminho para um executável compilado em outro lugar. |
| `-Level` | 12 | Nível LZ4 HC, de 3 a 12. |
| `-Threads` | 16 | Workers de compressão, de 1 a 16. |
| `-MaxSizeGb` | 280 | Limite de tamanho para o modo completo, de 1 a 280 GB. |
| `-Verify` | `$true` | Verifica SHA-256 e compara arquivos após a gravação. Para desativar: `-Verify:$false`. |
| `-Full` | Desativado | Empacota a pasta inteira. Sem essa flag, o script cria a amostra. |
| `-SampleFileCount` | 100 | Máximo de arquivos considerados no modo de amostra, de 1 a 500. |
| `-SampleMaxGb` | 2 | Limite agregado da amostra e do archive de amostra, de 1 a 20 GB. |

## Licenças e atribuições

O código ZArchive usado como base está sob a licença MIT No Attribution, conforme `LICENSE`. Os arquivos LZ4 em `third_party/lz4` mantêm a licença BSD de dois termos em `third_party/lz4/LICENSE`. `sha_256.c` e `sha_256.h` são de domínio público conforme indicado pelo projeto original.
