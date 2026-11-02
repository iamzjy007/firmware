# 上海 ECS 离线首次部署

此模式适配用户回传的 `i-uf67k70uauh9zqnumyb7`：Alibaba Cloud Linux 3、Python 3.6.8、Docker 20.10.12、无 Compose；现有 `wss-nginx` 使用默认 bridge，持久化 `/etc/nginx`。原业务通过 `172.17.0.1` 端口映射连接后端。

使用 `ecs_offline_install.py` 与已验证的 `bookstore-pilot-20261102-final.tar.gz`，不在服务器编译、不安装 Compose、不升级系统 Python 或 Docker。安装器仅用于**首次部署**，目标 `/opt/epdiy-bookstore` 已存在则停止，不能当作升级脚本反复执行。

## 包内容与执行

单一传输包 `epdiy-bookstore-offline-20261102.tar` 包含：

- `install.py`：本工具的相同副本。
- `bookstore-image.tar.gz`：原150MiB离线镜像，SHA256 `151e20c90a342b5eea1467a9311269f786bc3de90caeef60be1ea1a173750167`。
- `README.md`：本说明。

外层包在工作区生成，不提交 Git。先核对交付消息给出的**外层 SHA256**再解包；安装器还会验证内层镜像 SHA256 与镜像 ID。

上传至服务器 `/root/` 后，在云助手以 root、Shell、单次执行，超时1800秒运行：

```sh
set -eu
cd /root
# 此处先按交付消息核对外层包SHA256。
test ! -e /root/epdiy-bookstore-offline-20261102
tar -xf epdiy-bookstore-offline-20261102.tar
python3 /root/epdiy-bookstore-offline-20261102/install.py
```

脚本会占用 `172.17.0.1:18080`，创建 `epdiy-bookstore-web` 和 `epdiy-bookstore-worker` 两个容器。Web 256MiB、worker 384MiB，各0.75核；worker不接网络。执行应用维护命令时使用镜像里的Python3.12，主机Python3.6只负责调度。

数据库和私有文件在 `/opt/epdiy-bookstore/data`，随机管理员信息仅写 `/opt/epdiy-bookstore/bootstrap.admin.env`（0600）。不输出密码。可用SFTP安全取回该文件，不要把它贴到聊天或云助手日志。

## Nginx 与 HTTPS

安装器从Docker挂载信息找出已有 `/etc/nginx` 的持久化位置，只新增 `conf.d/zz-epdiy-bookstore.conf`。先运行 `nginx -t`，成功后reload；新站点检查失败则撤销这一个文件并恢复旧路由。不会重建Nginx容器或改变其网络、原有vhost。

仅检查已知公开证书 `ssl/wp.zjy7.top.pem` 的DNS SAN、有效期；不读取私钥内容。证书确实覆盖 `book.zjy7.top` 时才尝试复用，并通过真实TLS证书验证连接测试。否则只启用HTTP只读预览，登录与写接口等待HTTPS。挑战目录为现有持久化卷内的 `/etc/nginx/bookstore-acme`，供后续HTTP-01验证使用，不需重建代理添加挂载。

结果JSON保存在 `/opt/epdiy-bookstore/installation-result.json`，可回传该文件或终端输出；不包含密码。`readonly_http_preview_ready` 不是完整上线，后续必须完成证书与公网验证；`https_ready` 表示本机经既有代理完成证书验证，仍需确认公网DNS及访问。

## 已验证范围

- Python3.6语法检查与7项安全单测：证书域名边界、配置0600/禁止覆盖、错误参数提前拒绝、镜像哈希读取。
- 本地真实Docker流程：新数据目录、迁移、管理员初始化、Web/worker、6项自创示例、Nginx新站点、原默认站点状态保持200。
- 本地无证书路径返回只读预览；本地显式信任的测试证书覆盖新域名时，HTTP跳转与真实HTTPS健康检查成功，未关闭TLS验证。
- 本地演练使用Python3.12/Docker28；Python3.6.8/Docker20.10.12的实际服务器执行结果仍需通过云助手回传。未据本机测试宣称已在阿里云安装。

这是独立的Docker CLI部署模式，**不要**再对同一数据目录运行Compose `deploy.sh up`。后续升级、备份恢复须识别此模式，并先保存数据库、media、runtime.env和匹配镜像；禁止只换镜像读已迁移数据库。
