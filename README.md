# DropNX v1.1

Homebrew nativo para Nintendo Switch (Atmosphère) que conecta direto à API do **Dropbox**, navega nas suas pastas e baixa/instala ports e homebrews (`.zip` e `.nro`) direto no SD — **sem precisar de PC, cabo USB ou servidor externo**.

## Recursos
- **Configuração 100% no Switch (Guia na tela + QR Code OAuth PKCE):** cada pessoa usa sua própria conta/app grátis no Dropbox (sem limite de 500 usuários e sem precisar de `app_secret` nem PC).
- **Refresh Token permanente** (não expira em 4 horas).
- **Download em streaming direto pro SD** (não estoura os 4 GB de RAM do Switch).
- **Smart Zip Installer**:
  - Zip com `switch/`, `atmosphere/`, `config/`, `SaltySD/` ou `bootloader/` → extrai em `sdmc:/`.
  - Zip contendo uma pasta de port com `.nro` dentro → extrai em `sdmc:/switch/`.
  - Zip com `.nro` ou arquivos soltos → cria `sdmc:/switch/<nome_do_zip>/` automaticamente.
- **Smart `.nro` Updater**: detecta se o `.nro` já existe em `sdmc:/switch/*/` e atualiza no lugar certo.
- **Proteção de saves e configs**: por padrão não sobrescreve `.sav`, `.toml`, `.ini`, `.cfg` nem `.json` existentes (alternável com `Y`).

## Como usar (sem PC!)
1. Copie `DropNX.nro` para `sdmc:/switch/dropnx/DropNX.nro`.
2. Abra o **DropNX** pelo Homebrew Menu (recomendado via Title Override — segurando `R` ao abrir um jogo — para memória cheia).
3. Na primeira abertura, siga o passo a passo na tela:
   - Crie seu app grátis em `dropbox.com/developers/apps/create` (*Scoped access* → *Full Dropbox*).
   - Em *Permissions* (Individual Scopes), marque apenas `files.metadata.read` e `files.content.read` → **Salvar**.
   - Digite sua **App key** no teclado do Switch → escaneie o **QR Code** que aparece na tela → clique em **Permitir** → digite o código no Switch.
4. Pronto! Suas credenciais ficam salvas localmente em `sdmc:/config/dropnx/config.json`.
