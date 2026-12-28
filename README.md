# DropNX

Homebrew nativo para Nintendo Switch (Atmosphère) que conecta direto à API do **Dropbox**, navega nas suas pastas e baixa/instala ports e homebrews (`.zip` e `.nro`) direto no SD — sem precisar de PC ou cabo USB.

## Recursos
- **Autenticação OAuth com Refresh Token permanente** (não expira em 4 horas).
- **Download em streaming direto pro SD** (não estoura os 4 GB de RAM do Switch).
- **Smart Zip Installer**:
  - Zip com `switch/`, `atmosphere/`, `config/`, `SaltySD/` ou `bootloader/` → extrai em `sdmc:/`.
  - Zip contendo uma pasta de port com `.nro` dentro → extrai em `sdmc:/switch/`.
  - Zip com `.nro` ou arquivos soltos → cria `sdmc:/switch/<nome_do_zip>/` automaticamente.
- **Smart `.nro` Updater**: detecta se o `.nro` já existe em `sdmc:/switch/*/` e atualiza no lugar certo.
- **Proteção de saves e configs**: por padrão não sobrescreve `.sav`, `.toml`, `.ini`, `.cfg` nem `.json` existentes (alternável com `Y`).

## Configuração
1. Baixe o `DropNX.nro` dos Artifacts do GitHub Actions e coloque em `sdmc:/switch/dropnx/DropNX.nro`.
2. Crie `sdmc:/config/dropnx/config.json` (use `config.example.json` ou rode `python3 setup_dropnx_auth.py`).
3. Abra o **DropNX** pelo Homebrew Menu (recomendado via Title Override — segurando `R` ao abrir um jogo — para memória cheia).
