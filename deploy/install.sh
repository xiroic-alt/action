#!/usr/bin/env bash
# 在服务器上安装 PenAgent 后端（systemd + 非 root 用户 + 资源配额）。
# 用法：sudo ./deploy/install.sh [安装目录，默认 /opt/penagent]
set -euo pipefail

SRC_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-/opt/penagent}"

[[ $EUID -eq 0 ]] || { echo "请用 root 运行" >&2; exit 1; }
command -v node >/dev/null || { echo "需要先安装 node >= 18" >&2; exit 1; }

id penagent >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin penagent

mkdir -p "$DEST" /var/lib/penagent
rsync -a --delete --exclude node_modules --exclude .git --exclude data "$SRC_DIR/server/" "$DEST/server/"
chown -R root:root "$DEST"
chown -R penagent:penagent /var/lib/penagent
chmod 700 /var/lib/penagent

if [[ ! -f /etc/penagent.env ]]; then
  cp "$SRC_DIR/deploy/penagent.env.example" /etc/penagent.env
  # 生成一个随机邀请码与管理员口令，避免出厂默认
  INVITE=$(head -c 9 /dev/urandom | base64 | tr -dc 'A-Za-z0-9' | head -c 12)
  ADMIN=$(head -c 18 /dev/urandom | base64 | tr -dc 'A-Za-z0-9' | head -c 20)
  sed -i "s/^PENAGENT_INVITE_CODE=.*/PENAGENT_INVITE_CODE=$INVITE/" /etc/penagent.env
  echo "PENAGENT_ADMIN_TOKEN=$ADMIN" >> /etc/penagent.env
  chmod 600 /etc/penagent.env
  echo "==> 已生成 /etc/penagent.env"
  echo "    邀请码: $INVITE"
  echo "    管理口令: $ADMIN"
else
  echo "==> 保留已有 /etc/penagent.env"
fi

cp "$SRC_DIR/deploy/penagent.service" /etc/systemd/system/penagent.service
systemctl daemon-reload
systemctl enable --now penagent
sleep 1
systemctl --no-pager --full status penagent | head -20
curl -s http://127.0.0.1:8730/health && echo
