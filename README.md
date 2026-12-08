# MemScope

MemScope é uma ferramenta experimental para observar alocações de memória de
programas Linux e macOS. Ela inicia o processo solicitado com uma biblioteca
de interceptação (`LD_PRELOAD` no Linux ou `DYLD_INSERT_LIBRARIES` no macOS),
acompanha chamadas a `malloc`, `calloc`, `realloc` e `free`, e apresenta um
resumo em texto ou JSON. O target opcional `memscope_gui` oferece gráficos e
estatísticas durante a execução.

> **Escopo atual:** o relatório contém contagens e bytes agregados. O MemScope
> não registra stack traces, locais de origem nem tamanhos por alocação.

## Requisitos

- Linux com suporte a `LD_PRELOAD`, ou macOS com `DYLD_INSERT_LIBRARIES`.
- `posix_spawnp` e memória compartilhada POSIX.
- [xmake](https://xmake.io/) para configurar e compilar o projeto.
- GCC ou Clang com suporte a C11 e C++17.
- Dependências gerenciadas pelo xmake: yyjson, ImGui, ImPlot e GLFW.
- Windows ainda não é suportado; o backend nativo está pendente.

## Instalação rápida no Linux e macOS

Com o xmake instalado, compile a versão release e instale os executáveis e o
hook no mesmo diretório:

```sh
./scripts/install.sh
```

Por padrão, os arquivos são instalados em `~/.local/bin`, sem exigir acesso de
administrador. É possível informar outro prefixo:

```sh
./scripts/install.sh /opt/memscope
```

Adicione o diretório `bin` do prefixo ao `PATH` se necessário. O script falha
com uma mensagem explícita em sistemas diferentes do Linux e macOS; Windows
ainda não é suportado.

## Compilação

Na raiz do repositório, compile o CLI, a interface, a biblioteca de
interceptação e o programa de demonstração:

```sh
xmake build memscope memscope_gui memscope_hook allocation_demo
```

O xmake coloca os binários no diretório da plataforma, arquitetura e
configuração. Em uma compilação Linux x86_64 de debug, por exemplo, os
arquivos ficam em:

```text
build/linux/x86_64/debug/memscope
build/linux/x86_64/debug/memscope_gui
build/linux/x86_64/debug/libmemscope_hook.so
build/linux/x86_64/debug/allocation_demo
```

O CLI localiza `libmemscope_hook.so` no mesmo diretório do executável; mantenha
os dois juntos ao executar ou distribuir o MemScope. No macOS, a biblioteca
equivalente é `libmemscope_hook.dylib` e fica junto aos executáveis sob
`build/macosx/<arquitetura>/<configuração>/`.

## Uso

Execute o programa em modo texto:

```sh
build/linux/x86_64/debug/memscope run \
  build/linux/x86_64/debug/allocation_demo
```

Passe argumentos normalmente após o caminho do programa:

```sh
memscope run ./meu_programa --opcao valor
```

Para produzir um único documento JSON no `stdout`, use `--json` logo após
`run`:

```sh
memscope run --json ./meu_programa --opcao valor > relatorio.json
```

No modo JSON, a saída padrão do programa monitorado é redirecionada para
`stderr`; assim, ela não invalida o documento emitido pelo MemScope em
`stdout`. Diagnósticos do MemScope também vão para `stderr`.

O código de saída do CLI corresponde ao do programa monitorado. Se o processo
terminar por sinal, o código retornado é `128 + número_do_sinal`. Uma falha ao
iniciar a instrumentação ou recuperar o relatório é informada em `stderr`.

O MemScope coloca seu hook antes de qualquer biblioteca já listada em
`LD_PRELOAD` (Linux) ou `DYLD_INSERT_LIBRARIES` (macOS), preservando os valores
existentes.

### Monitoramento gráfico em tempo real

Execute a interface com o programa-alvo e seus argumentos:

```sh
build/linux/x86_64/debug/memscope_gui \
  build/linux/x86_64/debug/allocation_demo
```

A janela exibe memória atual e de pico, alocações ativas e totais, além de
gráficos de memória e atividade de alocação atualizados enquanto o processo
está em execução. O botão **Parar processo** envia `SIGTERM` ao alvo. A
interface e a biblioteca de hook (`.so` no Linux, `.dylib` no macOS) devem
permanecer no mesmo diretório.
Um processo guardião monitora o alvo; se a interface for encerrada abruptamente,
o guardião força o encerramento do grupo do alvo e dos processos-filhos que
permanecerem nesse grupo.

A interface também pode iniciar o rastreamento sem argumentos iniciais:

```sh
build/linux/x86_64/debug/memscope_gui
```

Informe o programa ou caminho completo no campo **PROCESSO** e use **Iniciar**.
Argumentos podem ser escritos na mesma linha, respeitando aspas simples ou
duplas. O botão **Reiniciar** encerra o rastreamento atual e inicia o novo
comando. O encerramento de processo envia o sinal ao grupo criado para o alvo,
incluindo processos-filhos que permaneçam no mesmo grupo.

Os indicadores de memória mostram bytes até 1023 B, KB a partir de 1024 B e
MB a partir de 1024 KB. O painel inclui memória RSS da árvore de processos,
além da quantidade de processos e de processos-filhos detectados.

## Relatório JSON

O formato atual inclui uma versão do schema, a identificação da ferramenta, o
código de saída do processo, estatísticas de alocação e medidas de memória:

```json
{
  "schema_version": 1,
  "tool": "MemScope",
  "version": "0.1.0",
  "process": {
    "exit_code": 0
  },
  "allocations": {
    "total": 4,
    "frees": 2,
    "reallocations": 1,
    "active": 2,
    "dropped": 0,
    "unknown_frees": 0
  },
  "memory": {
    "current_bytes": 64,
    "peak_bytes": 96
  }
}
```

Os valores acima são apenas ilustrativos. `active` e `current_bytes` refletem
as entradas que permanecem na tabela de rastreamento; `peak_bytes` é o maior
total de bytes ativos observado. `dropped` conta alocações que não puderam ser
registradas por falta de espaço, e `unknown_frees` conta liberações de
ponteiros ausentes da tabela.

## Como funciona

1. O CLI ou a interface cria e inicializa uma região de memória compartilhada
   para o relatório.
2. O lançador inicia o processo-alvo com `libmemscope_hook.so` em
   `LD_PRELOAD` (Linux) ou `libmemscope_hook.dylib` em
   `DYLD_INSERT_LIBRARIES` (macOS), e informa à biblioteca o nome da região
   compartilhada.
3. O hook resolve os símbolos do alocador real e encaminha as chamadas
   interceptadas ao rastreador.
4. No modo gráfico, o hook publica snapshots consistentes na memória
   compartilhada; a interface os consulta para atualizar os gráficos. O CLI
   não habilita essa publicação contínua.
5. Ao finalizar, o hook publica as estatísticas finais. O CLI aguarda o
   processo, lê o snapshot e escreve o relatório escolhido.

O rastreador usa uma tabela hash de capacidade fixa de 16.384 entradas, sem
alocar memória dinamicamente para manter o próprio registro. Os dados são
agregados por processo.

## Testes

Compile os alvos de teste:

```sh
xmake build memscope memscope_hook \
  memscope_tracker_tests memscope_test_target memscope_test_preload \
  memscope_live_snapshot_tests
```

Execute os testes unitários do rastreador:

```sh
build/linux/x86_64/debug/memscope_tracker_tests
```

Execute os testes de integração, passando os binários gerados:

```sh
python3 tests/run_cli_tests.py \
  build/linux/x86_64/debug/memscope \
  build/linux/x86_64/debug/libmemscope_hook.so \
  build/linux/x86_64/debug/memscope_test_target \
  build/linux/x86_64/debug/libmemscope_test_preload.so
```

Valide também a publicação de estatísticas enquanto o processo segue ativo:

```sh
build/linux/x86_64/debug/memscope_live_snapshot_tests \
  build/linux/x86_64/debug/libmemscope_hook.so \
  build/linux/x86_64/debug/memscope_test_target
```

Os mesmos alvos de teste podem ser compilados no macOS; use os caminhos
gerados em `build/macosx/<arquitetura>/<configuração>/` e substitua
`libmemscope_hook.so` / `libmemscope_test_preload.so` por suas variantes
`.dylib`. Os testes cobrem contadores, limite da tabela, atualizações concorrentes,
schema JSON, saída em texto, códigos de saída, encerramento por sinal e
coexistência com outra biblioteca de injeção, além dos snapshots de memória
em tempo real.

## Limitações

- No macOS, programas protegidos pelo SIP ou com restrições de hardened runtime
  podem ignorar `DYLD_INSERT_LIBRARIES` e não ser instrumentados.
- O suporte nativo a Windows ainda não está implementado.
- A tabela tem tamanho fixo. Quando cheia, novas alocações deixam de ser
  acompanhadas e incrementam `dropped`.
- Não há atribuição de alocações a funções, arquivos ou stack traces.
- O CLI grava seu relatório final no encerramento do processo. A GUI acompanha
  snapshots ao vivo; encerramentos abruptos ainda podem impedir o relatório
  final completo.
- O protocolo entre o CLI e o hook deve ser mantido compatível; recompilar os
  dois componentes juntos é recomendado após alterações nesse formato.

## Estrutura do projeto

```text
include/memscope/  Interfaces públicas e estruturas compartilhadas
src/cli/           CLI, inicialização do processo e coleta do relatório
src/core/          Tabela e contadores do rastreador
src/gui/           Interface C++ com ImGui, ImPlot e GLFW
src/hook/          Interceptação do alocador e memória compartilhada
src/report/        Saídas textual e JSON
examples/          Programa de demonstração
tests/             Testes unitários e de integração
```
