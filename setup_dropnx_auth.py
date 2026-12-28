#!/usr/bin/env python3
"""
Gera o config.json do DropNX com refresh_token permanente (nao expira em 4h)
e salva direto no SD do Switch (sdmc:/config/dropnx/config.json).
"""
import json
import urllib.parse
import urllib.request
from pathlib import Path

print("=== Configurador de Autenticacao do DropNX ===\n")
print("1. Acesse https://www.dropbox.com/developers/apps e clique em 'Create app'")
print("2. Escolha: Scoped access -> Full Dropbox -> Nome: DropNX")
print("3. Em Permissions, marque: files.metadata.read e files.content.read -> Submit")
print("4. Em Settings, copie App key e App secret.\n")

app_key = input("App key: ").strip()
app_secret = input("App secret: ").strip()

auth_url = (
    "https://www.dropbox.com/oauth2/authorize?"
    + urllib.parse.urlencode({
        "client_id": app_key,
        "token_access_type": "offline",
        "response_type": "code",
        "scope": "files.metadata.read files.content.read",
    })
)
print(f"\n5. Abra esta URL no navegador e autorize:\n   {auth_url}\n")
code = input("Cole o codigo retornado pelo Dropbox: ").strip()

data = urllib.parse.urlencode({
    "code": code,
    "grant_type": "authorization_code",
    "client_id": app_key,
    "client_secret": app_secret,
}).encode()

req = urllib.request.Request("https://api.dropbox.com/oauth2/token", data=data, method="POST")
with urllib.request.urlopen(req) as resp:
    res = json.loads(resp.read().decode())

root_path = input("Pasta inicial no Dropbox (Enter para /Switch/Ports): ").strip() or "/Switch/Ports"

cfg = {
    "app_key": app_key,
    "app_secret": app_secret,
    "refresh_token": res["refresh_token"],
    "access_token": "",
    "root_path": root_path,
}

sd_cfg = Path("/Volumes/SWITCH/config/dropnx/config.json")
if Path("/Volumes/SWITCH").exists():
    sd_cfg.parent.mkdir(parents=True, exist_ok=True)
    sd_cfg.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    print(f"\n✅ Salvo direto no SD: {sd_cfg}")
else:
    local_cfg = Path("config.json")
    local_cfg.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    print(f"\n✅ Salvo localmente em {local_cfg} — copie para sdmc:/config/dropnx/config.json")
