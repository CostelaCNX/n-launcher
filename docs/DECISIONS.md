# Decisões

1. **Projeto isolado do Eden e do builder Windows.** Interfaces podem ser integradas depois; provar primeiro o carregamento sem PC.
2. **NUP único e split são requisitos equivalentes.** O Pokopia atual está splitado; suporte a partes não é melhoria opcional.
3. **Preparação em C++ e runtime fixo como hipótese.** Não levar GCC/Python completo ao SD. A hipótese depende da prova M1.
4. **Streaming e offsets de 64 bits.** Evitar cópias gigantes e alocações do tamanho do jogo. A inspeção limita a TOC a 64 MiB e rejeita o restante explicitamente.
5. **Baseline de compatibilidade: kaiHEN 20261117.1.** É a versão validada pelo upstream e pelo toolkit. Outros forks/versões não são equivalentes sem teste.
6. **Acompanhamento manual do upstream.** Cada importação registra commit, licença, arquivos e adaptações. Uma nova versão não substitui automaticamente o runtime em uso.
7. **Estados de validação distintos.** Build aprovada não significa arquivo lido no SD; arquivo lido não significa jogo executado; imagem não significa áudio/saves validados.
8. **Bíblia histórica como referência.** Preservar aprendizados de startup, JIT e ciclo de vida, mas revisar números e regras antigos contra o SDK fixado. Não aplicar recomendações de emuladores indiscriminadamente ao carregador nativo.

9. **Nome público N Launcher.** Preservar nomes internos e caminhos existentes para compatibilidade.
10. **Runtime genérico nx2-flow 0.1.3 e GUI própria sobre seu canvas.** Importação fixada e adaptada por scripts; runtime MIT separado da aplicação gráfica GPL-2.0-or-later. Não copiar recursos ou saves de outros projetos.
11. **Arquivos grandes de RomFS em cache no SD.** Limiar 64 MiB; partes de 1 GiB; SHA de conteúdo e marcador NLC1. A RAM não deve receber o maior arquivo do jogo inteiro.
12. **Nenhuma ativação dentro do NRO.** Handoff pelo hbmenu usa kaiHEN herdado; o carregador vem incorporado e é materializado no SD. O teste de execução é separado da comprovação de build.
13. **Cache de bytes não depende do runtime.** Hash de conteúdo, tamanho e versão do formato identificam dados descomprimidos; não são imagens relinkadas.

## 2026-11-26 — Distribuição, dados e memória

Manter newlib apenas no frontend, após validação completa do Pokopia. Preservar runtime e padrão Automático. Perfis são por Title ID; reserva do loader e memória reportada ao jogo são distintas e não mudam buffers da preparação.

Adotar /switch/n-launcher e migrar por rename, sem duplicar cache. Preservar dados conflitantes. Publicar app e manifesto pelo mesmo pipeline; o atualizador confere TLS, tamanho, SHA, startup e NACP e mantém a versão anterior até confirmação do novo processo. Atualizações do upstream continuam revisões manuais.

## 2026-11-26 — NUP autocontido marcado como atualização

Alinhar preflight e cache ao loader genérico: não exigir rótulo kind=0 se há aplicação kind=1 utilizável. Manter seleção por família, ordenação e validações de hash/NSO. Não alterar o NUP, inventar uma base ou prometer completude de atualizações isoladas. Preparação válida não comprova execução.

## 2026-12-06 — RomFS de 4 GiB ou mais em cartão FAT32

FAT32 não guarda arquivo de 4 GiB ou mais. Quando o cartão recusa o tamanho (sonda `can_create_large_file`), a extração LayeredFS grava `romfs.bin` como pasta de partes `00`, `01`, … de até 0xFFFF0000 bytes (`PartedFile`), formato lido como uma imagem pelo LayeredFS do kaiHEN 20261201+ (`layeredfs/romfs_image.hpp`, até 64 partes, nenhuma vazia). Vale para NUP, NSP/XCI com update BKTR ou completo, NSZ e as seções temporárias de NSZ (lidas de volta por `Input`). NSP base em FAT32 mantém os arquivos soltos em `romfs/` quando cada arquivo cabe, como antes; só usa partes quando um arquivo isolado passa de 4 GiB. Cartão exFAT continua com `romfs.bin` único. Com partes, o início exige kaiHEN 20261201+ e não usa o `nx2.ini` do fork (ele nomeia um arquivo de imagem); os arquivos vão para a pasta do kaiHEN por rename, como antes. Tudo fica no SD. Testes sintéticos no host cobrem a escrita e releitura das partes; execução no console ainda não validada.

## 2026-12-07 — Módulo stand-in compilado a partir do fonte, com log de requisições

O stand-in de serviços (subsdk posto no código do jogo pelo backend LayeredFS) deixou de ser um blob do nx2-flow v0.6.4 (`src/lfs/standin_nso_data.h`, removido). O fonte está em `third_party/kaihen-standin` (fork Olmectron/kaihen, branch `nx2-20261201`, stand-in no commit `b1f31b5`, GPL-2.0-only; cabeçalhos libkaihen ISC idênticos ao kaiHEN oficial `605b6ba`), fixado com hashes em `config/standin.json`. `tools/build_standin.py` repete o Makefile sem `make` (Windows e Linux) e `build_gui.py` incorpora o NSO por `.incbin`. Sem alterações, o resultado é byte a byte igual ao blob anterior (24061 bytes). Só usa APIs do kaiHEN oficial 20261201 (`kaihenAttachProcess`, `kaihenWriteCode`, `kaihenOpenHomebrewSession`, HEN `GetFilesystemRoot`): não exige o fork do kaiHEN.

Adição do N Launcher no `standin.c`: com um arquivo vazio `standin-log` na pasta do jogo (`/switch/n-launcher/<id>/`), o módulo grava `standin-log.txt` ao lado: cada requisição do jogo que volta com erro e cada pedido de criar/abrir/estender save data, armazenamento temporário ou de cache (fsp-srv 22–26, 51–53, 60–62, 66; applet 130–133), com sessão, comando, resultado e bytes iniciais. A linha é gravada antes de o jogo ver a resposta; o buffer de mensagens da thread é salvo e restaurado. Limite de 3000 linhas. Objetivo: diagnosticar jogos que encerram por armazenamento ausente no título doador (ex.: TotK sobre Civ VII, 2002-1002), antes de servir armazenamento temporário e de cache pelo SD. Atualizações do upstream: revisão manual, reaplicando as adições.

Primeiro log (TotK 1.4.3 sobre Civ VII): o save de conta foi servido do SD; em seguida `OpenSaveDataFileSystem` espaço 3, tipo 4 (armazenamento temporário) voltou 2002-1002, porque o controle do Civ VII declara TemporaryStorageSize 0, e o jogo chamou `SetTerminateResult(0x7D402)`. Por isso o stand-in passa a servir o armazenamento temporário do próprio jogo (programa 0 ou o id do jogo, sem usuário) de `<pai da pasta de saves>/lfs-temporary` (no N Launcher, `/switch/n-launcher/<id>/lfs-temporary`), apagado no início de cada execução, como o sistema faz. Só com os saves no SD ligados (o módulo precisa do cartão aberto). Sem validação no console ainda.

Segundo log: temporário servido (rc 0); o jogo abriu o cache índice 0 (espaço 1, tipo 5), que existia por ser o do próprio Civ VII (30 MB no controle dele), e chamou applet `CreateCacheStorage` (IApplicationFunctions 27; índice 0, 51,7 MB, journal 176 KB), recusado com 0x2F6A02 porque o controle do Civ não permite esse cache; depois `SetTerminateResult(0x2F6A02)`. O stand-in passa a servir o cache do jogo (espaço 1 ou 2, tipo 5, sem usuário, qualquer índice) de `<pai>/lfs-cache/<índice em 4 hex>`, mantido entre execuções, e responde ele mesmo ao `CreateCacheStorage` (sucesso, destino 1, nada mais necessário). Como a sessão do applet é aberta pelo SDK antes do módulo iniciar e não tem nome conhecido, o pedido é reconhecido pela forma: comando 27 sem buffer/handle, exatamente 0x18 bytes, índice < 256, preenchimento zero e tamanhos em blocos de 16 KiB. Assim o cache do Civ VII deixa de ser tocado.

Terceiro log: cache criado e servido (rc 0). Depois o TotK pediu o save de conta de outro programa, o BotW (`01007EF00011E000`, permitido pela descrição do TotK, não pela do Civ VII) e recebeu 2002-6400 (permissão negada), com `SetTerminateResult(0x320002)`. O stand-in passa a responder "não existe" (2002-1002) a qualquer save de outro programa no espaço do usuário, sem consultar o fsp-srv, como quando o usuário não tem esse save. Nada é aberto; o bônus de save de outro jogo fica indisponível.

Com o TotK funcionando no console, dois ajustes e um teste sem console. (1) Programas da mesma aplicação (ids que diferem só nos 12 bits baixos, como os de um título com vários programas) contam como o próprio jogo, para não responder "não existe" ao save do próprio jogo pedido por outro id do mesmo título; add-ons (id + 0x1000) e outros jogos continuam "não existe". (2) O log só chama de `sm` um comando 1 CMIF que traz um nome de serviço. (3) `tests/test_standin.c` compila o `standin.c` no PC contra `tests/standin_mock` (tipos e layout de mensagem da libounce/libnx; kernel, dispatch e kaiHEN simulados) e envia pedidos sintéticos nas duas formas CMIF (sessão própria e objeto de domínio): saves desligados, início (pastas, limpeza do temporário), save de conta, programas da mesma aplicação, save de outro programa, temporário, cache por índice, casos deixados ao fsp-srv, `CreateCacheStorage` e variações recusadas, caminhos reescritos no SD, stand-in de serviço recusado e o log (linha escrita, buffer de mensagens restaurado). Roda no job host do CI. Onze mutações deliberadas do módulo foram todas detectadas. Não substitui o teste no console: não executa o SDK de um jogo nem o kernel real.

Validação no console (build `ba9c8a7c`, Switch 2 FW 23.0.1, kaiHEN 20261201 oficial): The Legend of Zelda: Tears of the Kingdom 1.4.3 sobre Civilization VII (stand-in e saves no SD ligados) inicia e roda; Super Mario Odyssey sobre Breath of the Wild continua funcionando. Áudio, salvar e carregar no TotK não foram verificados separadamente.

Também no build `ba9c8a7c`: Super Mario Odyssey sobre Civilization VII (stand-in e saves no SD ligados) passou a funcionar; antes falhava com 2168-0002. Qual das mudanças resolveu (temporário, cache ou save de outro programa) não foi medido, pois o log estava desligado nessa execução; a hipótese anterior de BCAT (5 MB no controle do Odyssey, 0 no do Civ) não era a causa ou não era a única.

O log do stand-in não identifica o usuário: o id visto num pedido de save é apagado onde aparecer nos bytes registrados (`user=hidden`), e os bytes de outros pedidos com erro não são registrados. Coberto em `tests/test_standin.c`.
