# 部署与运维步骤

## 当前边界与主机保护

目标域名 `book.zjy7.top`，计划复用公网服务器 `47.103.198.53`；该 IP 已有“金睿企福商城”。本轮只构建和测试本地应用，当前云执行环境没有可用的 SSH TCP 通道，**没有读取主机资源配置、修改远端 nginx 或完成上线**。后续应先实测 CPU、剩余内存/磁盘、现有容器、nginx 运行形态和证书位置，再决定是否应用示例资源上限。

部署脚本只管理 Compose 项目 `epdiy-bookstore`。不创建数据库/Redis，不安装或重启主机 nginx，不接管 80/443，不修改已有商城、默认 vhost、DNS 或阿里云安全组。`render-nginx.py` 只输出新文件且拒绝覆盖现有文件；最终安装位置和 reload 操作由能够检查该主机的管理员执行。

源码中的 `deploy/.env.example` 不含凭据。实际配置、初始管理员文件、SQLite 和 media 必须在版本控制之外。数据目录只给应用 UID/GID 10001 访问，Web 端口默认仅监听主机 `127.0.0.1:18080`。`/media/` 不提供静态访问；原稿与成品一律经后端鉴权下载。

## 两条部署路径

**A：构建机生成镜像，服务器只加载运行（推荐）。** 低配服务器不做 Node/pip/字体包下载和编译。构建、导出命令见 README；传输镜像和 `.sha256`，校验后 `docker load`。每个版本采用唯一标签，同时保留前一个镜像和对应备份。

**B：服务器现场构建同一 Dockerfile。** 只有已确认构建峰值内存/磁盘足够时才执行 `deploy.sh build`。它仍运行相同两个容器；不要另外开启第二个转换进程。业务运行时不需要 npm 或 Node。

如果未来主机确实不能运行 Docker，可改为 Python venv + 两个 systemd 单元、前端预构建文件和现有 nginx，保持同一 WSGI、数据目录、迁移及备份规则。当前没有主机证据表明需要引入第二套维护路径，因此未自动安装 systemd 服务或额外守护进程。

## 托管云镜像构建的 CA 与代理

在本托管环境，先用显式本地 socket 检查 daemon，避免继承的 `DOCKER_HOST` 或 context 误指其他机器。保留 `DOCKER_CONFIG` 和已有注册表认证，不输出其内容：

```bash
env -u DOCKER_HOST -u DOCKER_CONTEXT -u DOCKER_TLS -u DOCKER_TLS_VERIFY -u DOCKER_CERT_PATH \
  docker --host=unix:///var/run/docker.sock info --format '{{.ServerVersion}}'
```

从**仓库根目录**构建：

```bash
env -u DOCKER_HOST -u DOCKER_CONTEXT -u DOCKER_TLS -u DOCKER_TLS_VERIFY -u DOCKER_CERT_PATH \
  docker --host=unix:///var/run/docker.sock build \
  --secret id=build_ca,src=/etc/ssl/certs/ca-certificates.crt \
  -f bookstore/deploy/Dockerfile -t epdiy-bookstore:RELEASE_TAG .
```

Docker 客户端已有默认代理配置；不要用 host networking 或关闭代理绕过策略。Dockerfile 的每个联网步骤将公共 CA bundle 挂载为 BuildKit secret：npm 用 `NODE_EXTRA_CA_CERTS`、pip 用 `PIP_CERT`、apt 用临时 `Acquire::https::CaInfo`。不会把会话 CA 或凭据 COPY 进镜像，也不关闭 TLS、apt 签名或包校验。

需要 Compose 构建时，在原命令追加 `-f bookstore/deploy/compose.cloud-build.yml`，它只提供构建 CA；生产主机通常使用正常系统信任即可，不使用该云专用覆盖文件。

镜像包含维护中的 Python 3.12、Node 22 构建阶段、精确 Python 依赖、`npm ci` 锁文件、Poppler、中文 Noto 和 libseccomp。最终发行记录应保存镜像 ID、大小、构建日志及源版本；本地 `docker build` 通常没有注册表 RepoDigest，不把 image ID 冒充已推送的仓库 digest。

## 首次启动和管理员

服务器须已有 Docker Engine、Compose v2、Python3 和用于维护的 shell 工具。不要通过本应用脚本盲装 Docker、更换存储驱动或停止其他容器。

下面命令从**仓库根目录**运行；若已进入 `bookstore/`，去掉路径开头的 `bookstore/`：

```bash
python3 bookstore/deploy/init-config.py --output /opt/epdiy-bookstore/runtime.env \
  --hostname book.zjy7.top --data-dir /opt/epdiy-bookstore/data \
  --image epdiy-bookstore:RELEASE_TAG
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh up
```

配置生成器拒绝覆盖既有文件。数据目录若已存在但权限不正确，脚本会失败；核实归属后只修复本应用目录，不能递归 chown 未知磁盘目录。`up` 不隐式构建镜像：应先加载已验证镜像。

启动顺序是：检查镜像/目录→有旧 DB 时备份并停止写入→停止本应用两个容器→迁移→`collectstatic`→清理过期历史→启动→最长约 60 秒就绪检查。失败时保留备份和旧数据，不自动拿旧镜像去运行新 schema。

生成管理员文件并初始化：

```bash
python3 bookstore/deploy/make-admin-env.py --output /opt/epdiy-bookstore/bootstrap.admin.env
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env \
  bash bookstore/deploy/init-admin.sh /opt/epdiy-bookstore/bootstrap.admin.env
```

该文件权限 0600，默认随机密码，不输出密码、不把密码放进进程参数。已有同名管理员不会被重置。由管理员在安全终端/密码管理器中保存后移除一次性文件。Vue 管理台是 `/admin`，Django 内置管理站点是 `/system-admin/`；公网管理登录均等有效 HTTPS 后才开放。

## nginx 独立站点与 HTTPS

先在 DNS 增加 `book.zjy7.top` 的 A 记录到核实后的公网 IPv4。只有已验证可用的 IPv6 才加 AAAA；不要留下指向别处的 AAAA。阿里云安全组按需开放 80/443，18080 不开放公网。中国内地站点的备案/接入条件由服务器所有者确认；本代码不会申请或证明备案完成。

### 原生主机 nginx

先生成 HTTP **只读预览**配置到临时新文件：

```bash
python3 bookstore/deploy/render-nginx.py --mode preview --hostname book.zjy7.top \
  --upstream 127.0.0.1:18080 --output /tmp/bookstore-preview.NEW.conf
```

管理员检查现有 nginx 的 include 目录后，只新增该域名的独立配置。不能覆盖现有 `default`、商城配置或已有同名 `server_name`。运行 `nginx -t` 成功后再 reload；测试失败不 reload。该模板不使用 `default_server`，故裸 IP 默认站点维持原商城。

DNS 未生效时可以从能访问目标主机的终端检查新域名匹配：

```bash
curl -H 'Accept: text/html' --resolve book.zjy7.top:80:47.103.198.53 http://book.zjy7.top/
```

这只是 Host 路由验证，不是管理员登录通道。预览模板禁止非 GET/HEAD、所有管理入口和认证 API；`DJANGO_SECURE_COOKIES=1` 保持开启。初始管理员通过管理命令创建，不经明文公网表单传密码。

申请证书前先确认 DNS 和 80 可达。模板提供 `/.well-known/acme-challenge/` 的独立 webroot `/var/lib/bookstore-acme`。复用主机既有 ACME 工具/证书管理方式；不假定已安装 certbot，不为 standalone 验证停止商城的 nginx。若 nginx 在容器中，此 webroot 与证书文件必须在该容器内以相同路径可见。

证书实际存在后生成 HTTPS 配置，传入**实际证书路径**：

```bash
python3 bookstore/deploy/render-nginx.py --mode https --hostname book.zjy7.top \
  --tls-cert /ACTUAL/CERT/fullchain.pem --tls-key /ACTUAL/CERT/privkey.pem \
  --output /tmp/bookstore-https.NEW.conf
```

检查并替换的是本次新增的书城 vhost，不触碰商城。`nginx -t` 成功后 reload，验证 80 跳转、443 证书、登录/CSRF 和下载。确认证书续期与 reload 机制。正式入口均走 HTTPS；若在 Django 额外开启 `DJANGO_SECURE_SSL_REDIRECT=1`，nginx 必须覆盖 `X-Forwarded-Proto`，应用仍只对受信代理可达；容器健康检查自带该代理标识，不会因本机 HTTP 探针被重定向而假失败。

### 已有 nginx 在 Docker 中

不要新开一个抢占 80/443 的 nginx。由管理员识别既有代理网络，将 **web** 接入该现有网络，worker 不接入：

```bash
# NGINX_PROXY_NETWORK 写入私有 runtime.env，值是已存在的代理网络名。
BOOKSTORE_PROXY_COMPOSE=1 BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env \
  bash bookstore/deploy/deploy.sh up
```

后续维护命令保持同一 `BOOKSTORE_PROXY_COMPOSE=1`。渲染配置时改用 `--upstream epdiy-bookstore:8000 --docker-dns`，让 nginx 使用 Docker DNS 更新后端地址。原生 nginx 则使用默认的主机 loopback 地址，不添加 Docker DNS。既有代理网络是显式 external network，不由本应用创建或删除。

## 运行检查与资源

```bash
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh check
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh status
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh logs
```

`/api/v1/health/` 会验证应用与数据库；容器活着不等于就绪。转换 worker 单独运行并用文件锁限制单实例；新任务进队列后应实际生成成品并结束为成功。验证不应只停在 PID 或首页 HTTP 200。

默认 Web 256 MiB、worker 384 MiB、单子任务资源约束约 256 MiB（包含在 worker 的容器额度内），每个进程 CPU 上限 0.75 核。镜像只读，`/tmp` 是 64 MiB tmpfs；不要让上传或大成品占用 tmpfs，应在持久化 data 下写入。Gunicorn 按请求数分批回收；日志每容器 5 MiB × 3 份。主机 nginx 的独立日志仍需复用主机 logrotate/日志系统，Docker 轮转不会管理主机 nginx 文件。

后端当前默认单次上传 20 MiB，Nginx 外层上限 64 MiB；应以更小的应用上限给出明确错误，不为导入整本超大扫描书放开内存。每租户/用户有初始文件配额，并保留最小磁盘余量；具体值见 settings/env 配置，不能把配额视作足够的整机磁盘预算。worker 定时清理有限期限历史；发布成品、在用文件和可回滚备份的保留另行计算。升级依赖时重跑真实转换测试及恶意输入边界测试。

本版本以 SQLite WAL 试点，必须用本地可靠磁盘，不能放到不支持 SQLite 文件锁语义的共享挂载。写事务应短，不能把转换放进 DB 写锁；扩容先测锁等待、请求时延和磁盘，再决定是否迁移数据库，不直接增加多个 worker。

## 备份、恢复与回滚

一致备份会停止**本应用** web/worker，同时取得 SQLite、私有 media、运行配置和部署版本；之后启动原有容器。耗时取决于数据量，窗口内本站 API 暂不可用。不会停止主机 nginx 或商城。低峰执行：

```bash
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/backup.sh
```

默认写到 data 同级 `backups/`，可用 `BOOKSTORE_BACKUP_DIR` 改为另一块受限目录，不能放进 data 自身。需约三倍数据体积的空闲空间用于 SQLite 原始状态、暂存副本和归档。备份 helper 在无网络、128 MiB 上限的容器内读取显式只读挂载，兼容数据目录的容器 UID 映射。归档和校验文件权限 0600，**归档含 SECRET_KEY、管理员/会话数据库及私有原稿**，须加密后异地保存并控制访问；不要放在 Web 静态目录。定期进行恢复演练，保留至少一次升级前备份和上一版镜像；清理前确认异地副本可恢复，本脚本不盲删旧备份。

恢复只允许到**全新目录**，不覆盖当前安装：

```bash
python3 bookstore/deploy/restore.py --archive /PRIVATE/bookstore-backup.tar.gz \
  --destination /opt/epdiy-bookstore/recovery-UNIQUE
```

脚本先验证对应 `.sha256`，拒绝路径穿越、符号链接和设备文件，检查 DB 完整性。恢复后的 `runtime.env` 自动指向新的 data 目录和备份记录的旧版本镜像。成功部署会记录不可变的本地 image ID，恢复优先使用该 ID，避免标签被改指后拿错旧 schema 对应的程序；仍应保留可传输的旧版镜像归档。保持原 data 不变，在确认对应镜像仍在后，停止当前服务、选择恢复配置再启动：

```bash
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/runtime.env bash bookstore/deploy/deploy.sh stop
BOOKSTORE_ENV_FILE=/opt/epdiy-bookstore/recovery-UNIQUE/runtime.env \
  bash bookstore/deploy/deploy.sh up
```

如果迁移已经改 schema，不能只换旧镜像而继续读新 DB。必须把匹配镜像和升级前 DB/media 一起恢复。正式切换前先在临时端口验证恢复集；修改恢复配置的 `BOOKSTORE_PORT`，并设置 `BOOKSTORE_PROJECT_NAME=bookstore-restore-test` 使用独立 Compose 项目，避免同名项目替换正在运行的实例。不要把两个独立项目指向同一份 live data。使用 rootless/user-namespace Docker 时还应按实际 UID 映射确认恢复目录可写，不能盲猜主机 UID。

## 验收界限

本地测试应覆盖真实 SQLite/WAL 备份恢复、迁移、管理员初始化、容器非 root 权限、前端深链接与 API 404、静态成品、一次真实 EPUB/相框转换及 worker 重启恢复。Node/npm build 或首页能打开不能替代这些检查。浏览器验收、设备 API 模拟和真实 ESP32/微信接入分别记录；没有实体设备交互就保持“尚未接入”。
